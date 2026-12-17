import argparse
import copy
import hashlib
import http.cookiejar
import importlib.util
import json
import os
import pathlib
import re
import secrets
import shutil
import socket
import subprocess
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import webbrowser
from contextlib import ExitStack
from datetime import datetime, timezone
from html.parser import HTMLParser


online_spec = importlib.util.spec_from_file_location('test_online', pathlib.Path(__file__).resolve().parents[1] / 'Test-Online.py')
online = importlib.util.module_from_spec(online_spec)
online_spec.loader.exec_module(online)


def read_json(path):
    with path.open(encoding='utf-8') as stream:
        return json.load(stream)


def digest(secret):
    return hashlib.sha256(secret.encode('ascii')).hexdigest()


class Inputs(HTMLParser):
    def __init__(self, page):
        super().__init__()
        self.fields = []
        self.feed(page)

    def handle_starttag(self, tag, attrs):
        if tag == 'input':
            self.fields.append(dict(attrs))

    def value(self, attribute, key):
        return next(field['value'] for field in self.fields if field.get(attribute) == key)


class LiveSections(HTMLParser):
    def __init__(self, page):
        super().__init__()
        self.revisions = {}
        self.feed(page)

    def handle_starttag(self, tag, attrs):
        attributes = dict(attrs)
        if 'data-live' in attributes:
            self.revisions[attributes['id']] = attributes['data-live']

    def url(self, node):
        return '/?' + urllib.parse.urlencode({'node': node, 'handler': 'Live'} | self.revisions)


class Browser:
    def __init__(self, origin):
        self.origin = origin
        self.cookies = http.cookiejar.CookieJar()
        self.client = urllib.request.build_opener(urllib.request.ProxyHandler({}),
                                                  urllib.request.HTTPCookieProcessor(self.cookies))

    def request(self, path='/', fields=None, expected=200, headers=None):
        payload = None if fields is None else urllib.parse.urlencode(fields).encode('ascii')
        request = urllib.request.Request(self.origin + path, data=payload, headers=headers or {})
        try:
            with self.client.open(request, timeout=5) as reply:
                assert reply.status == expected, (path, reply.status, expected)
                return reply.read().decode()
        except urllib.error.HTTPError as error:
            assert error.code == expected, (path, error.code, expected, error.read().decode()[:500])
            return error.read().decode()

    def form(self, path, **fields):
        token = Inputs(self.request(path)).value('name', '__RequestVerificationToken')
        return fields | {'__RequestVerificationToken': token}

    def invitation_revision(self, player):
        page = self.request()
        row = page.index(f'<summary><code>{player}</code>')
        return Inputs(page[row:]).value('name', 'revision')

    def action(self, operation, expected=200, **fields):
        return self.request('/?handler=Action',
                            self.form('/', operation=operation, reason='Isolated integration check', **fields),
                            expected=expected)


def unlock(browser, password):
    return browser.request('/access', browser.form('/access', password=password))


