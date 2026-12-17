import argparse
import base64
import contextlib
import concurrent.futures
import hashlib
import hmac
import json
import os
import pathlib
import secrets
import ssl
import subprocess
import tempfile
import time
import urllib.error
import urllib.request


def write_json(path, value):
    temporary = path.with_suffix('.tmp')
    temporary.write_text(json.dumps(value), encoding='utf-8')
    deadline = time.monotonic() + 1
    while True:
        try:
            temporary.replace(path)
            return
        except PermissionError:
            if os.name != 'nt' or time.monotonic() >= deadline:
                raise
            time.sleep(.025)


@contextlib.contextmanager
def run_service(command, log_path, env=None):
    with log_path.open('wb') as log:
        flags = subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0
        process = subprocess.Popen(command, stdout=log, stderr=log, env=env, creationflags=flags)
        try:
            yield process
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=4)


def wait_ready(process, callback, timeout=15):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError('Service exited before readiness')
        try:
            if callback():
                return
        except (OSError, ValueError, urllib.error.URLError):
            pass
        time.sleep(.2)
    raise AssertionError('Readiness timed out')


def heartbeat_signature(report, key):
    fields = ['heartbeat-v3', report['node'], report['players'], report['capacity'], int(report['accepting']),
              report['time'], report['instance'], report['api'], report['protocol'], report['build'],
              report['resources'], report['mode']]
    if report.get('lobbies') is not None:
        canonical = json.dumps(report['lobbies'], separators=(',', ':'), ensure_ascii=True)
        fields.append(base64.b64encode(canonical.encode()).decode())
    if report.get('lobby_codes') is not None:
        canonical = json.dumps(report['lobby_codes'], separators=(',', ':'), ensure_ascii=True)
        fields.extend(('codes', base64.b64encode(canonical.encode()).decode()))
    if report.get('presence') is not None:
        serialized = lambda value: base64.b64encode(json.dumps(value, separators=(',', ':')).encode()).decode()
        fields.extend(('queue', int(report['hunter']), serialized(report['presence']), serialized(report.get('seat'))))
    if report.get('departures') is not None:
        canonical = json.dumps(report['departures'], separators=(',', ':'), ensure_ascii=True)
        fields.extend(('departures', base64.b64encode(canonical.encode()).decode()))
    return hmac.digest(bytes.fromhex(key), '.'.join(map(str, fields)).encode(), 'sha256').hex()


def wait_for_policy(request, expected, previous, timeout=1.5):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        status, payload = request()
        if status == expected:
            return payload
        assert status == previous, f'Unexpected response during policy refresh: {status}'
        time.sleep(.05)
    raise AssertionError(f'Policy response {expected} did not arrive within {timeout:g}s')


