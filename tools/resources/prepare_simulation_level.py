import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path

from prepare_simulation_assets import compile_skeleton, encode_rule, integer, number, read_xml
from simulation_trigger_templates import TriggerTemplateCompiler


class LevelCompiler:
    def __init__(self, directory, mode):
        self.files = {path.name.casefold(): path for path in directory.glob("*.xml")}
        self.loaded = {}
        self.hashes = {}
        self.definitions = {}
        self.objects = []
        self.runners = []
        self.quad_order = []
        self.native_order = []
        self.diagnostics = []
        self.mode = mode
        self.choices = {}
        self.trigger_compiler = TriggerTemplateCompiler(self.load("TriggerTemplates.xml"))

    def load(self, name):
        key = name.casefold()
        if key not in self.files:
            raise ValueError("Missing original level data: " + name)
        if key not in self.loaded:
            path = self.files[key]
            self.hashes[path.name] = hashlib.sha256(path.read_bytes()).hexdigest()
            self.loaded[key] = read_xml(path)
        return self.loaded[key]

    def selected(self, node):
        selection = node.find("Properties/Static/Selection")
        if selection is None:
            return True
        return self.choices[selection.attrib["Choice"]] == selection.attrib["Variant"]

    def compose(self, node, parent=None, factor=1, ancestors=()):
        object_id = len(self.objects)
        name = node.get("Name", "")
        position = [number(node, "X"), number(node, "Y")]
        if parent is not None:
            position = [position[i] + parent["position"][i] for i in range(2)]
        factor = number(node, "Factor", factor)
        definition = None
        if parent is not None and name:
            if name in ancestors:
                self.diagnostics.append("Recursive object reference excluded: " + name)
            else:
                definition = self.definitions.get(name)
                if definition is None and node.find("Content") is None:
                    raise ValueError("Missing level object definition: " + name)
        obj = {"id": object_id, "parent": None if parent is None else parent["id"],
               "name": name, "position": position, "factor": factor,
               "properties": [], "runners": [], "native_runners": [], "children": []}
        self.objects.append(obj)
        for source in (node, definition):
            if source is None:
                continue
            properties = source.find("Properties")
            if properties is not None:
                obj["properties"].append(encode_rule(properties))
            content = source.find("Content")
            if content is None:
                continue
            source_runners = []
            for child in content:
                if child.tag == "Properties":
                    continue
                if not self.selected(child):
                    continue
                if child.tag == "Animation" and child.get("ClassName") == "p_dust2":
                    continue
                if child.tag == "Object":
                    if len(ancestors) > 64:
                        raise ValueError("Level object nesting exceeds 64")
                    obj["children"].append(self.compose(child, obj, factor, ancestors + (name,)))
                else:
                    encoded = encode_rule(child)
                    encoded["position"] = [position[0], position[1], 0] if child.tag == "Model" else [
                        number(child, "X") + position[0], number(child, "Y") + position[1], 0]
                    encoded["object"] = object_id
                    encoded["factor"] = factor
                    if child.tag == "Trigger":
                        encoded["compiled_trigger"] = self.trigger_compiler.compile(child)
                    obj["runners"].append(encoded)
                    source_runners.append(encoded)
            if source is node:
                obj["native_runners"].extend(source_runners)
            else:
                obj["native_runners"][:0] = [runner for runner in source_runners if runner["tag"] == "Item"]
                for kind in ("Trapezoid", "Platform", "Image", "Trigger", "Model", "Particle", "Animation", "Spawn", "Camera", "Area"):
                    obj["native_runners"].extend(runner for runner in source_runners if runner["tag"] == kind)
            if len(obj["native_runners"]) != len(obj["runners"]):
                raise ValueError("Unsupported native level runner kind")
        return object_id

    def flatten(self, object_id):
        obj = self.objects[object_id]
        for runner in obj["runners"]:
            runner["id"] = len(self.runners)
            self.runners.append(runner)
        for kind in ("Platform", "Trigger", "Area", "Trapezoid"):
            self.quad_order.extend(runner["id"] for runner in obj["runners"] if runner["tag"] == kind)
        self.native_order.extend(runner["id"] for runner in obj["native_runners"])
        for child in obj["children"]:
            self.flatten(child)

    def compile(self, level):
        root = self.load(level + ".xml")
        for choice in root.findall("Choises/*"):
            self.choices[choice.attrib["Name"]] = choice.attrib["Variant"]
        self.choices["AITriggers"] = "HunterMode" if self.mode == "hunter" else "CommonMode"
        city_files, object_files = [], []
        for node in root.findall("Sets/*"):
            (city_files if node.tag == "City" else object_files).append(node.attrib["FileName"])
        city_roots = [self.load(name) for name in dict.fromkeys(city_files)]
        for city in city_roots:
            object_files.extend(node.attrib["FileName"] for node in city.findall("Sets/*"))
        object_roots = [self.load(name) for name in dict.fromkeys(object_files)]
        for document in object_roots:
            for node in document.findall("Objects/*"):
                if "Name" in node.attrib:
                    self.definitions[node.attrib["Name"]] = node
        for document in city_roots:
            for node in document.findall("Objects/*"):
                self.definitions[node.attrib["Name"]] = node
        roots = [self.compose(node) for node in root.find("Track")]
        for object_id in roots:
            self.flatten(object_id)
        for obj in self.objects:
            del obj["runners"]
            del obj["native_runners"]
        models = []
        for group in root.findall("Models"):
            if "Choice" not in group.attrib or self.choices[group.attrib["Choice"]] == group.attrib["Variant"]:
                models.extend(node.attrib for node in group)
                if "Choice" not in group.attrib:
                    break
        primitives = {}
        for runner in self.runners:
            if runner["tag"] == "Model":
                name = runner["attributes"]["ClassName"]
                if name not in primitives:
                    primitives[name] = compile_skeleton(self.load(name + ".xml"))
        return {"schema": 1, "level": level, "mode": self.mode, "source_hashes": self.hashes,
                "coin_budget": int(root.find("Coins").get("Value")) if root.find("Coins") is not None else 50,
                "objects": self.objects, "runners": self.runners, "quad_order": self.quad_order,
                "native_order": self.native_order, "models": models,
                "primitive_skeletons": primitives,
                "diagnostics": self.diagnostics}


def main():
    parser = argparse.ArgumentParser(description="Compose original Vector level objects for shared native simulation.")
    parser.add_argument("--level-xml", type=Path, required=True)
    parser.add_argument("--level", required=True)
    parser.add_argument("--mode", choices=("common", "hunter"), default="common")
    parser.add_argument("--output", type=Path, required=True)
    arguments = parser.parse_args()
    document = LevelCompiler(arguments.level_xml, arguments.mode).compile(arguments.level)
    arguments.output.write_text(json.dumps(document, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(json.dumps({"level": document["level"], "objects": len(document["objects"]),
                      "runners": dict(Counter(runner["tag"] for runner in document["runners"])),
                      "diagnostics": document["diagnostics"]}))


if __name__ == "__main__":
    main()