class Fixture:
    def __init__(self, options, folder, stack):
        self.options, self.folder, self.stack = options, folder, stack
        self.password = secrets.token_urlsafe(32)
        self.original_invite = secrets.token_hex(32)
        self.invites = folder / 'invites.json'
        self.policy = folder / 'policy.json'
        self.audit = folder / 'history.jsonl'
        self.cert = folder / 'cert.pem'
        key = folder / 'key.pem'
        subprocess.run([options.openssl, 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', str(key),
                        '-out', str(self.cert), '-days', '1', '-subj', '/CN=localhost',
                        '-addext', 'subjectAltName=DNS:localhost,IP:127.0.0.1'], check=True, capture_output=True)
        contract = read_json(pathlib.Path(options.contract))
        self.compatibility = {field: contract[field] for field in ('api', 'protocol', 'build', 'resources')}
        online.write_json(self.invites, {digest(self.original_invite): 'original-player'})
        online.write_json(self.policy, {'ban': [], 'keep': 'central'})
        self.nodes = []
        with ExitStack() as ports:
            for index in range(2):
                reserved = ports.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
                reserved.bind(('127.0.0.1', 0))
                port = reserved.getsockname()[1]
                name = f'local-{index}'
                node = {'id': name, 'name': name, 'room': 'alpha', 'region': 'test',
                        'endpoint': f'127.0.0.1:{port}', 'key': secrets.token_hex(32),
                        'heartbeat_key': secrets.token_hex(32)}
                admin = folder / f'{name}-policy.json'
                status = folder / f'{name}-status.json'
                detail = folder / f'{name}-detail.json'
                config = folder / f'{name}-game.json'
                online.write_json(admin, {'accepting': True, 'ban': [], 'kick': ['old-kick'], 'keep': 'local'})
                settings = {'listen': node['endpoint'], 'node': name, 'room': 'alpha', 'region': 'test', 'capacity': 8,
                            'node_key': node['key'], 'certificate': str(self.cert), 'private_key': str(key),
                            'admin': str(admin), 'status': str(status), 'admin_status': str(detail),
                            'require_fresh_central_policy': options.verify_central_policy}
                settings['mode'] = 'mixed'
                online.write_json(config, settings)
                self.nodes.append((node, config, admin, status, detail))
        self.games = [self.service([options.server, str(config)], f'{node["id"]}.log')
                      for node, config, _, _, _ in self.nodes]
        for index, game in enumerate(self.games):
            online.wait_ready(game, self.nodes[index][4].is_file)
            if options.verify_central_policy:
                assert not self.report(index)['accepting'] and not self.report(index)['policy_ok']

        master_config = folder / 'master.json'
        online.write_json(master_config, {'invite_file': str(self.invites), 'policy_file': str(self.policy),
                                          'nodes': [entry[0] for entry in self.nodes]})
        self.master = self.service([options.dotnet, options.master, str(master_config)], 'master.log',
                                   os.environ | {'ASPNETCORE_URLS': 'http://127.0.0.1:0', 'DISCORD_ENABLED': 'false'})
        self.master_url = self.service_url(self.master, 'master.log')
        password_file = folder / 'password.txt'
        password_file.write_text(self.password, encoding='utf-8')
        self.config = folder / 'admin.json'
        online.write_json(self.config, {'port': 0, 'password_file': str(password_file), 'invite_file': str(self.invites),
                         'policy_file': str(self.policy), 'audit_file': str(self.audit),
                         'master_health': self.master_url + '/healthz',
                         'nodes': [{'id': n['id'], 'admin_file': str(admin), 'status_file': str(status),
                                    'detail_file': str(detail)} for n, _, admin, status, detail in self.nodes]})
        self.start_admin('admin.log')
        self.heartbeat_times = {}
        for index, (node, *_) in enumerate(self.nodes):
            self.wait_report(lambda report: report['accepting'], index=index)
            online.wait_ready(self.master, lambda: self.heartbeat() or node['id'] in self.directory_nodes())

    def service(self, command, log_name, env=None):
        return self.stack.enter_context(online.run_service(command, self.folder / log_name, env))

    def start_admin(self, log_name, binary=None):
        self.admin = self.service([self.options.dotnet, binary or self.options.admin, str(self.config)], log_name)
        self.admin_url = self.service_url(self.admin, log_name)

    def service_url(self, process, log_name):
        log = self.folder / log_name
        match = None

        def ready():
            nonlocal match
            match = re.search(r'Now listening on: (http://127\.0\.0\.1:\d+)', log.read_text(errors='replace'))
            return match is not None

        online.wait_ready(process, ready)
        return match[1]

    def master_response(self, path, body, signature=None):
        headers = {'Content-Type': 'application/json'}
        if signature:
            headers['X-Vector-Heartbeat'] = signature
        request = urllib.request.Request(self.master_url + path, json.dumps(body).encode(), headers)
        try:
            with urllib.request.urlopen(request, timeout=4) as reply:
                return reply.status, json.load(reply)
        except urllib.error.HTTPError as error:
            payload = error.read()
            return error.code, json.loads(payload) if payload else None

    def master_request(self, path, body, expected=200, signature=None):
        status, payload = self.master_response(path, body, signature)
        assert status == expected, (path, status, expected)
        return payload

    def heartbeat(self):
        for node, _, admin, status, _ in self.nodes:
            report = read_json(status)
            if self.heartbeat_times.get(node['id'], 0) >= report['time']:
                continue
            signature = online.heartbeat_signature(report, node['heartbeat_key'])
            policy = self.master_request('/v3/node/heartbeat', report, signature=signature)
            assert policy['instance'] == report['instance'] and policy['time'] == report['time']
            online.write_json(admin.with_name(admin.name + '.master'),
                              {'master_ban': policy['ban'], 'instance': policy['instance'], 'time': policy['time'],
                               'reservation': policy.get('reservation')})
            self.heartbeat_times[node['id']] = report['time']

    def report(self, index=0):
        return read_json(self.nodes[index][4])

    def directory_nodes(self):
        directory = self.master_request('/v3/directory', self.compatibility | {'invite': self.original_invite})
        return {node['id'] for node in directory['nodes']}

    def join(self, invite, node='local-0', expected=200):
        return self.master_request('/v3/join', self.compatibility | {'invite': invite, 'node': node}, expected)

    def wait_join_policy(self, invite, expected, previous, node='local-0'):
        body = self.compatibility | {'invite': invite, 'node': node}
        return online.wait_for_policy(lambda: self.master_response('/v3/join', body), expected, previous)

    def hold(self, invite, name, node='local-0'):
        grant = self.join(invite, node)
        path = self.folder / f'{name}.txt'
        path.write_text(grant['endpoint'] + '\n' + grant['ticket'] + '\n', encoding='ascii')
        return self.service([self.options.clients, '--hold-with-state', str(self.cert), str(path)], name + '.log')

    def wait_report(self, ready, index=0, sync=True):
        def refreshed():
            if sync:
                self.heartbeat()
            return ready(self.report(index))

        online.wait_ready(self.games[index], refreshed)


