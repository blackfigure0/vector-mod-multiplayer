import argparse
import hashlib
import json
from pathlib import Path
import re
import xml.etree.ElementTree as ET


def read_xml(path):
    data = path.read_bytes()
    declaration = re.search(rb"encoding\s*=\s*['\"]([^'\"]+)['\"]", data[:150], re.IGNORECASE)
    encoding = declaration[1].decode("ascii") if declaration else "utf-8-sig"
    text = data.decode(encoding)
    return ET.fromstring(re.sub(r"<!--.*?-->", "", text, flags=re.DOTALL))


def number(node, name, default=0):
    return float(node.get(name, str(default)))


def integer(node, name, default=0):
    return int(node.get(name, str(default)))


def encode_rule(node):
    return {"tag": node.tag, "attributes": node.attrib, "children": [encode_rule(child) for child in node]}


def compile_skeleton(model, named_references=False):
    nodes = []
    names = {}
    for node in model.find("Nodes"):
        terms = []
        for index in range(1, integer(node, "NodesCount") + 1):
            name = node.attrib[f"ChildNode{index}"]
            child = name if named_references else names[name]
            if node.attrib["Type"] == "MacroNode":
                terms.append({"node": child, "coefficient": number(node, f"LCC{index}")})
        names[node.tag] = len(nodes)
        nodes.append({
            "name": node.tag, "type": node.attrib["Type"],
            "position": [number(node, "X"), -number(node, "Y"), number(node, "Z")],
            "mass": number(node, "Mass"), "attenuation": number(node, "Attenuation"),
            "fixed": integer(node, "Fixed") > 0, "cloth": integer(node, "Cloth") > 0,
            "collidable": integer(node, "Collisible") > 0, "macro": terms,
        })
    edges = [{"first": node.attrib["End1"] if named_references else names[node.attrib["End1"]],
              "second": node.attrib["End2"] if named_references else names[node.attrib["End2"]],
              "length": number(node, "Length"), "collidable": integer(node, "Collisible") > 0}
             for node in model.find("Edges")]
    return {"nodes": nodes, "edges": edges}


def prepare(game):
    model_path = game / "extracted" / "level_xml" / "0.xml"
    moves_path = game / "Moves_new.xml"
    skeleton = compile_skeleton(read_xml(model_path))
    catalog = read_xml(moves_path)
    render_parts = {}
    source_hashes = {"Moves_new.xml": hashlib.sha256(moves_path.read_bytes()).hexdigest(),
                     "0.xml": hashlib.sha256(model_path.read_bytes()).hexdigest()}
    for name in ("1.xml", "hunter.xml", "helper.xml", "revolution_girl.xml", "infected.xml", "GEAR_CAP.xml",
                 "shirt.xml", "GEAR_SHORTS.xml", "GEAR_SCARF.xml", "tail.xml", "2.xml"):
        path = model_path.parent / name
        if not path.is_file():
            raise ValueError("Missing required simulation render source: " + str(path))
        render_parts[name] = compile_skeleton(read_xml(path), named_references=True)
        source_hashes[name] = hashlib.sha256(path.read_bytes()).hexdigest()
    moves = []
    for node in catalog.find("Moves"):
        moves.append({
            "name": node.tag, "file_name": node.attrib["FileName"],
            "pivot_node": node.attrib["PivotNode"],
            "first_frame": integer(node, "FirstFrame"), "end_frame": integer(node, "EndFrame"),
            "middle_frames": integer(node, "MidFrames", 2), "type": integer(node, "Type", 1),
            "binding": integer(node, "Binding") > 0, "mirror": integer(node, "Mirror", 1) > 0,
            "velocity": [number(node, "VelocityX"), number(node, "VelocityY"), 0],
            "gravity": [0, number(node, "Gravity"), 0], "rules": encode_rule(node),
        })
    return {
        "schema": 1,
        "source_hashes": source_hashes,
        "skeleton": skeleton, "moves": moves,
        "render_parts": render_parts,
        "event_groups": encode_rule(catalog.find("EventGroups")),
        "reaction_groups": encode_rule(catalog.find("ReactionGroups")),
        "trigger_templates": encode_rule(read_xml(game / "extracted" / "level_xml" / "TriggerTemplates.xml")),
    }


def main():
    parser = argparse.ArgumentParser(description="Prepare original PC Vector data for experimental simulation checks.")
    parser.add_argument("--game", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    arguments = parser.parse_args()
    document = prepare(arguments.game)
    arguments.output.write_text(json.dumps(document, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(json.dumps({"nodes": len(document["skeleton"]["nodes"]),
                      "edges": len(document["skeleton"]["edges"]), "moves": len(document["moves"])}))


if __name__ == "__main__":
    main()