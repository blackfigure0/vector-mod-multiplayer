import argparse
import hashlib
import json
import math
from pathlib import Path
import xml.etree.ElementTree as ET


def coordinate(node, name, default=0.):
    value = float(node.get(name, default))
    if not math.isfinite(value) or abs(value) > 1e7:
        raise ValueError(f'Invalid {node.tag} {name}: {value}')
    return value


def bake(directory):
    files = {path.name.lower(): path for path in directory.glob('*.xml')}
    sources = {}

    def load(name, definitions, seen):
        name = name.lower()
        if name in seen:
            return None
        seen.add(name)
        path = files[name]
        data = path.read_bytes()
        sources[path.name] = hashlib.sha256(data).hexdigest()
        tree = ET.fromstring(data)
        for entry in tree.findall('Sets/*'):
            dependency = entry.get('FileName', '').lower()
            if dependency.endswith('.xml'):
                load(dependency, definitions, seen)
        for entry in tree.findall('Objects/Object'):
            definitions[entry.get('Name')] = entry
        return tree

    result = {}
    for name in sorted(files):
        if not name.startswith(('downtown_', 'construction_', 'techpark_')):
            continue
        definitions = {}
        tree = load(name, definitions, set())
        rectangles, slopes = [], []

        def walk(node, x=0., y=0., stack=()):
            if node.get('Factor', '1') != '1':
                return
            x += coordinate(node, 'X')
            y += coordinate(node, 'Y')
            if node.tag in ('Platform', 'Trapezoid'):
                width, height = coordinate(node, 'Width'), coordinate(node, 'Height')
                if width <= 0 or height <= 0:
                    raise ValueError(f'Invalid {name} {node.tag} dimensions')
                if node.tag == 'Platform':
                    rectangles.append([x, y, x + width, y + height])
                else:
                    right_height = coordinate(node, 'Height1')
                    if right_height <= 0 or node.get('Type', '0') not in ('0', '1', '2'):
                        raise ValueError(f'Unsupported {name} trapezoid: {node.attrib}')
                    slopes.append({'vertices': [[x, y], [x + width, y + height - right_height],
                                                [x + width, y + height], [x, y + height]]})
            if node.tag == 'Object' and node.get('Name') in definitions:
                key = node.get('Name')
                if key in stack:
                    raise ValueError('Recursive authored object: ' + key)
                for child in definitions[key].findall('Content/*'):
                    walk(child, x, y, (*stack, key))
            for child in node.findall('Content/*'):
                walk(child, x, y, stack)

        for node in tree.findall('Track/*'):
            walk(node)
        if rectangles or slopes:
            result[name + '|player'] = rectangles + slopes
    return result, sources


def main():
    parser = argparse.ArgumentParser(description='Prepare static Hunter platform and trapezoid collision from extracted level XML.')
    parser.add_argument('--level-xml', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--verify-rectangles', type=Path)
    parser.add_argument('--manifest', type=Path)
    options = parser.parse_args()
    result, sources = bake(options.level_xml)
    if not result:
        raise ValueError('No gameplay collision found')
    if options.verify_rectangles:
        baseline = json.loads(options.verify_rectangles.read_bytes())
        rectangles = {level: [shape for shape in shapes if isinstance(shape, list)]
                      for level, shapes in result.items()}
        if rectangles != baseline:
            raise ValueError('Authored rectangles differ from the supplied baseline')
    data = json.dumps(result, separators=(',', ':'), sort_keys=True).encode() + b'\n'
    options.output.write_bytes(data)
    manifest = {'source_xml_sha256': dict(sorted(sources.items())),
                'output_sha256': hashlib.sha256(data).hexdigest(),
                'levels': len(result),
                'rectangles': sum(isinstance(shape, list) for shapes in result.values() for shape in shapes),
                'trapezoids': sum(isinstance(shape, dict) for shapes in result.values() for shape in shapes)}
    if options.manifest:
        options.manifest.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    print(json.dumps({key: value for key, value in manifest.items() if key != 'source_xml_sha256'}))


if __name__ == '__main__':
    main()