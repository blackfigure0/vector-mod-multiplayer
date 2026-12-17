import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile
import xml.etree.ElementTree as ET
import zlib

ROOT = Path(__file__).resolve().parents[1]
if not (ROOT / "package-mode.txt").exists():
    sys.path.insert(0, str(ROOT / "tools/resources"))

from local_archive import extract
from prepare_hunter_geometry import bake
from prepare_simulation_assets import read_xml
from prepare_simulation_bundle import build

OUTFIT = ROOT / "resources/infection"
sys.path.insert(0, str(OUTFIT))
from prepare_game import wardrobe_archive

INPUTS = {
    "animations.dz": "befe957a17936d4927046797e9ec132bd5b51c82ef042f63df2ccd24fc6f4c6d",
    "level_xml.dz": "5b6a2d132274392fbd987858b6c488bdc223b131bed1717f6ceb54e994c07341",
    "common_xml.dz": "ced1a27102d110bfd826d386d303ed6b245c5b33ba9d29e44f35149d04480503",
    "Moves_new.xml": "ec40032723b330560ab746c8f9a6d976d7dab7c83e8e63d9a4e3caf934cc91a5",
}
CLIENT = {
    "motion/macros.json": "7ccfd4ace913480e0e682a0a9cbbd18548c406eeb31461e0a7c8f5cde27826f6",
    "infection/infected.xml": "edb524f7aaec4141e209efe2fc31e02104c4f7f75557d908685e51ea7a93c278",
    "infection/infected.dz": "fc5ed2fb7ecc790ea15dac6d3f8ad26f2fa618cafe4e43aa1e79228192d00fbb",
}


def check(path, expected):
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    if digest != expected:
        raise ValueError(f"Unsupported or corrupt file {path} (SHA-256 {digest})")


def outfit(levels):
    body = []
    for shape in read_xml(levels / "hunter.xml").iter():
        if shape.get("Type") == "Capsule" and shape.tag not in ("Capsule_Edge197", "Capsule_EHead"):
            shape.tail = None
            body.append("    " + ET.tostring(shape, encoding="unicode"))
    head = (OUTFIT / "infected-head.xml").read_text(encoding="ascii").rstrip()
    marker = "  <Figures>"
    return (head.replace(marker, "\n".join([marker, *body]), 1) + "\n").encode("ascii")


def immune(move):
    return (move.get("Type") == "3" or move.tag.startswith(("SlideSimple", "FastSlideSimple", "CornerCling"))
            or re.fullmatch(r"WallRun(Middle|Cling|FromFail|FromCollision|FromWallCollisionFrom.*)?", move.tag)
            or re.fullmatch(r"(BarJump(Saltoless)?|MonkeyVault|JumpTumble|ObstacleFrontflip|BackFlip)(Fly|Acc)", move.tag))


def motion(game, levels, moves, output):
    output.mkdir()
    macros = {}
    for model in ("1", "hunter", "helper", "revolution_girl", "GEAR_CAP", "GEAR_SCARF"):
        for node in read_xml(levels / (model + ".xml")).find("Nodes"):
            if node.get("Type") == "MacroNode":
                macros[node.tag] = [(node.tag, node.attrib[f"ChildNode{i}"], float(node.attrib[f"LCC{i}"]))
                                    for i in range(1, int(node.attrib["NodesCount"]) + 1)]
    terms = [term for name in sorted(macros) for term in macros[name]]
    (output / "macros.json").write_bytes(json.dumps(terms, separators=(",", ":")).encode())
    names = {node.tag: node.attrib["FileName"] for node in moves}
    names["CSTechParkCS01Girl"] = "cs_techpark_cs01_girl.bin"
    clips = bytearray()
    files, indices, catalog = [], {}, []
    for name, filename in sorted(names.items()):
        if filename not in indices:
            raw = (game / "extracted/animations" / filename).read_bytes()
            block = zlib.compress(raw, 9)
            indices[filename] = len(files)
            files.append(dict(name=filename, offset=len(clips), size=len(block),
                              sha256=hashlib.sha256(raw).hexdigest(), frames=struct.unpack_from("<I", raw)[0]))
            clips.extend(block)
        catalog.append(dict(name=name, file=indices[filename]))
    nodes = [node.tag for node in read_xml(levels / "0.xml").find("Nodes")]
    index = dict(schema=1, nodes=nodes, moves=catalog, files=files,
                 clips_sha256=hashlib.sha256(clips).hexdigest(), moves_sha256=INPUTS["Moves_new.xml"])
    (output / "catalog.json").write_bytes(json.dumps(index, separators=(",", ":")).encode())
    (output / "clips.bin").write_bytes(clips)


