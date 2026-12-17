import argparse
import hashlib
from pathlib import Path
import shutil
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
PYTHON = "https://www.python.org/ftp/python/3.13.11/python-3.13.11-embed-amd64.zip"
DIGEST = "1ec066fb61ba5e8c73e29e048cd07c26850f74585e3a116005135b31b8004890"
SOURCES = (
    "online-contract.json", "simulation/package.json", "simulation/NOTICE.md",
    "resources/infection/infected-head.xml", "resources/infection/prepare_game.py",
    "tools/resources/local_archive.py", "tools/prepare_local_content.py", "tools/prepare_hunter_geometry.py",
    "tools/resources/prepare_series_sites.py", "tools/resources/prepare_simulation_assets.py", "tools/resources/prepare_simulation_bundle.py",
    "tools/resources/prepare_simulation_level.py", "tools/resources/simulation_trigger_templates.py",
)
RUNTIME = (
    "python.exe", "python313.dll", "python3.dll", "vcruntime140.dll", "vcruntime140_1.dll",
    "LICENSE.txt", "pyexpat.pyd", "_elementtree.pyd", "_lzma.pyd", "python313.zip",
    "_bz2.pyd", "unicodedata.pyd", "select.pyd",
)


def stage(output, simulation, archive=None):
    output.mkdir(parents=True)
    for name in SOURCES:
        dest = output / name.replace("tools/resources/", "tools/")
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / name, dest)
    (output / "package-mode.txt").write_bytes(b"simulation" if simulation else b"classic")
    if archive:
        if not archive.exists():
            urllib.request.urlretrieve(PYTHON, archive)
        if hashlib.sha256(archive.read_bytes()).hexdigest() != DIGEST:
            raise ValueError("Unexpected embedded Python archive")
        with zipfile.ZipFile(archive) as package:
            for name in RUNTIME:
                package.extract(name, output / "runtime")
        (output / "runtime/python313._pth").write_bytes(b"python313.zip\n.\n../tools")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("output", type=Path)
    parser.add_argument("--windows-runtime", type=Path, required=True)
    parser.add_argument("--simulation", action="store_true")
    client = parser.add_mutually_exclusive_group()
    client.add_argument("--client-assets", type=Path)
    client.add_argument("--client-inventory", action="store_true")
    args = parser.parse_args()
    stage(args.output, args.simulation, args.windows_runtime)
    if args.client_assets or args.client_inventory:
        from prepare_local_content import inventory, expected_files
        if args.client_inventory:
            if not args.simulation:
                parser.error("--client-inventory requires --simulation")
            # Reconstruct the manifest bytes produced by prepare_simulation_bundle.
            text = (ROOT / "simulation/inventory.json").read_text(encoding="ascii")
            manifest = (text.rstrip() + "\n").replace("\n", "\r\n").encode("ascii")
            files = expected_files(False, True, manifest)
        else:
            files = inventory(args.client_assets, False, args.simulation)
        lines = [f"{digest}  mods/vector.multiplayer/resources/{name}" for name, digest in sorted(files.items())]
        (args.output / "expected.sha256").write_bytes(("\n".join(lines) + "\n").encode())