def verify_central_policy(fixture):
    status_path = fixture.nodes[1][3]
    fixture.master_request('/v3/node/heartbeat', read_json(status_path), expected=403)
    peer = fixture.hold(fixture.original_invite, 'policy-peer', node='local-1')
    fixture.wait_report(lambda report: any(player['level'] for player in report['roster']), index=1)
    active = fixture.report(1)['roster'][0]['session']
    config = fixture.nodes[1][2]
    policy_cache = config.with_name(config.name + '.master')
    original = read_json(fixture.policy)
    online.write_json(fixture.policy, original | {'ban': ['previously-banned']})
    fixture.wait_report(lambda report: report['central_bans'] == ['previously-banned'], index=1)

    online.write_json(fixture.policy, original | {'ban': None})
    assert fixture.wait_join_policy(fixture.original_invite, 503, 200, node='local-1') is None
    assert fixture.master_request('/v3/directory', fixture.compatibility | {'invite': fixture.original_invite}, 503) is None
    online.write_json(fixture.policy, original | {'ban': ['previously-banned']})

    def closed_preserving_session(report):
        return (not report['accepting'] and not report['policy_ok'] and report['central_bans'] == ['previously-banned']
                and any(player['session'] == active for player in report['roster']))

    fixture.wait_report(closed_preserving_session, index=1, sync=False)
    assert peer.poll() is None
    fixture.wait_report(lambda report: report['accepting'] and report['policy_ok'], index=1)
    online.write_json(policy_cache, read_json(policy_cache) | {'instance': secrets.token_hex(16)})
    fixture.wait_report(closed_preserving_session, index=1, sync=False)
    fixture.wait_report(lambda report: report['accepting'] and report['policy_ok'], index=1)
    policy_cache.unlink()
    fixture.wait_report(closed_preserving_session, index=1, sync=False)
    assert peer.poll() is None

    online.write_json(fixture.policy, original)
    fixture.wait_report(lambda report: report['accepting'] and report['policy_ok'] and not report['central_bans'], index=1)
    local_policy = read_json(config)
    online.write_json(config, local_policy | {'kick': ['original-player']})
    assert peer.wait(timeout=5) == 0
    fixture.wait_report(lambda report: report['players'] == 0, index=1)
    online.write_json(config, local_policy)
    print('PASS: authenticated reports, strict startup, retained bans and sessions, automatic policy recovery', flush=True)


