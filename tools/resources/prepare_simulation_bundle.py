import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil

from prepare_simulation_assets import prepare, read_xml
from prepare_simulation_level import LevelCompiler


def build(game, level_names, output):
    output.mkdir(parents=True, exist_ok=True)
    clips = output / "clips"
    levels = output / "levels"
    clips.mkdir(exist_ok=True)
    levels.mkdir(exist_ok=True)
    catalog = prepare(game)
    message_keys = set()
    def collect_messages(node):
        if isinstance(node, dict):
            if node.get("tag") == "MessageOnScreen":
                message_keys.add(node["attributes"]["Text"])
            for value in node.values():
                collect_messages(value)
        elif isinstance(node, list):
            for value in node:
                collect_messages(value)
    expected_clips = {move["file_name"] for move in catalog["moves"]}
    expected_levels = {name + ".json" for name in level_names}
    if any(path.name not in expected_clips for path in clips.iterdir()):
        raise ValueError("Simulation clips directory contains files outside this bundle")
    if any(path.name not in expected_levels for path in levels.iterdir()):
        raise ValueError("Simulation levels directory contains files outside this bundle")
    for name in sorted(expected_clips):
        shutil.copyfile(game / "extracted" / "animations" / name, clips / name)
    for name in level_names:
        level = LevelCompiler(game / "extracted" / "level_xml", "common").compile(name)
        if level["diagnostics"]:
            raise ValueError("Simulation level has unresolved diagnostics: " + name)
        collect_messages(level)
        (levels / (name + ".json")).write_text(json.dumps(level, indent=2, allow_nan=False) + "\n", encoding="utf-8", newline="\r\n")
    localization = game / "extracted" / "common_xml" / "localization_all.xml"
    translations = {node.tag: node.attrib for node in read_xml(localization)}
    if any(key not in translations or "eng" not in translations[key] for key in message_keys):
        raise ValueError("Simulation level message has no original translation")
    catalog["messages"] = {key: translations[key] for key in sorted(message_keys)}
    catalog["source_hashes"]["localization_all.xml"] = hashlib.sha256(localization.read_bytes()).hexdigest()
    (output / "catalog.json").write_text(json.dumps(catalog, indent=2, allow_nan=False) + "\n", encoding="utf-8", newline="\r\n")
    tools = Path(__file__).resolve().parent
    if tools.name == "resources":
        tools = tools.parent
    shutil.copyfile(tools.parent / "simulation/NOTICE.md", output / "NOTICE.md")
    hashes = {path.relative_to(output).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
              for path in sorted(output.rglob("*"), key=lambda item: item.relative_to(output).as_posix().lower()) if path.is_file() and path.name != "manifest.json"}
    (output / "manifest.json").write_text(json.dumps({"schema": 1, "levels": level_names, "files": hashes}, indent=2) + "\n", encoding="utf-8", newline="\r\n")
    print(json.dumps({"levels": level_names, "clips": len(expected_clips), "files": len(hashes)}))


def main():
    parser = argparse.ArgumentParser(description="Prepare a self-contained native simulation data bundle.")
    parser.add_argument("--game", required=True, type=Path)
    selection = parser.add_mutually_exclusive_group(required=True)
    selection.add_argument("--level", action="append")
    selection.add_argument("--all-levels", action="store_true")
    parser.add_argument("--output", required=True, type=Path)
    arguments = parser.parse_args()
    names = arguments.level
    if arguments.all_levels:
        names = sorted(path.stem.upper() for path in (arguments.game / "extracted/level_xml").glob("*.xml")
            if re.fullmatch(r"(?:DOWNTOWN|CONSTRUCTION|TECHPARK)_(?:STORY|BONUS)_\d{2}", path.stem.upper()))
        if len(names) != 60:
            raise ValueError("The complete original map bundle requires the 60 catalog levels")
    build(arguments.game, names, arguments.output)


if __name__ == "__main__":
    main()