def expected_files(server, simulation, manifest=None):
    contract = json.loads((ROOT / "online-contract.json").read_bytes())
    files = {"series_sites.json": "327d858e82ae3facddf6cace640c6f20b8b4d778dcc476bbabbf2ae9c7ba75a0"} if server else CLIENT.copy()
    for name, digest in contract["files"].items():
        if not server or name.startswith("worker/"):
            files[Path(name).name if server else name] = digest
    if simulation:
        pin = json.loads((ROOT / "simulation/package.json").read_bytes())
        if manifest is None or hashlib.sha256(manifest).hexdigest() != pin["manifest"]:
            raise ValueError("Simulation inventory differs from the package pin")
        files["simulation/manifest.json"] = pin["manifest"]
        for name, digest in json.loads(manifest)["files"].items():
            files["simulation/" + name] = digest
    return files


def inventory(root, server, simulation):
    manifest = (root / "simulation/manifest.json").read_bytes() if simulation else None
    files = expected_files(server, simulation, manifest)
    for name, digest in files.items():
        check(root / name, digest)
    return files


def generate(game, target, server, simulation):
    levels = game / "extracted/level_xml"
    for filename in INPUTS:
        if filename.endswith(".dz"):
            extract(game / filename, game / "extracted" / Path(filename).stem)
    document = read_xml(game / "Moves_new.xml")
    moves = document.find("Moves")
    worker = target if server else target / "worker"
    worker.mkdir(parents=True)
    if server:
        from prepare_series_sites import score_catalog
        (target / "series_sites.json").write_bytes(score_catalog(levels, document))
    geometry, _ = bake(levels)
    (worker / "hunter_geometry.json").write_bytes(json.dumps(geometry, separators=(",", ":"), sort_keys=True).encode() + b"\n")
    immune_moves = sorted(node.tag for node in moves if immune(node))
    (worker / "hunter_immunity.json").write_text(json.dumps(immune_moves, indent=2), encoding="utf-8", newline="\r\n")
    model = outfit(levels)
    (levels / "infected.xml").write_bytes(model)
    if not server:
        motion(game, levels, moves, target / "motion")
        (target / "infection").mkdir()
        (target / "infection/infected.xml").write_bytes(model)
        (target / "infection/infected.dz").write_bytes(wardrobe_archive(model))
    if simulation:
        names = sorted(p.stem.upper() for p in levels.glob("*.xml")
                       if re.fullmatch(r"(DOWNTOWN|CONSTRUCTION|TECHPARK)_(STORY|BONUS)_\d{2}", p.stem.upper()))
        build(game, names, target / "simulation")


def prepare(source, output, server=False, simulation=True):
    source = source.parent if source.is_file() and source.name.lower() == "vector.exe" else source
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        game = Path(temp)
        for name, digest in INPUTS.items():
            shutil.copyfile(source / name, game / name)
            check(game / name, digest)
        target = game / "generated"
        generate(game, target, server, simulation)
        files = inventory(target, server, simulation)
        for name in files:
            dest = output / name
            if not dest.resolve().is_relative_to(output.resolve()):
                raise ValueError(f"External output path {dest}")
            dest.parent.mkdir(parents=True, exist_ok=True)
            (target / name).replace(dest)
        return inventory(output, server, simulation)


def main():
    parser = argparse.ArgumentParser(description="Prepare private Vector resources from your own game files.")
    parser.add_argument("--game", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--server", action="store_true")
    parser.add_argument("--no-simulation", action="store_true")
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    if (ROOT / "online-contract.json").is_file() and (ROOT / "package-mode.txt").exists():
        args.no_simulation = (ROOT / "package-mode.txt").read_text().strip() == "classic"
    if args.verify:
        files = inventory(args.output, args.server, not args.no_simulation)
    elif args.game:
        files = prepare(args.game, args.output, args.server, not args.no_simulation)
    else:
        parser.error("Choose --game DIRECTORY or --verify")
    print(f"Verified {len(files)} local files.")


if __name__ == "__main__":
    main()