def verify(fixture):
    if fixture.options.verify_central_policy:
        verify_central_policy(fixture)
    browser = Browser(fixture.admin_url)
    assert 'Unlock panel' in browser.request()
    assert 'Player invitations' not in browser.request()
    assert 'color-scheme' in browser.request('/admin.css')
    assert browser.request('/', headers={'Host': 'unrelated.example'}, expected=400) == ''
    browser.request('/access', {'password': fixture.password}, expected=400)
    assert 'password was not accepted' in browser.request('/access', browser.form('/access', password='wrong'), expected=401)
    home = unlock(browser, fixture.password)
    contract = fixture.compatibility
    assert f'API {contract["api"]} / protocol {contract["protocol"]}' in home and 'original-player' in home
    assert fixture.password not in home and fixture.original_invite not in home
    assert 'Current matches' in browser.request('/?node=local-1')
    anonymous = Browser(fixture.admin_url)
    assert 'Unlock panel' in anonymous.request('/?node=local-1&handler=Live')
    browser.request('/?handler=Action', {'operation': 'global-ban', 'player': 'forbidden'}, expected=400)
    assert read_json(fixture.policy)['ban'] == []
    print('PASS: password gate, host check, antiforgery, CSS and both node views', flush=True)

    page = browser.action('issue-invite', player='panel-player')
    invitation = Inputs(page).value('aria-label', 'New player invitation')
    assert digest(invitation) in read_json(fixture.invites) and fixture.original_invite not in page
    fixture.wait_join_policy(invitation, 200, 403)
    page = browser.request()
    assert invitation not in page
    revision = browser.invitation_revision('panel-player')
    page = browser.action('rotate-invite', player='panel-player', revision=revision)
    current = Inputs(page).value('aria-label', 'New player invitation')
    assert current != invitation
    fixture.wait_join_policy(invitation, 403, 200)
    fixture.wait_join_policy(current, 200, 403)
    browser.action('revoke-invite', expected=409, player='panel-player', revision=revision)
    print('PASS: compatible invitation creation, single disclosure, rotation and stale form rejection', flush=True)

    first = fixture.hold(current, 'first-peer')
    fixture.wait_report(lambda report: len(report['roster']) == 1)
    shadow = fixture.hold(current, 'other-node-peer', node='local-1')
    fixture.wait_report(lambda report: report['players'] == 1, index=1)
    assert 'panel-player' in browser.request('/?node=local-1')
    reported = fixture.report()
    session = reported['roster'][0]['session']
    target = dict(node='local-0', player='panel-player', instance=reported['instance'], session=session)
    browser.action('close', node='local-0')
    fixture.wait_report(lambda report: not report['accepting'] and report['players'] == 1)
    fixture.heartbeat()
    fixture.join(fixture.original_invite, expected=503)
    assert first.poll() is None and shadow.poll() is None
    browser.action('open', node='local-0')
    fixture.wait_report(lambda report: report['accepting'])
    fixture.heartbeat()
    browser.action('disconnect', **target)
    first.wait(timeout=8)
    assert first.returncode == 0 and shadow.poll() is None
    fixture.wait_report(lambda report: report['disconnect_result'] == 'disconnected')
    assert '· disconnected' in browser.request()
    operation = read_json(fixture.nodes[0][2])['disconnect']['id']
    row = re.search(rf'<tr data-operation="{operation}">.*?</tr>', browser.request(), re.S)
    assert row and '<td>disconnected</td>' in row[0]
    assert browser.request().count(f'data-operation="{operation}"') == 1
    fixture.heartbeat()
    rejoined = fixture.hold(current, 'rejoined-peer')
    fixture.wait_report(lambda report: len(report['roster']) == 1 and report['roster'][0]['session'] != session)
    browser.action('disconnect', expected=409, **target)
    response = browser.action('disconnect', expected=409, **target, revision=operation)
    assert 'That session is no longer current' in response
    assert rejoined.poll() is None
    print('PASS: live roster, admission toggle, one-shot disconnect and rejoin', flush=True)

    browser.action('unknown-mutation', expected=409, node='local-0')
    browser.action('local-ban', player='panel-player', node='local-0')
    rejoined.wait(timeout=8)
    assert rejoined.returncode == 0 and shadow.poll() is None
    fixture.wait_report(lambda report: report['local_bans'] == ['panel-player'])
    browser.action('global-ban', player='panel-player')
    fixture.wait_join_policy(current, 403, 200)
    fixture.wait_report(lambda report: report['central_bans'] == ['panel-player'])
    fixture.wait_report(lambda report: report['central_bans'] == ['panel-player'], index=1)
    shadow.wait(timeout=8)
    assert shadow.returncode == 0
    assert '2 / 2 nodes confirmed' in browser.request()
    browser.action('local-unban', player='panel-player', node='local-0')
    fixture.join(current, expected=403)
    browser.action('global-unban', player='panel-player')
    fixture.wait_join_policy(current, 200, 403)
    browser.action('clear-kick', player='old-kick', node='local-0')
    revision = browser.invitation_revision('panel-player')
    browser.action('revoke-invite', player='panel-player', revision=revision)
    fixture.wait_join_policy(current, 403, 200)
    assert read_json(fixture.invites) == {digest(fixture.original_invite): 'original-player'}
    assert read_json(fixture.policy) == {'ban': [], 'keep': 'central'}
    local = read_json(fixture.nodes[0][2])
    assert local['keep'] == 'local' and local['kick'] == [] and local['ban'] == []
    audit = fixture.audit.read_text()
    assert all(secret not in audit for secret in (fixture.original_invite, invitation, current, fixture.password))
    saved = {entry['action'] for entry in map(json.loads, audit.splitlines()) if entry['state'] == 'saved'}
    assert saved == {'issue-invite', 'rotate-invite', 'revoke-invite', 'close', 'open', 'disconnect',
                     'local-ban', 'local-unban', 'global-ban', 'global-unban', 'clear-kick'}
    fixture.games[1].terminate()
    fixture.games[1].wait(timeout=5)
    online.wait_ready(fixture.admin, lambda: any(text in browser.request('/?node=local-1')
                      for text in ('Status stale', '>Stopped<')), timeout=15)
    assert 'Unknown' in browser.request('/?node=local-1')
    _, _, _, stopped_status, stopped_detail = fixture.nodes[1]
    refreshed = int(time.time())
    last_detail = read_json(stopped_detail)
    online.write_json(stopped_status, read_json(stopped_status) | {'time': refreshed})
    matches = [{'id': mode + '-report', 'mode': mode, 'phase': 'playing', 'level': 'DOWNTOWN_STORY_02',
                'outcome': '', 'error': '', 'players': {}} for mode in ('team', 'one_life')]
    online.write_json(stopped_detail, last_detail | {'time': refreshed, 'running': True, 'matches': matches})
    page = browser.request('/?node=local-1')
    assert 'team-report' in page and 'one_life-report' in page
    versions = LiveSections(page)
    assert all(re.fullmatch('[a-f0-9]{64}', revision) for revision in versions.revisions.values())
    assert browser.request(versions.url('local-1'), expected=204) == ''
    matches[1]['phase'] = 'results'
    online.write_json(stopped_detail, last_detail | {'time': refreshed, 'running': True, 'matches': matches})
    fragment = browser.request(versions.url('local-1'))
    assert set(LiveSections(fragment).revisions) == {'current-match'}
    assert 'Survival · results' in fragment and 'team-report' in fragment
    assert '<html' not in fragment and 'Player invitations' not in fragment
    print('PASS: unchanged dashboard returns no content and a matchmaking change returns only its section', flush=True)
    legacy_detail = last_detail | {'time': refreshed, 'running': True, 'match': matches[0]}
    legacy_detail.pop('matches', None)
    online.write_json(stopped_detail, legacy_detail)
    legacy = browser.request('/?node=local-1')
    assert 'team-report' in legacy and 'one_life-report' not in legacy
    online.write_json(stopped_detail, last_detail | {'time': refreshed, 'running': True,
                                                    'match': {'id': 'malformed', 'phase': 'playing', 'players': {}}})
    assert 'Private status unavailable.' in browser.request('/?node=local-1')
    with fixture.audit.open('ab') as output:
        output.write(b'{"partial":')
    assert 'Some action history records could not be read.' in browser.request()
    page = browser.action('close', node='local-0')
    assert 'Some action history records could not be read.' in page and '<td>close</td>' in page
    print('PASS: single audit row per command, confirmed outcome, corrupt history and malformed node report', flush=True)
    fixture.master.terminate()
    fixture.master.wait(timeout=5)
    assert 'Health check could not confirm' in browser.request('/?probe=true')
    old = Browser(fixture.admin_url)
    for cookie in browser.cookies:
        old.cookies.set_cookie(copy.copy(cookie))
    replacement = Browser(fixture.admin_url)
    replacement.request('/access', replacement.form('/access', password=fixture.password))
    assert 'Unlock panel' in old.request()
    browser = replacement
    for cookie in browser.cookies:
        old.cookies.set_cookie(copy.copy(cookie))
    browser.request('/?handler=Lock', browser.form('/'))
    assert 'Unlock panel' in old.request()
    assert 'Unlock panel' in browser.request()
    fields = browser.form('/access', password='wrong')
    for _ in range(4):
        browser.request('/access', fields, expected=401)
    browser.request('/Access/', fields, expected=429)
    assert 'Unlock panel' in browser.request('/access')
    print('PASS: local and global moderation, per-node acknowledgments, revocation and audit', flush=True)
    print('PASS: stale node, master outage, session replacement, lock revocation and password attempt limit', flush=True)


