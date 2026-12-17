import argparse
import hashlib
import json
import os
import pathlib
import pwd
import grp
import secrets
import shutil
import subprocess
import time
import urllib.parse
import urllib.request

SERVICES = ['vector-alpha-game.service', 'vector-alpha-master.service']
HEARTBEAT = 'vector-alpha-heartbeat.service'
CONFIG = pathlib.Path('/etc/vector-alpha')
STATE = pathlib.Path('/var/lib/vector-alpha/state')
UNITS = pathlib.Path('/etc/systemd/system')


def command(*arguments):
    subprocess.run(arguments, check=True, stdout=subprocess.DEVNULL)


def write_private(path, value, group, mode=0o640):
    temporary = path.with_suffix('.pending')
    descriptor = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL, mode)
    try:
        with os.fdopen(descriptor, 'w') as output:
            os.fchown(output.fileno(), 0, grp.getgrnam(group).gr_gid)
            output.write(json.dumps(value, indent=2) + '\n')
        temporary.replace(path)
    except BaseException:
        temporary.unlink(missing_ok=True)
        raise


def stop_services():
    subprocess.run(['systemctl', 'stop', HEARTBEAT], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    command('systemctl', 'stop', *SERVICES)


def verify_release(release):
    report = json.loads((release / 'release.json').read_text())
    for name, expected in report['artifacts'].items():
        file = (release / name).resolve()
        if not file.is_relative_to(release.resolve()) or hashlib.sha256(file.read_bytes()).hexdigest() != expected:
            raise RuntimeError('Release artifact verification failed')
    return report


def master_origin(value):
    try:
        parsed = urllib.parse.urlsplit(value)
        if (parsed.scheme != 'https' or not parsed.hostname or parsed.username is not None
                or parsed.password is not None or parsed.path not in ('', '/')
                or parsed.query or parsed.fragment or parsed.port == 0
                or any(character.isspace() or ord(character) < 32 for character in value)
                or '\\' in value):
            raise ValueError('Expected an HTTPS origin without credentials, path, query or fragment')
        return value.rstrip('/')
    except ValueError as error:
        raise argparse.ArgumentTypeError(str(error)) from error


def wait_healthy(origin, contract=None):
    deadline = time.monotonic() + 25
    while time.monotonic() < deadline:
        try:
            with urllib.request.urlopen(origin + '/healthz', timeout=3) as response:
                body = response.read()
                if response.status != 200:
                    continue
                if contract is None:
                    return
                health = json.loads(body)
                if all(health.get(field) == contract[field] for field in ('api', 'protocol', 'build', 'resources')):
                    return
        except (OSError, ValueError, KeyError):
            pass
        time.sleep(.25)
    raise RuntimeError('HTTPS service verification failed')


def wait_game_policy(status_file, admin_file):
    cache_file = admin_file.with_name(admin_file.name + '.master')
    deadline = time.monotonic() + 25
    while time.monotonic() < deadline:
        try:
            status = json.loads(status_file.read_text())
            cache = json.loads(cache_file.read_text())
            admission = json.loads(admin_file.read_text())['accepting']
            now = int(time.time())
            if (cache['instance'] == status['instance'] and now - 8 <= cache['time'] <= status['time'] <= now + 2
                    and status['accepting'] is admission):
                return
        except (OSError, ValueError, TypeError, KeyError):
            pass
        time.sleep(.25)
    raise RuntimeError('Game server did not synchronize the central moderation policy')


def backup(destination):
    if destination.exists():
        raise RuntimeError('Choose a new backup directory')
    destination.mkdir(parents=True, mode=0o700)
    os.chmod(destination, 0o700)
    paths = ['opt/vector-alpha', 'etc/vector-alpha', 'var/lib/vector-alpha']
    if pathlib.Path('/usr/local/sbin/vector-alpha-renew').is_file():
        paths.append('usr/local/sbin/vector-alpha-renew')
    paths += [str(path.relative_to(path.anchor)) for path in UNITS.glob('vector-alpha*')
              if path.is_file() or (path.is_dir() and path.name.endswith('.d'))]
    try:
        command('systemctl', 'stop', *SERVICES)
        archive_installation(destination, paths)
    except Exception:
        command('systemctl', 'start', *SERVICES)
        raise


def archive_digest(path):
    with path.open('rb') as archive:
        return hashlib.file_digest(archive, 'sha256').hexdigest()


def archive_installation(destination, paths):
    archive = destination / 'previous.tar'
    command('tar', '--acls', '--xattrs', '--numeric-owner', '-cpf', str(archive), '-C', '/', *paths)
    os.chmod(archive, 0o600)
    restored = destination / 'restore-check'
    restored.mkdir(mode=0o700)
    command('tar', '--acls', '--xattrs', '--numeric-owner', '-xpf', str(archive), '-C', str(restored))
    checked = 0
    for relative in paths:
        source = pathlib.Path('/') / relative
        files = list(source.rglob('*')) if source.is_dir() else [source]
        for file in files:
            copy = restored / file.relative_to('/')
            if file.is_symlink():
                if not copy.is_symlink() or os.readlink(file) != os.readlink(copy):
                    raise RuntimeError('Backup link verification failed')
            elif file.is_file():
                if hashlib.sha256(file.read_bytes()).digest() != hashlib.sha256(copy.read_bytes()).digest():
                    raise RuntimeError('Backup content verification failed')
                if file.stat().st_mode != copy.stat().st_mode or file.stat().st_uid != copy.stat().st_uid or file.stat().st_gid != copy.stat().st_gid:
                    raise RuntimeError('Backup permissions verification failed')
                checked += 1
    metadata = {'archive_sha256': archive_digest(archive), 'verified_files': checked,
                'previous_game_sha256': hashlib.sha256(pathlib.Path('/opt/vector-alpha/bin/vector-game-server').read_bytes()).hexdigest(),
                'previous_master_sha256': hashlib.sha256(pathlib.Path('/opt/vector-alpha/master/VectorMaster.dll').read_bytes()).hexdigest()}
    (destination / 'verification.json').write_text(json.dumps(metadata, indent=2) + '\n')
    print(json.dumps({'backup': str(destination), **metadata}), flush=True)


def verify_backup(destination):
    expected = json.loads((destination / 'verification.json').read_text())
    for name in ('archive_sha256', 'previous_game_sha256', 'previous_master_sha256'):
        value = expected.get(name) if isinstance(expected, dict) else None
        if not isinstance(value, str) or len(value) != 64 or any(c not in '0123456789abcdef' for c in value):
            raise RuntimeError('Invalid backup verification metadata')
    if archive_digest(destination / 'previous.tar') != expected['archive_sha256']:
        raise RuntimeError('Backup archive differs from the verified copy')
    return expected


def rollback(destination, origin):
    expected = verify_backup(destination)
    stop_services()
    subprocess.run(['systemctl', 'disable', HEARTBEAT], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    heartbeat_unit = UNITS / HEARTBEAT
    if heartbeat_unit.exists():
        heartbeat_unit.unlink()
    command('tar', '--acls', '--xattrs', '--numeric-owner', '-xpf', str(destination / 'previous.tar'), '-C', '/')
    command('systemctl', 'daemon-reload')
    command('systemctl', 'start', 'vector-alpha-master.service', 'vector-alpha-game.service')
    wait_healthy(origin)
    for path, key in [('/opt/vector-alpha/bin/vector-game-server', 'previous_game_sha256'),
                      ('/opt/vector-alpha/master/VectorMaster.dll', 'previous_master_sha256')]:
        if hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest() != expected[key]:
            raise RuntimeError('Restored binary differs from the verified backup')
    print(json.dumps({'rollback': 'PASS', 'backup': str(destination)}), flush=True)


def update_release_configuration(master, game, contract, data, simulation=False):
    selected = next(node for node in master['nodes'] if node['id'] == game['node'])
    if selected['key'] != game['node_key']:
        raise RuntimeError('Existing master and game ticket keys differ')
    for node in master['nodes']:
        if node is selected or 'heartbeat_key' not in node:
            node['heartbeat_key'] = secrets.token_hex(32)
        node.pop('status_file', None)
    game['capacity'] = contract['capacity']
    game['require_fresh_central_policy'] = True
    game['mode'] = 'mixed'
    for name in ('hunter_geometry', 'hunter_immunity', 'series_sites'):
        game[name] = str(data / (name + '.json'))
    if simulation:
        game['simulation_directory'] = str(data / 'simulation')
    else:
        game.pop('simulation_directory', None)
    master['policy_file'] = 'policy.json'
    return selected


def install(release, identifier, origin, data):
    report = verify_release(release)
    target = pathlib.Path('/opt/vector/releases') / identifier
    if not target.exists():
        shutil.copytree(release, target)
        for path in target.rglob('*'):
            os.chown(path, 0, 0)
            if path.is_file():
                os.chmod(path, 0o755 if path.name == 'vector-game-server' else 0o644)
    verify_release(target)
    if (target / 'release.json').read_bytes() != (release / 'release.json').read_bytes():
        raise RuntimeError('Existing release identifier belongs to different build inputs')
    master_file = CONFIG / 'master/master.json'
    game_file = CONFIG / 'game/game.json'
    master = json.loads(master_file.read_text())
    game = json.loads(game_file.read_text())
    selected = update_release_configuration(master, game, report['contract'], data, bool(report['simulation']))
    admin_path = pathlib.Path(game['admin'])
    if not admin_path.is_absolute():
        admin_path = game_file.parent / admin_path
    admin = json.loads(admin_path.read_text())
    admin.setdefault('master_ban', [])
    STATE.mkdir(parents=True, exist_ok=True)
    os.chown(STATE, pwd.getpwnam('vector-game').pw_uid, grp.getgrnam('vector-alpha-state').gr_gid)
    os.chmod(STATE, 0o2770)
    write_private(STATE / 'admin.json', admin, 'vector-alpha-state', 0o660)
    game['admin'] = str(STATE / 'admin.json')
    policy = CONFIG / 'master/policy.json'
    if not policy.exists():
        write_private(policy, {'ban': []}, 'vector-master')
    write_private(master_file, master, 'vector-master')
    write_private(game_file, game, 'vector-game')
    status_path = game_file.parent / game['status']
    write_private(CONFIG / 'master/heartbeat.json', {'endpoint': origin + '/v3/node/heartbeat',
                  'key': selected['heartbeat_key'], 'status_file': str(status_path), 'admin_file': game['admin']}, 'vector-master')
    for name, old, new in [(SERVICES[0], '/opt/vector-alpha/bin/vector-game-server', str(target / 'bin/vector-game-server')),
                           (SERVICES[1], '/opt/vector-alpha/master/VectorMaster.dll', str(target / 'master/VectorMaster.dll'))]:
        file = UNITS / name
        text = file.read_text()
        if old not in text and new not in text:
            raise RuntimeError('Unexpected service executable')
        text = text.replace(old, new)
        if 'LogRateLimitBurst=' not in text:
            text = text.replace('[Service]\n', '[Service]\nLogRateLimitIntervalSec=30s\nLogRateLimitBurst=200\n')
        text = text.replace('Environment=Logging__LogLevel__Microsoft.AspNetCore=Warning\n', '')
        if name == SERVICES[1] and 'Logging__LogLevel__Default' not in text:
            text = text.replace('[Service]\n', '[Service]\nEnvironment=Logging__LogLevel__Default=Warning\n')
        file.write_text(text)
    (UNITS / HEARTBEAT).write_text('[Unit]\nDescription=Vector online signed heartbeat and policy updates\n'
        'After=network-online.target vector-alpha-game.service vector-alpha-master.service\nWants=network-online.target\n'
        '[Service]\nType=simple\nUser=vector-master\nGroup=vector-master\nSupplementaryGroups=vector-alpha-state\n'
        f'ExecStart=/usr/bin/dotnet {target}/master/VectorMaster.dll heartbeat /etc/vector-alpha/master/heartbeat.json\n'
        'Restart=on-failure\nRestartSec=2\nUMask=0007\nNoNewPrivileges=true\nPrivateTmp=true\nProtectHome=true\n'
        'LogRateLimitIntervalSec=30s\nLogRateLimitBurst=200\n'
        'ProtectSystem=strict\nReadWritePaths=/var/lib/vector-alpha/state\n'
        'RestrictAddressFamilies=AF_INET AF_INET6 AF_UNIX\n[Install]\nWantedBy=multi-user.target\n')
    command('systemctl', 'daemon-reload')
    command('systemctl', 'enable', HEARTBEAT)
    command('systemctl', 'start', 'vector-alpha-master.service', 'vector-alpha-game.service', HEARTBEAT)
    wait_healthy(origin, report['contract'])
    wait_game_policy(status_path, pathlib.Path(game['admin']))
    command('systemctl', 'is-active', *SERVICES, HEARTBEAT)
    print(json.dumps({'installed': str(target), 'api': report['contract']['api'], 'build': report['contract']['build'],
                      'game_sha256': report['artifacts']['bin/vector-game-server'],
                      'master_sha256': report['artifacts']['master/VectorMaster.dll']}), flush=True)


def main():
    parser = argparse.ArgumentParser(description='Install or restore a release on the vector-alpha systemd layout.')
    parser.add_argument('action', choices=['replace', 'rollback', 'reapply'])
    parser.add_argument('--release')
    parser.add_argument('--data', type=pathlib.Path, help='Private directory prepared on the host with --server')
    parser.add_argument('--id')
    parser.add_argument('--master-url', required=True, type=master_origin)
    parser.add_argument('--backup', required=True)
    options = parser.parse_args()
    if options.action != 'rollback' and (not options.release or not options.id):
        parser.error('--release and --id are required for replace and reapply')
    if options.id is not None and (not options.id or any(
            char not in 'abcdefghijklmnopqrstuvwxyz0123456789-' for char in options.id)):
        parser.error('Invalid release identifier')
    if os.geteuid() != 0:
        raise SystemExit('Run through the authorized sudo account')
    destination = pathlib.Path(options.backup).resolve()
    if not destination.is_relative_to('/var/backups/vector-alpha'):
        raise SystemExit('Expected the protected Vector backup root')
    if options.action == 'rollback':
        rollback(destination, options.master_url)
        return
    release = pathlib.Path(options.release).resolve()
    if not options.data:
        parser.error('--data is required for replace and reapply')
    data = options.data.resolve(strict=True)
    verify_release(release)
    command('python3', '-B', release / 'prepare/tools/prepare_local_content.py',
            '--server', '--verify', '--output', data)
    if options.action == 'replace':
        backup(destination)
    else:
        verify_backup(destination)
    try:
        if options.action == 'reapply':
            stop_services()
        install(release, options.id, options.master_url, data)
    except Exception:
        rollback(destination, options.master_url)
        raise


if __name__ == '__main__':
    main()