def run(options, folder):
    contract = json.loads(pathlib.Path(options.contract).read_text())
    compatibility = {name: contract[name] for name in ['api', 'protocol', 'build', 'resources']}
    cert, key, pfx = [folder / name for name in ['tls.pem', 'key.pem', 'tls.pfx']]
    subprocess.run([options.openssl, 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', str(key),
                    '-out', str(cert), '-days', '1', '-subj', '/CN=localhost',
                    '-addext', 'subjectAltName=DNS:localhost,IP:127.0.0.1'], check=True, capture_output=True)
    password = secrets.token_hex(16)
    subprocess.run([options.openssl, 'pkcs12', '-export', '-inkey', str(key), '-in', str(cert), '-out', str(pfx),
                    '-passout', 'env:VECTOR_TEST_PFX_PASSWORD'], check=True, capture_output=True,
                   env=os.environ | {'VECTOR_TEST_PFX_PASSWORD': password})
    subprocess.run([options.clients, str(cert), str(key)], check=True)
    context = ssl.create_default_context(cafile=str(cert))
    origin = f'https://127.0.0.1:{options.port_base + 1}'

    def response_for(route, body, signature=None):
        headers = {'Content-Type': 'application/json'}
        if signature is not None:
            headers['X-Vector-Heartbeat'] = signature
        request = urllib.request.Request(origin + route, json.dumps(body).encode(), headers)
        try:
            with urllib.request.urlopen(request, context=context, timeout=4) as response:
                return response.status, json.load(response)
        except urllib.error.HTTPError as error:
            data = error.read()
            return error.code, json.loads(data) if data else None

    def post(route, body, expected=200, signature=None):
        status, payload = response_for(route, body, signature)
        statuses = expected if isinstance(expected, tuple) else (expected,)
        assert status in statuses, f'{route}: expected {statuses}, got {status}'
        return payload

    invitations = [secrets.token_hex(32) for _ in range(8)]
    invites = folder / 'invites.json'
    policy = folder / 'policy.json'
    restrictions = folder / 'matchmaking.json'
    restriction_expiry = int(time.time()) + 300
    write_json(invites, {hashlib.sha256(code.encode()).hexdigest(): f'test-{i}' for i, code in enumerate(invitations)})
    write_json(policy, {'ban': []})
    write_json(restrictions, {'test-1': 1, 'test-2': None, 'test-3': restriction_expiry})
    nodes = []
    configs = []
    heartbeats = []
    reports = []
    for i, port in enumerate([options.port_base, options.port_base + 2]):
        node = {'id': f'local-{i}', 'room': 'alpha', 'region': f'local-{i}', 'name': f'Local node {i}',
                'endpoint': f'127.0.0.1:{port}', 'key': secrets.token_hex(32), 'heartbeat_key': secrets.token_hex(32)}
        nodes.append(node)
        config = folder / f'game-{i}.json'
        admin = folder / f'admin-{i}.json'
        status = folder / f'status-{i}.json'
        report = folder / f'report-{i}.json'
        write_json(admin, {'accepting': True, 'ban': [], 'kick': []})
        write_json(config, {'listen': node['endpoint'], 'node': node['id'], 'room': node['room'], 'region': node['region'],
                            'capacity': 8, 'node_key': node['key'], 'certificate': str(cert), 'private_key': str(key),
                            'admin': str(admin), 'status': str(status), 'admin_status': str(report)})
        heartbeat = folder / f'heartbeat-{i}.json'
        write_json(heartbeat, {'endpoint': origin + '/v3/node/heartbeat', 'key': node['heartbeat_key'],
                              'server_certificate_sha256': hashlib.sha256(ssl.PEM_cert_to_DER_cert(cert.read_text())).hexdigest(),
                               'status_file': str(status), 'admin_file': str(admin)})
        configs.append((config, admin, status))
        heartbeats.append(heartbeat)
        reports.append(report)
    master_config = folder / 'master.json'
    penalties_file = folder / 'departures.json'
    write_json(master_config, {'invite_file': str(invites), 'policy_file': str(policy),
                               'matchmaking_restrictions_file': restrictions.name,
                               'matchmaking_penalties_file': penalties_file.name, 'nodes': nodes})
    environment = os.environ | {'ASPNETCORE_URLS': origin, 'DISCORD_ENABLED': 'false',
        'ASPNETCORE_Kestrel__Certificates__Default__Path': str(pfx),
        'ASPNETCORE_Kestrel__Certificates__Default__Password': password,
        'SSL_CERT_FILE': str(cert)}
    body = compatibility | {'invite': invitations[0]}
    join = body | {'node': 'local-0'}

    def candidates(preferred=''):
        directory = post('/v3/directory', body)['nodes']
        for node in directory:
            node['ping_ms'] = 10 if node['id'] == 'local-0' else 20
        candidate_file = folder / 'candidates.json'
        write_json(candidate_file, directory)
        result = subprocess.check_output([options.clients, '--candidates', str(candidate_file), preferred], timeout=4)
        return json.loads(result)

    def probe(grant, filename):
        target = folder / filename
        target.write_text(grant['endpoint'] + '\n' + grant['ticket'] + '\n', encoding='ascii')
        subprocess.run([options.clients, '--probe', str(cert), str(target)], check=True, timeout=10)

    def heartbeat(report, node=nodes[0], expected=200, forged=False):
        signature = heartbeat_signature(report, node['heartbeat_key'])
        return post('/v3/node/heartbeat', report, expected, '0' * 64 if forged else signature)

    def queue(index, operation, **options):
        return post('/v3/queue', compatibility | {'invite': invitations[index], 'operation': operation} | options)

    with contextlib.ExitStack() as stack:
        games = [stack.enter_context(run_service([options.server, str(config[0])], folder / f'game-{i}.log'))
                 for i, config in enumerate(configs)]
        for game, (_, _, status) in zip(games, configs):
            wait_ready(game, status.is_file)
        master = stack.enter_context(run_service([options.dotnet, options.master, str(master_config)],
                                                 folder / 'master.log', environment))
        def healthy():
            with urllib.request.urlopen(origin + '/healthz', context=context, timeout=1) as response:
                return json.load(response)['build'] == contract['build']
        wait_ready(master, healthy)
        post('/v1/join', {}, 410)
        for changed in [{'api': 1}, {'protocol': 26}, {'build': '0' * 64}, {'resources': '0' * 64}]:
            post('/v3/directory', body | changed, 409)
        post('/v3/directory', body | {'invite': secrets.token_hex(32)}, 403)
        assert post('/v3/directory', body)['nodes'] == []
        assert post('/v3/join', join, 503)['code'] == 'node_unavailable'
        report = json.loads(configs[0][2].read_text())
        report.pop('presence', None)
        report.pop('seat', None)
        heartbeat(report, expected=403, forged=True)
        heartbeat(report | {'time': int(time.time()) - 20}, expected=403)
        heartbeat(report | {'capacity': 51}, expected=403)
        heartbeat(report)
        heartbeat(report, expected=403)
        assert len(post('/v3/directory', body)['nodes']) == 1
        report['time'] += 1
        heartbeat(report | {'players': 50, 'capacity': 50})
        assert post('/v3/join', join, 503)['code'] == 'room_full'
        report['time'] += 1
        heartbeat(report | {'players': 7, 'accepting': False})
        assert post('/v3/join', join, 503)['code'] == 'room_closed'
        time.sleep(2.1)
        workers = [stack.enter_context(run_service([options.dotnet, options.master, 'heartbeat', str(config)],
                                                   folder / f'heartbeat-{i}.log', environment))
                   for i, config in enumerate(heartbeats)]
        def both_nodes_accepting_empty():
            directory = post('/v3/directory', body)['nodes']
            return len(directory) == 2 and all(node['players'] == 0 for node in directory)
        wait_ready(master, both_nodes_accepting_empty)
        assert {node['id'] for node in post('/v3/directory', body)['nodes']} == {'local-0', 'local-1'}
        for mode in ('versus', 'one_life', 'hunter'):
            denied = queue(2, 'enqueue', mode=mode)
            assert denied['state'] == 'idle' and denied['error'] == 'matchmaking_restricted'
            assert 'restricted_until' not in denied
        timed_denial = queue(3, 'enqueue', mode='versus')
        assert timed_denial['error'] == 'matchmaking_restricted' and timed_denial['restricted_until'] == restriction_expiry
        with contextlib.ExitStack() as lobby_clients:
            owners = []
            releases = []
            code_files = []
            for index, title in enumerate(('Public practice', 'Private practice')):
                grant = post('/v3/join', compatibility | {'invite': invitations[index], 'node': f'local-{index}'})
                filename = folder / f'lobby-{index}.json'
                release = folder / f'lobby-release-{index}'
                releases.append(release)
                code_file = folder / f'lobby-code-{index}.txt'
                code_files.append(code_file)
                write_json(filename, grant | {'name': title, 'invite_only': index == 1, 'release': str(release),
                                              'code_file': str(code_file)})
                owners.append(lobby_clients.enter_context(run_service([options.clients, '--lobby', str(cert), str(filename)],
                                                                       folder / f'lobby-{index}.log')))
            for index, owner in enumerate(owners):
                wait_ready(owner, lambda: 'Lobby created' in (folder / f'lobby-{index}.log').read_text())
            wait_ready(master, lambda: len(post('/v3/lobbies', body)['lobbies']) == 1)
            entry, = post('/v3/lobbies', body)['lobbies']
            assert entry['node'] == 'local-0' and entry['lobby']['name'] == 'Public practice'
            assert 'members' not in entry['lobby'] and 'owner' not in entry['lobby']
            post('/v3/lobbies', body | {'invite': secrets.token_hex(32)}, 403)
            assert post('/v3/join', body | {'node': entry['node'], 'instance': '0' * 32}, 503)['code'] == 'node_unavailable'
            visitor = post('/v3/join', compatibility | {'invite': invitations[2],
                                                         'node': entry['node'], 'instance': entry['instance']})
            visitor_file = folder / 'lobby-visitor.json'
            write_json(visitor_file, visitor | {'lobby': entry['lobby']['id']})
            subprocess.run([options.clients, '--lobby', str(cert), str(visitor_file)], check=True, timeout=10)
            private_code = code_files[1].read_text()
            assert len(private_code) == 8 and private_code not in json.dumps(post('/v3/lobbies', body))
            code_request = compatibility | {'invite': invitations[3], 'code': private_code}
            for _ in range(5):
                destination = post('/v3/lobby/resolve', code_request, (200, 404))
                if 'lobby' in destination:
                    break
                time.sleep(1)
            assert destination['node'] == 'local-1' and private_code not in json.dumps(destination)
            private_grant = post('/v3/join', compatibility | {'invite': invitations[3],
                                                               'node': destination['node'], 'instance': destination['instance']})
            private_file = folder / 'private-visitor.json'
            write_json(private_file, private_grant | {'lobby': destination['lobby'], 'code': private_code})
            subprocess.run([options.clients, '--lobby', str(cert), str(private_file)], check=True, timeout=10)
            invalid = compatibility | {'invite': invitations[4], 'code': 'INVALID0'}
            for _ in range(6):
                assert post('/v3/lobby/resolve', invalid, 404)['code'] == 'lobby_code_not_found'
            post('/v3/lobby/resolve', invalid, 429)
            for release in releases:
                release.touch()
            for owner in owners:
                assert owner.wait(timeout=10) == 0
        wait_ready(master, both_nodes_accepting_empty)
        wait_ready(master, lambda: not post('/v3/lobbies', body)['lobbies'])
        assert post('/v3/lobby/resolve', body | {'code': private_code}, 404)['code'] == 'lobby_code_not_found'
        stale_row_grant = post('/v3/join', body | {'node': entry['node'], 'instance': entry['instance']})
        stale_row_file = folder / 'closed-lobby-visitor.json'
        write_json(stale_row_file, stale_row_grant | {'lobby': entry['lobby']['id'], 'expected_error': 'lobby_unavailable'})
        subprocess.run([options.clients, '--lobby', str(cert), str(stale_row_file)], check=True, timeout=10)
        print('PASS: signed status advertises public lobbies across nodes and keeps private lobbies hidden', flush=True)
        print('PASS: private lobby code resolves across nodes, rate limits guessing and expires after departure', flush=True)
        print('PASS: restricted identities cannot enter matchmaking and can join public and private lobbies', flush=True)

        with contextlib.ExitStack() as queue_clients:
            def waiting_peer(index, node_id, name, instance=None, assignment=None):
                request = compatibility | {'invite': invitations[index], 'node': node_id}
                if assignment is not None:
                    request |= {'instance': instance, 'assignment': assignment}
                grant = post('/v3/join', request)
                config_file = folder / f'{name}.json'
                release = folder / f'{name}.release'
                loaded = folder / f'{name}.loaded'
                notice = folder / f'{name}.notice'
                write_json(config_file, grant | {'release': str(release), 'loaded': str(loaded), 'notice': str(notice),
                    'playing': str(folder / f'{name}.playing'), 'leave': str(folder / f'{name}.leave')})
                process = queue_clients.enter_context(run_service([options.clients, '--queue-peer', str(cert), str(config_file)],
                                                                   folder / f'{name}.log'))
                return process, release, loaded

            first = waiting_peer(0, 'local-0', 'queue-first')
            second = waiting_peer(1, 'local-1', 'queue-origin')
            wait_ready(master, lambda: all(any(entry['eligible'] for entry in json.loads(item[2].read_text()).get('presence', []))
                                           for item in configs))
            wait_ready(master, lambda: [node['players'] for node in post('/v3/directory', body)['nodes']] == [1, 1])
            admin_file = configs[0][1]
            report = json.loads(reports[0].read_text())
            peer, = report['roster']
            warning_id = secrets.token_hex(16)
            warning = {'id': warning_id, 'player': peer['id'], 'session': peer['session'],
                       'instance': report['instance'], 'expires': int(time.time()) + 30}
            write_json(admin_file, {'accepting': True, 'ban': [], 'kick': [], 'match_departure_warning': warning})
            warning_file = folder / 'queue-first.notice'
            wait_ready(first[0], lambda: json.loads(warning_file.read_text()) == {
                'type': 'server_notice', 'code': 'match_departure_warning', 'id': warning_id})
            wait_ready(games[0], lambda: json.loads(reports[0].read_text()).get('warning_id') == warning_id)
            assert json.loads(reports[0].read_text())['warning_result'] == 'sent'
            assert not (folder / 'queue-origin.notice').exists()
            write_json(admin_file, {'accepting': True, 'ban': [], 'kick': []})
            write_json(restrictions, {'test-0': -1})
            wait_ready(master, lambda: queue(0, 'enqueue', mode='versus')['error'] == 'matchmaking_policy_unavailable')
            assert 'ticket' in post('/v3/join', body | {'node': 'local-0'})
            assert len(post('/v3/directory', body)['nodes']) == 2
            write_json(restrictions, {'test-1': 1, 'test-2': None})
            wait_ready(master, lambda: queue(2, 'status')['error'] == 'matchmaking_restricted')
            search = queue(0, 'enqueue', mode='versus')
            if search['error'] == 'queue_requires_free_session':
                wait_ready(master, lambda: queue(0, 'enqueue', mode='versus')['error'] is None)
                search = queue(0, 'status')
            assert search['state'] == 'searching' and search['waiting']['versus'] == 1
            wait_ready(master, lambda: queue(1, 'enqueue', mode='versus')['error'] is None)
            wait_ready(master, lambda: queue(0, 'status')['state'] == 'offer', timeout=32)
            revoked_offer = queue(0, 'status')['offer']
            write_json(restrictions, {'test-0': None, 'test-2': None})
            wait_ready(master, lambda: queue(0, 'status')['error'] == 'matchmaking_restricted')
            revoked = queue(0, 'accept', assignment=revoked_offer['id'])
            assert revoked['state'] == 'idle' and revoked['error'] == 'matchmaking_restricted'
            assert queue(1, 'status')['state'] == 'searching'
            post('/v3/join', body | {'node': revoked_offer['node'], 'instance': revoked_offer['instance'],
                                     'assignment': revoked_offer['id']}, 503)
            write_json(restrictions, {'test-2': None})
            wait_ready(master, lambda: queue(0, 'enqueue', mode='versus')['error'] is None)
            wait_ready(master, lambda: queue(0, 'status')['state'] == 'offer', timeout=32)
            offer = queue(0, 'status')['offer']
            assert offer['id'] != revoked_offer['id']
            assert offer['node'] in ('local-0', 'local-1') and offer['players'] == 2
            destination_index = 0 if offer['node'] == 'local-0' else 1
            moving_index = 1 - destination_index
            remaining = (first, second)[destination_index]
            moving = (first, second)[moving_index]
            assert queue(1, 'status')['offer']['id'] == offer['id']
            assert json.loads(configs[destination_index][2].read_text())['seat'] == {'id': offer['id'], 'state': 'held'}
            assert queue(0, 'accept', assignment=offer['id'])['state'] == 'offer'
            post('/v3/join', body | {'node': offer['node'], 'instance': offer['instance'], 'assignment': offer['id']}, 503)
            assert queue(1, 'accept', assignment=offer['id'])['state'] == 'joining'
            write_json(restrictions, {f'test-{moving_index}': None, 'test-2': None})
            wait_ready(master, lambda: queue(moving_index, 'enqueue', mode='versus')['error'] == 'matchmaking_restricted')
            moving[1].touch()
            assert moving[0].wait(timeout=10) == 0
            transferred = waiting_peer(moving_index, offer['node'], 'queue-destination', offer['instance'], offer['id'])
            wait_ready(master, lambda: queue(0, 'status')['state'] == 'started')
            wait_ready(remaining[0], remaining[2].is_file)
            wait_ready(transferred[0], transferred[2].is_file)
            assert remaining[2].read_text() and remaining[2].read_text() == transferred[2].read_text()
            remaining_name = 'queue-first' if destination_index == 0 else 'queue-origin'
            wait_ready(remaining[0], (folder / f'{remaining_name}.playing').is_file)
            wait_ready(transferred[0], (folder / 'queue-destination.playing').is_file)
            (folder / 'queue-destination.leave').touch()
            automatic_notice = folder / 'queue-destination.notice'
            wait_ready(transferred[0], automatic_notice.is_file)
            first_departure = json.loads(automatic_notice.read_text())
            assert first_departure['code'] == 'match_departure_warning' and first_departure['id'] != warning_id
            saved = json.loads(penalties_file.read_text())
            assert saved['players'][f'test-{moving_index}']['stage'] == 1
            assert first_departure['id'] in saved['receipts']
            wait_ready(games[destination_index], lambda: not json.loads(configs[destination_index][2].read_text()).get('departures'))
            for process, release, _ in (remaining, transferred):
                release.touch()
                assert process.wait(timeout=10) == 0
            write_json(restrictions, {'test-2': None})
        wait_ready(master, both_nodes_accepting_empty)
        print('PASS: restriction reload revokes an open offer, preserves other searches and allows committed matches', flush=True)
        print('PASS: operator warning reaches the targeted authenticated peer without disconnecting it', flush=True)
        print('PASS: a live matchmaking departure reaches the master once and returns its warning to the client', flush=True)

        def verify_queue(mode, roster_count):
            with contextlib.ExitStack() as queue_clients:
                def waiting_peer(index, node_id, label, offer=None, infection=False):
                    request = compatibility | {'invite': invitations[index], 'node': node_id}
                    if offer is not None:
                        request |= {'instance': offer['instance'], 'assignment': offer['id']}
                    grant = post('/v3/join', request)
                    name = f'{mode}-{label}-{index}'
                    config_file, release, loaded = [folder / f'{name}.{suffix}' for suffix in ('json', 'release', 'loaded')]
                    write_json(config_file, grant | {'release': str(release), 'loaded': str(loaded), 'infection': infection})
                    process = queue_clients.enter_context(run_service(
                        [options.clients, '--queue-peer', str(cert), str(config_file)], folder / f'{name}.log'))
                    return process, release, loaded

                def release_peer(peer):
                    peer[1].touch()
                    assert peer[0].wait(timeout=10) == 0

                infection = mode == 'infection'
                peers = {index: waiting_peer(index, 'local-1' if index == 1 else 'local-0', 'origin',
                                              infection=infection) for index in range(roster_count)}
                idle = waiting_peer(7, 'local-1', 'idle', infection=infection)
                wait_ready(master, lambda: queue(7, 'enqueue', mode=mode)['error'] is None)
                assert queue(7, 'cancel')['state'] == 'idle'
                if infection:
                    unsupported = waiting_peer(6, 'local-1', 'unsupported')
                    wait_ready(master, lambda: queue(6, 'enqueue', mode=mode)['error'] == 'mode_requires_support')
                    assert queue(6, 'status')['state'] == 'idle'
                    release_peer(unsupported)

                def enqueue(index):
                    reply = queue(index, 'enqueue', mode=mode)
                    if reply['error'] is None:
                        enqueued_at.append(reply['server_now'])
                        return True
                    return False

                enqueued_at = []
                wait_ready(master, lambda: enqueue(0))
                search = queue(0, 'status')
                assert search['state'] == 'searching' and search['waiting'][mode] == 1
                for index in range(1, roster_count):
                    wait_ready(master, lambda: enqueue(index))
                wait_ready(master, lambda: queue(0, 'status')['state'] == 'offer', timeout=32)
                visible = queue(0, 'status')
                offer = visible['offer']
                first_viable = enqueued_at[{'versus': 1, 'one_life': 2, 'infection': 3}[mode]]
                reserved_at = offer['expires'] - 30
                minimum_wait, maximum_wait = (3, 5) if mode == 'infection' else (0, 1)
                assert minimum_wait <= reserved_at - enqueued_at[-1] <= maximum_wait, (enqueued_at, reserved_at)
                assert reserved_at <= offer['deadline'] - 15 <= visible['server_now']
                assert offer['node'] == 'local-0' and offer['players'] == roster_count
                for index in peers:
                    assert queue(index, 'status')['offer']['id'] == offer['id']
                assert json.loads(configs[0][2].read_text())['seat'] == {'id': offer['id'], 'state': 'held'}
                assert queue(0, 'accept', assignment=offer['id'])['state'] == 'offer'
                post('/v3/join', body | {'node': offer['node'], 'instance': offer['instance'], 'assignment': offer['id']}, 503)
                for index in range(1, roster_count):
                    expected = 'joining' if index == roster_count - 1 else 'offer'
                    acceptance = queue(index, 'accept', assignment=offer['id'])
                    assert acceptance['state'] == expected
                release_peer(peers[1])
                peers[1] = waiting_peer(1, offer['node'], 'destination', offer, infection=infection)
                wait_ready(master, lambda: queue(0, 'status')['state'] == 'started')
                for process, _, loaded in peers.values():
                    wait_ready(process, loaded.is_file)
                assert len({loaded.read_text() for _, _, loaded in peers.values()} - {''}) == 1
                assert all(loaded.read_text() for _, _, loaded in peers.values())
                print(f'PASS: {mode} timing roster={roster_count} first_viable={first_viable} '
                      f'reserved={reserved_at} offer={visible["server_now"]} '
                      f'accepted={acceptance["server_now"]} level_entry_observed={int(time.time())}', flush=True)
                for peer in peers.values():
                    release_peer(peer)
                release_peer(idle)
            wait_ready(master, both_nodes_accepting_empty)

        print('PASS: two-node queue holds a real seat and loads the fully accepted roster on its chosen node', flush=True)
        write_json(restrictions, {})
        wait_ready(master, lambda: queue(2, 'status')['error'] is None)
        verify_queue('infection', 4)
        verify_queue('versus', 2)
        verify_queue('one_life', 4)
        write_json(restrictions, {'test-2': None})
        print('PASS: Infection, Versus and four Survival players start across nodes', flush=True)
        with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
            def public_request(_):
                try:
                    with urllib.request.urlopen(origin + '/healthz', context=context, timeout=4) as response:
                        return response.status
                except urllib.error.HTTPError as error:
                    return error.code
            saturated = list(pool.map(public_request, range(100)))
            assert 429 in saturated
            for i, (_, _, status_file) in enumerate(configs):
                report = json.loads(status_file.read_text())
                report['time'] = int(time.time()) + 1
                heartbeat(report, nodes[i])
        time.sleep(3)
        assert len(post('/v3/directory', body)['nodes']) == 2
        for i, (_, admin, _) in enumerate(configs):
            for version in range(10):
                write_json(admin, {'accepting': True, 'ban': ['local-only'], 'kick': [], 'operator_revision': version})
                write_json(policy, {'ban': ['central-only'] if version % 2 else []})
                time.sleep(.25)
            assert json.loads(admin.read_text())['operator_revision'] == 9
            assert json.loads(admin.read_text())['ban'] == ['local-only']
            assert pathlib.Path(str(admin) + '.master').exists()
        write_json(policy, {'ban': []})
        time.sleep(2.1)
        print('PASS: public saturation preserves signed heartbeats; central policy preserves local moderation', flush=True)
        assert post('/v3/join', body | {'node': 'unapproved'}, 404)['code'] == 'node_not_found'
        grants = []
        for i in [0, 1]:
            grant = post('/v3/join', body | {'node': f'local-{i}'})
            assert grant['endpoint'] == nodes[i]['endpoint']
            grant_file = folder / 'probe.txt'
            grant_file.write_text(grant['endpoint'] + '\n' + grant['ticket'] + '\n', encoding='ascii')
            subprocess.run([options.clients, '--probe', str(cert), str(grant_file)], check=True)
            reused = subprocess.run([options.clients, '--probe', str(cert), str(grant_file)], capture_output=True)
            assert reused.returncode != 0
            grants.append(grant)
        print('PASS: HTTPS compatibility, invitation, signed heartbeat/replay, capacity and selected-node admission', flush=True)
        wait_ready(games[0], lambda: json.loads(configs[0][2].read_text())['players'] == 0)
        automatic_order = candidates()
        assert automatic_order == ['local-0', 'local-1']
        assert candidates('local-1') == ['local-1', 'local-0']
        load_grants = [post('/v3/join', compatibility | {'invite': code, 'node': 'local-0'}) for code in invitations]
        load_file = folder / 'load.txt'
        load_file.write_text(nodes[0]['endpoint'] + '\n' + '\n'.join(g['ticket'] for g in load_grants) + '\n', encoding='ascii')
        with run_service([options.clients, '--load', str(cert), str(load_file)], folder / 'load.log') as load:
            wait_ready(games[0], lambda: json.loads(configs[0][2].read_text())['players'] == 8)
            wait_ready(master, lambda: any(node['id'] == 'local-0' and node['players'] == 8
                                           for node in post('/v3/directory', body)['nodes']))
            assert post('/v3/join', body | {'node': automatic_order[0]}, 503)['code'] == 'room_full'
            assert candidates() == ['local-1']
            probe(post('/v3/join', body | {'node': automatic_order[1]}), 'full-node-alternative.txt')
            print('PASS: two-node selection uses the remaining node after an admission-time capacity change', flush=True)
            master.terminate()
            master.wait(timeout=4)
            load.wait(timeout=15)
            assert load.returncode == 0, 'Existing QUIC game failed after master stopped'
        print('PASS: eight peers relay poses at 30 Hz while master is unavailable', flush=True)
        master = stack.enter_context(run_service([options.dotnet, options.master, str(master_config)],
                                                 folder / 'master-restart.log', environment))
        wait_ready(master, healthy)
        wait_ready(master, lambda: len(post('/v3/directory', body)['nodes']) == 2)
        assert queue(2, 'enqueue', mode='versus')['error'] == 'matchmaking_restricted'
        assert json.loads(penalties_file.read_text())['players'][f'test-{moving_index}']['stage'] == 1
        wait_ready(games[0], lambda: json.loads(configs[0][2].read_text())['players'] == 0)
        wait_ready(master, both_nodes_accepting_empty)
        grant = post('/v3/join', join)
        hold_file = folder / 'hold.txt'
        hold_file.write_text(grant['endpoint'] + '\n' + grant['ticket'] + '\n', encoding='ascii')
        with run_service([options.clients, '--hold', str(cert), str(hold_file)], folder / 'hold.log') as hold:
            wait_ready(games[0], lambda: json.loads(configs[0][2].read_text())['players'] == 1)
            write_json(policy, {'ban': ['test-0']})
            assert wait_for_policy(lambda: response_for('/v3/join', join), 403, 200) == {'code': 'online_banned'}
            assert post('/v3/directory', body, 403) == {'code': 'online_banned'}
            assert post('/v3/directory', body | {'invite': secrets.token_hex(32)}, 403) is None
            hold.wait(timeout=10)
            assert hold.returncode == 0
            assert 'Removed after admission' in (folder / 'hold.log').read_text()
        write_json(policy, {'ban': []})
        wait_for_policy(lambda: response_for('/v3/join', join), 200, 403)
        preferred_order = candidates('local-1')
        assert preferred_order == ['local-1', 'local-0']
        workers[1].terminate()
        workers[1].wait(timeout=4)
        time.sleep(9)
        assert [node['id'] for node in post('/v3/directory', body)['nodes']] == ['local-0']
        assert post('/v3/join', body | {'node': 'local-1'}, 503)['code'] == 'node_unavailable'
        probe(post('/v3/join', body | {'node': preferred_order[1]}), 'stale-node-alternative.txt')
        print('PASS: the remaining node accepts admission after a preferred node becomes unavailable', flush=True)
        old = post('/v3/join', join)
        previous = json.loads(configs[0][2].read_text())['instance']
        games[0].terminate()
        games[0].wait(timeout=4)
        game = stack.enter_context(run_service([options.server, str(configs[0][0])], folder / 'game-restart.log'))
        wait_ready(game, lambda: json.loads(configs[0][2].read_text())['instance'] != previous)
        hold_file.write_text(old['endpoint'] + '\n' + old['ticket'] + '\n', encoding='ascii')
        old_probe = subprocess.run([options.clients, '--probe', str(cert), str(hold_file)], capture_output=True)
        assert old_probe.returncode != 0
        replacement = json.loads(configs[0][2].read_text())['instance']
        recovered = join | {'instance': replacement}
        wait_ready(master, lambda: 'ticket' in post('/v3/join', recovered, (200, 503)))
        probe(post('/v3/join', recovered), 'recovered-after-node-restart.txt')
        print('PASS: the same invite acquires fresh admission to the restarted node', flush=True)
        print('PASS: central ban propagation, stale node removal, server restart invalidation and shutdown', flush=True)

        workers[0].terminate()
        workers[0].wait(timeout=4)
        game.terminate()
        game.wait(timeout=4)
        status_file = configs[0][2]
        previous_status = json.loads(status_file.read_text())
        second_departure = {'id': secrets.token_hex(16), 'player': f'test-{moving_index}', 'occurred_at': int(time.time())}
        write_json(status_file, previous_status | {'departures': [second_departure]})
        restored_game = stack.enter_context(run_service([options.server, str(configs[0][0])], folder / 'restored-node.log'))
        wait_ready(restored_game, lambda: json.loads(status_file.read_text())['instance'] != previous_status['instance'])
        assert json.loads(status_file.read_text())['departures'] == [second_departure]
        stack.enter_context(run_service([options.dotnet, options.master, 'heartbeat', str(heartbeats[0])],
                                        folder / 'restored-heartbeat.log', environment))

        def second_departure_recorded():
            return second_departure['id'] in json.loads(penalties_file.read_text())['receipts']

        wait_ready(master, second_departure_recorded)
        lock = queue(moving_index, 'enqueue', mode='hunter')
        assert lock['error'] == 'matchmaking_restricted' and 290 <= lock['restricted_until'] - lock['server_now'] <= 300
        wait_ready(restored_game, lambda: not json.loads(status_file.read_text()).get('departures'))
        master.terminate()
        master.wait(timeout=4)
        master = stack.enter_context(run_service([options.dotnet, options.master, str(master_config)],
                                                 folder / 'penalty-master-restart.log', environment))
        wait_ready(master, healthy)
        wait_ready(master, lambda: len(post('/v3/directory', body)['nodes']) == 1)
        denied = queue(moving_index, 'enqueue', mode='one_life')
        assert denied['error'] == 'matchmaking_restricted' and denied['restricted_until'] == lock['restricted_until']
        assert 'ticket' in post('/v3/join', compatibility | {'invite': invitations[moving_index], 'node': 'local-0'})
        print('PASS: node restart recovers its outbox and master restart preserves the same five-minute cross-mode restriction',
              flush=True)


def main():
    parser = argparse.ArgumentParser(description='Verify disposable HTTPS master and two QUIC nodes.')
    for name in ['openssl', 'server', 'clients', 'master', 'contract']:
        parser.add_argument('--' + name, required=True)
    parser.add_argument('--dotnet', default='dotnet')
    parser.add_argument('--port-base', type=int, default=27977)
    options = parser.parse_args()
    if not 1024 <= options.port_base <= 65533:
        parser.error('port-base must leave room for three consecutive ports')
    with tempfile.TemporaryDirectory(prefix='vector-online-test-') as temporary:
        folder = pathlib.Path(temporary).resolve()
        try:
            run(options, folder)
        except Exception:
            for file in sorted(folder.glob('*.log')):
                print(file.name, file.read_text(errors='replace')[-5000:])
            raise


if __name__ == '__main__':
    main()