def verify_audit_recovery(fixture):
    journal = fixture.audit.with_suffix(fixture.audit.suffix + '.pending')
    before = fixture.policy.read_bytes()
    after = json.dumps({'ban': ['interrupted-ban'], 'keep': 'central'}).encode()
    entry = {'time': datetime.now(timezone.utc).isoformat(), 'id': secrets.token_hex(16), 'action': 'global-ban',
             'target': 'interrupted-ban', 'reason': 'Recovery fixture', 'state': 'requested'}

    def stage(state, records=()):
        fixture.policy.write_bytes(state)
        online.write_json(journal, {'event': entry, 'file': str(fixture.policy), 'before': hashlib.sha256(before).hexdigest(),
                                    'after': hashlib.sha256(after).hexdigest()})
        with fixture.audit.open('ab') as output:
            for record in records:
                output.write(json.dumps(record).encode() + b'\n')

    def stop_admin():
        fixture.admin.terminate()
        fixture.admin.wait(timeout=5)

    def outcomes():
        return [json.loads(line)['state'] for line in fixture.audit.read_bytes().splitlines()
                if entry['id'].encode() in line]

    stop_admin()
    stage(after, [entry])
    fixture.start_admin('admin-after-replace.log')
    browser = Browser(fixture.admin_url)
    page = unlock(browser, fixture.password)
    assert fixture.policy.read_bytes() == after and not journal.exists()
    assert outcomes() == ['requested', 'saved']
    assert page.count(f'data-operation="{entry["id"]}"') == 1
    browser.action('global-ban', player='interrupted-ban', expected=409)
    assert outcomes() == ['requested', 'saved']

    stop_admin()
    stage(after)
    fixture.start_admin('admin-after-audit.log')
    assert outcomes() == ['requested', 'saved'] and not journal.exists()

    stop_admin()
    entry['id'] = secrets.token_hex(16)
    stage(before, [entry])
    fixture.start_admin('admin-before-replace.log')
    assert outcomes() == ['requested', 'failed'] and not journal.exists()
    assert fixture.policy.read_bytes() == before

    stop_admin()
    entry['id'] = secrets.token_hex(16)
    changed = b'{"ban":["operator-change"]}'
    stage(changed, [entry])
    fixture.start_admin('admin-ambiguous.log')
    browser = Browser(fixture.admin_url)
    assert 'awaiting audit reconciliation' in unlock(browser, fixture.password)
    browser.action('global-ban', player='unrelated-ban', expected=503)
    assert outcomes() == ['requested'] and journal.exists() and fixture.policy.read_bytes() == changed
    print('PASS: audit recovery before and after replacement, repeated startup, safe retry and intervening edits', flush=True)


