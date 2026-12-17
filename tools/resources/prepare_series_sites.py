from collections import defaultdict
import json

from prepare_simulation_assets import read_xml


def trick_movements(document):
    moves = {node.tag: node.get('ItemName') for node in document.find('Moves') if node.get('ItemName')}
    triggers = defaultdict(set)
    for node in document.iter():
        trigger = node.get('TriggerName')
        if trigger and node.tag in moves:
            triggers[trigger, moves[node.tag]].add(node.tag)
    return triggers


def read_sites(name, levels, movements):
    definitions = {}
    dependencies = set()
    cubes, tricks, spawns = set(), set(), set()
    filename = name.lower() + '.xml'
    track = levels[filename]
    spawn_name = next(actor.get('BirthSpawn') for group in track.findall('Models')
                      if group.get('Variant', 'CommonMode') == 'CommonMode'
                      for actor in group.findall('Model') if actor.get('Name') == 'Player')

    def load(filename):
        if filename in dependencies:
            return
        dependencies.add(filename)
        tree = levels[filename]
        for entry in tree.findall('Sets/*'):
            dependency = entry.get('FileName', '').lower()
            if dependency.endswith('.xml'):
                load(dependency)
        definitions.update((node.get('Name'), node) for node in tree.findall('Objects/Object'))

    def visit(node, x=0., y=0., moving=False, stack=(), definition=False):
        if float(node.get('Factor', '1')) != 1 or any(
            s.get('Choice') == 'AITriggers' and s.get('Variant') != 'CommonMode'
            for s in node.findall('Properties/Static/Selection')
        ):
            return
        x += float(node.get('X', '0'))
        y += float(node.get('Y', '0'))
        moving = moving or node.find('Properties/Dynamic') is not None
        if not moving:
            if node.tag == 'Item' and node.get('Type') == '0':
                cubes.add((x, y, float(node.get('Radius', '0'))))
            if node.tag == 'Area' and node.get('Type') == 'Trick':
                animations = movements.get((node.get('Name'), node.get('ItemName')), ())
                if animations:
                    tricks.add((x, y, float(node.get('Width', '0')), float(node.get('Height', '0')),
                                node.get('ItemName'), '|'.join(sorted(animations))))
            if node.tag == 'Spawn' and node.get('Name') == spawn_name:
                spawns.add((x, y))
        key = node.get('Name')
        if not definition and node.tag == 'Object' and key in definitions:
            if key in stack:
                raise ValueError(f'Recursive object {key}')
            visit(definitions[key], x, y, moving, (*stack, key), definition=True)
        for child in node.findall('Content/*'):
            visit(child, x, y, moving, stack)

    load(filename)
    for node in track.find('Track'):
        visit(node)
    if len(spawns) != 1:
        raise ValueError(f'{name} has {len(spawns)} spawns, {len(cubes)} cubes, {len(tricks)} tricks')
    return sorted(cubes), sorted(tricks), spawns.pop()


def score_catalog(directory, document):
    files = {path.name.lower(): path for path in directory.glob("*.xml")}

    class Levels(dict):
        def __missing__(self, name):
            self[name] = read_xml(files[name])
            return self[name]

    levels = Levels()
    movements = trick_movements(document)
    tracks = {}
    for location in ("DOWNTOWN", "CONSTRUCTION"):
        for group, count in (("STORY", 11), ("BONUS", 9)):
            for index in range(1, count + 1):
                name = f"{location}_{group}_{index:02d}"
                cubes, tricks, spawn = read_sites(name, levels, movements)
                tracks[name] = dict(spawn=spawn, cubes=cubes, tricks=tricks)
    return json.dumps(tracks, separators=(",", ":"), sort_keys=True).encode()