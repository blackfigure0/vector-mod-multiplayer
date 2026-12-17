import argparse
import concurrent.futures
import contextlib
import hashlib
import json
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import time
import zipfile


def unpack(archive, directory):
    with zipfile.ZipFile(archive) as package:
        names = [entry.filename for entry in package.infolist() if not entry.is_dir()]
        assert len(names) == len(set(names))
        package.extractall(directory)
    return {path: hashlib.sha256((directory / path).read_bytes()).hexdigest() for path in names}


@contextlib.contextmanager
def process(command):
    child = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             creationflags=subprocess.CREATE_NO_WINDOW)
    try:
        yield child
    finally:
        if child.poll() is None:
            child.kill()
        child.wait(timeout=5)


def send(worker, message):
    data = b'J' + json.dumps(message).encode()
    worker.stdin.write(struct.pack('<I', len(data)) + data)
    worker.stdin.flush()


def wait_for(worker, expected):
    while True:
        size, = struct.unpack('<I', worker.stdout.read(4))
        packet = worker.stdout.read(size)
        if packet.startswith(b'J'):
            message = json.loads(packet[1:])
            if message['type'] == expected:
                return message
            if message['type'] == 'bridge_status' and message.get('terminal'):
                raise RuntimeError(message.get('reason', 'Worker failed'))


def direct_connect(client, server):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.bind(('127.0.0.1', 0))
        endpoint = '127.0.0.1:' + str(probe.getsockname()[1])
    config = server / 'server.json'
    settings = json.loads(config.read_bytes())
    assert settings['admission'] == 'open' and 'discovery' not in settings
    settings['listen'] = endpoint
    config.write_text(json.dumps(settings))
    with process([server / 'vector-game-server.exe', config]) as game:
        status = server / settings['status']
        deadline = time.monotonic() + 40
        while not status.exists():
            if game.poll() is not None or time.monotonic() >= deadline:
                raise RuntimeError('Dedicated server did not start')
            time.sleep(.05)
        assert json.loads(status.read_bytes())['accepting']
        with concurrent.futures.ThreadPoolExecutor(1) as reader:
            with process([client / 'resources/worker/vector-multiplayer-worker.exe', 'bridge']) as worker:
                send(worker, {'type': 'attach', 'role': 'local', 'address': endpoint, 'a': 0})
                assert reader.submit(wait_for, worker, 'welcome').result(15)['player'] > 0
                send(worker, {'type': 'time_ping', 'token': 27})
                assert reader.submit(wait_for, worker, 'time_pong').result(5)['token'] == 27
                ports = subprocess.check_output(['powershell.exe', '-NoProfile', '-Command',
                    f'Get-NetUDPEndpoint -OwningProcess {game.pid},{worker.pid} -ErrorAction Stop | '
                    'Select-Object -ExpandProperty LocalPort'], timeout=20).split()
                assert endpoint.split(':')[1].encode() in ports and b'27898' not in ports
                send(worker, {'type': 'disconnect'})
                assert worker.wait(timeout=5) == 0


def main():
    parser = argparse.ArgumentParser(description='Verify trusted Windows client and dedicated server packages.')
    parser.add_argument('client', type=Path)
    parser.add_argument('server', type=Path)
    parser.add_argument('--game', type=Path, required=True)
    parser.add_argument('--inventory', type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        client, server = Path(temp) / 'client', Path(temp) / 'server'
        files = unpack(args.client, client)
        dedicated = unpack(args.server, server)
        project = Path(__file__).resolve().parents[1]
        gpl = (project / 'LICENSE').read_bytes()
        agpl = (project / 'server/LICENSE').read_bytes()
        assert b'SPDX-License-Identifier: GPL-3.0-only' in gpl
        assert b'SPDX-License-Identifier: AGPL-3.0-only' in agpl
        assert json.loads((client / 'mod.json').read_bytes())['license'] == 'GPL-3.0-only'
        assert (client / 'resources/licenses/VectorMultiplayer.LICENSE').read_bytes() == gpl
        assert (server / 'licenses/VectorMultiplayer.LICENSE').read_bytes() == gpl
        assert (server / 'licenses/VectorServer.LICENSE').read_bytes() == agpl
        assert 'bin/mod.dll' in files
        assert {p for p in files if p.endswith('.exe')} == {
            'resources/worker/vector-multiplayer-worker.exe', 'resources/prepare/runtime/python.exe'}
        assert not any('server' in p.lower() or p.endswith(('.pem', '.cmd')) for p in files)
        assert {p for p in dedicated if p.endswith('.exe')} == {'vector-game-server.exe', 'prepare/runtime/python.exe'}
        assert 'mod.json' not in dedicated and 'bin/mod.dll' not in dedicated
        assert files['resources/online-contract.json'] == dedicated['online-contract.json']
        for root, package, flags in [(client / 'resources', files, []), (server, dedicated, ['--server'])]:
            for path in package:
                assert Path(path).name not in {'infected.xml', 'infected.dz', 'clips.bin', 'catalog.json',
                                               'hunter_geometry.json', 'hunter_immunity.json', 'series_sites.json', 'macros.json'}
                assert '/levels/' not in path and '/clips/' not in path
            command = [root / 'prepare/runtime/python.exe', '-B', root / 'prepare/tools/prepare_local_content.py',
                       '--output', root, *flags]
            subprocess.run([*command, '--game', args.game], check=True)
            subprocess.run([*command, '--verify'], check=True)
        assert not (client / 'resources/series_sites.json').exists()
        sites = server / json.loads((server / 'server.json').read_bytes())['series_sites']
        assert len(json.loads(sites.read_bytes())) == 40
        direct_connect(client, server)
        if args.inventory:
            args.inventory.write_text(json.dumps({'client': files, 'server': dedicated}, indent=2))
        print(f'PASS {len(files)} client and {len(dedicated)} server files, open QUIC admission, '
              'time exchange, no discovery port and clean worker shutdown')


if __name__ == '__main__':
    main()