def open_demo(fixture):
    fixture.hold(fixture.original_invite, 'demo-peer')
    fixture.wait_report(lambda report: len(report['roster']) == 1)
    print(f'Open {fixture.admin_url} with this temporary password: {fixture.password}', flush=True)
    print('This isolated demo uses two local game nodes. Press Enter to stop.', flush=True)
    webbrowser.open(fixture.admin_url)
    stopping = threading.Event()

    def refresh_policy():
        while not stopping.wait(1):
            fixture.heartbeat()

    sync = threading.Thread(target=refresh_policy, daemon=True)
    sync.start()
    try:
        input()
    finally:
        stopping.set()
        sync.join()


def main():
    parser = argparse.ArgumentParser(description='Run or verify the admin panel against disposable Vector services.')
    for name in ('openssl', 'dotnet', 'server', 'clients', 'master', 'admin', 'contract'):
        parser.add_argument('--' + name, required=True)
    parser.add_argument('--verify-central-policy', action='store_true', help='Require a server with fresh central policy enforcement.')
    parser.add_argument('--open', action='store_true', help='Open an isolated interactive demo in the default browser.')
    options = parser.parse_args()
    for field in ('openssl', 'dotnet', 'server', 'clients', 'master', 'admin', 'contract'):
        value = getattr(options, field)
        setattr(options, field, str(pathlib.Path(shutil.which(value) or value).resolve(strict=True)))
    with tempfile.TemporaryDirectory(prefix='vector-admin-') as directory:
        folder = pathlib.Path(directory)
        try:
            with ExitStack() as stack:
                fixture = Fixture(options, folder, stack)
                if options.open:
                    open_demo(fixture)
                else:
                    verify(fixture)
                    verify_audit_recovery(fixture)
        except Exception:
            for log in sorted(folder.glob('*.log')):
                print(log.name, log.read_text(errors='replace')[-3500:])
            raise


if __name__ == '__main__':
    main()