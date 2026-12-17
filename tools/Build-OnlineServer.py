import argparse
from contextlib import contextmanager
import hashlib
import json
import pathlib
import shutil
import subprocess
import tempfile


def simulation_files(directory):
    manifest = json.loads((directory / 'manifest.json').read_text())
    if manifest.get('schema') != 1 or not manifest.get('levels') or not manifest.get('files'):
        raise ValueError('Invalid prepared simulation manifest')
    files = [pathlib.Path('manifest.json')]
    for name, expected in manifest['files'].items():
        relative = pathlib.Path(name)
        if relative.is_absolute() or '..' in relative.parts or not (directory / relative).resolve().is_relative_to(directory):
            raise ValueError('Invalid prepared simulation path: ' + name)
        if hashlib.sha256((directory / relative).read_bytes()).hexdigest() != expected:
            raise ValueError('Prepared simulation resource mismatch: ' + name)
        files.append(relative)
    if pathlib.Path('catalog.json') not in files:
        raise ValueError('Missing prepared simulation catalog')
    return files


@contextmanager
def release_directory(output):
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as stage:
        candidate = pathlib.Path(stage) / 'release'
        candidate.mkdir()
        yield candidate
        if output.exists():
            raise FileExistsError('Release directory already exists')
        candidate.rename(output)


def main():
    parser = argparse.ArgumentParser(description='Build and verify a Linux x86_64 online server release.')
    parser.add_argument('--product-version', default='')
    parser.add_argument('--assets', required=True)
    parser.add_argument('--output', required=True)
    parser.add_argument('--simulation-content', help='Prepared shared-authority content directory; enables experimental simulation.')
    options = parser.parse_args()
    project = pathlib.Path(__file__).resolve().parents[1]
    output = pathlib.Path(options.output).resolve()
    if output.exists():
        raise SystemExit('Choose a new output directory for an immutable release.')
    simulation = pathlib.Path(options.simulation_content).resolve() if options.simulation_content else None
    prepared = simulation_files(simulation) if simulation else []
    if simulation:
        pin = json.loads((project / 'simulation/package.json').read_text())
        if hashlib.sha256((simulation / 'manifest.json').read_bytes()).hexdigest() != pin['manifest']:
            raise SystemExit('Incompatible simulation content manifest')
    manifest = json.loads((project / 'third_party/msquic/manifest.json').read_text())
    installed_quic = subprocess.check_output(['dpkg-query', '-W', '-f=${Version}', 'libmsquic'], text=True).strip()
    if installed_quic != manifest['version']:
        raise SystemExit('Install the pinned libmsquic version: ' + manifest['version'])
    for name, expected in manifest['files'].items():
        if hashlib.sha256((project / 'third_party/msquic' / name).read_bytes()).hexdigest() != expected:
            raise SystemExit('Pinned MsQuic header or license mismatch: ' + name)
    build = project / ('out/linux-online-simulation' if simulation else 'out/linux-online')
    subprocess.run(['cmake', '-S', str(project), '-B', str(build), '-DCMAKE_BUILD_TYPE=Release',
                    '-DMULTIPLAYER_ONLINE=ON', '-DMULTIPLAYER_BUILD_CLIENT=OFF', '-DMULTIPLAYER_BUILD_SERVER=ON', '-DMULTIPLAYER_SIMULATION=' + ('ON' if simulation else 'OFF'),
                    '-DMULTIPLAYER_PRODUCT_VERSION=' + options.product_version,
                    '-Dquic_include=' + str(project / 'third_party/msquic')], check=True)
    contract_path = build / 'online-contract.json'
    contract = json.loads(contract_path.read_text())
    expected = pin['build'] if simulation else json.loads((project / 'online-contract.json').read_bytes())['build']
    if options.product_version:
        expected = hashlib.sha256(f'{expected}:vector-release:{options.product_version}'.encode()).hexdigest()
    if contract['build'] != expected:
        raise SystemExit('Incompatible simulation build')
    subprocess.run(['cmake', '--build', str(build), '--parallel', '2'], check=True)
    subprocess.run(['ctest', '--test-dir', str(build), '--output-on-failure'], check=True)
    with release_directory(output) as candidate:
        package_release(project, build, candidate, pathlib.Path(options.assets).resolve(), simulation, prepared, contract)
    print(output)


def package_release(project, build, output, assets, simulation, prepared, contract):
    contract_path = build / 'online-contract.json'
    (output / 'bin').mkdir()
    shutil.copy2(build / 'vector-game-server', output / 'bin')
    for name in ['hunter_geometry.json', 'hunter_immunity.json']:
        data = (assets / name).read_bytes()
        if hashlib.sha256(data).hexdigest() != contract['files']['worker/' + name]:
            raise SystemExit('Online Hunter resource mismatch: ' + name)
    from stage_preparation import stage
    stage(output / 'prepare', bool(simulation))
    subprocess.run(['dotnet', 'publish', str(project / 'server/master/VectorMaster.csproj'), '-c', 'Release',
                    '-p:OnlineContractFile=' + str(contract_path), '-o', str(output / 'master')], check=True)
    subprocess.run(['dotnet', 'publish', str(project / 'server/admin/VectorAdmin.csproj'), '-c', 'Release',
                    '-o', str(output / 'admin')], check=True)
    shutil.copytree(project / 'third_party/msquic', output / 'licenses/MsQuic', ignore=shutil.ignore_patterns('*.h'))
    shutil.copy2(project / 'third_party/json/LICENSE.MIT', output / 'licenses/nlohmann-json.LICENSE')
    shutil.copy2(project / 'LICENSE', output / 'licenses/VectorMultiplayer.LICENSE')
    shutil.copy2(project / 'server/LICENSE', output / 'licenses/VectorServer.LICENSE')
    shutil.copy2(contract_path, output / 'online-contract.json')
    shutil.copy2(project / 'server/README.md', output / 'README.md')
    shutil.copy2(project / 'server/operations.md', output / 'operations.md')
    source_files = {}
    for name in ['client', 'shared', 'simulation', 'server/game', 'server/master', 'server/admin', 'tests', 'tools', 'third_party/msquic', 'third_party/json']:
        if not (project / name).is_dir():
            continue
        for file in sorted((project / name).rglob('*')):
            if file.is_file() and not any(part in ['bin', 'obj', '__pycache__'] for part in file.relative_to(project).parts):
                source_files[file.relative_to(project).as_posix()] = hashlib.sha256(file.read_bytes()).hexdigest()
    for name in ['CMakeLists.txt', 'CMakePresets.json', 'mod.json', 'online-contract.json', 'modes.json', 'LICENSE', 'server/LICENSE']:
        source_files[name] = hashlib.sha256((project / name).read_bytes()).hexdigest()
    artifacts = {file.relative_to(output).as_posix(): hashlib.sha256(file.read_bytes()).hexdigest()
                 for file in sorted(output.rglob('*')) if file.is_file()}
    report = {'contract': contract, 'sources': source_files, 'artifacts': artifacts,
              'simulation': {str(relative): hashlib.sha256((simulation / relative).read_bytes()).hexdigest()
                             for relative in prepared},
              'runtimes': [' '.join(line.split()[:2]) for line in
                           subprocess.check_output(['dotnet', '--list-runtimes'], text=True).splitlines()],
              'tools': {program: subprocess.check_output(command, text=True).splitlines()[0]
                        for program, command in [('cmake', ['cmake', '--version']), ('cxx', ['g++', '--version']),
                                                 ('dotnet', ['dotnet', '--version']),
                                                 ('msquic', ['dpkg-query', '-W', '-f=${Version}', 'libmsquic'])]}}
    (output / 'release.json').write_text(json.dumps(report, indent=2) + '\n')


if __name__ == '__main__':
    main()