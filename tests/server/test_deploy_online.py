import argparse
import copy
import importlib.util
import io
import json
import tempfile
import pathlib
import sys
import types
import unittest
from unittest.mock import patch, MagicMock


def load_deployment_tool():
    path = pathlib.Path(__file__).resolve().parents[2] / 'tools/Deploy-Online.py'
    specification = importlib.util.spec_from_file_location('deploy_online', path)
    module = importlib.util.module_from_spec(specification)
    unavailable = {name: types.ModuleType(name) for name in ('pwd', 'grp')
                   if importlib.util.find_spec(name) is None}
    with patch.dict(sys.modules, unavailable):
        specification.loader.exec_module(module)
    return module


deployment = load_deployment_tool()


class DeploymentConfigurationTests(unittest.TestCase):
    def test_https_origins_keep_custom_ports_and_ipv6(self):
        for value in ('https://master.example.test', 'https://localhost:7443', 'https://[::1]:7443'):
            self.assertEqual(value, deployment.master_origin(value + '/'))

    def test_invalid_origins_are_rejected(self):
        for value in ('', 'http://localhost', 'https:///missing', 'https://user:password@localhost',
                      'https://localhost/path', 'https://localhost?x=1', 'https://localhost#fragment',
                      'https://localhost:0', 'https://localhost:65536', 'https://localhost:abc',
                      'https://local host', 'https://localhost\\path', '\nhttps://localhost'):
            with self.subTest(value=value), self.assertRaises(argparse.ArgumentTypeError):
                deployment.master_origin(value)

    def test_release_updates_preserve_operator_identity_and_use_contract_capacity(self):
        master = {'nodes': [{'id': 'local', 'name': 'Community Room', 'key': 'ticket', 'status_file': 'old'},
                            {'id': 'remote', 'name': 'Remote Room', 'key': 'other'}]}
        game = {'node': 'local', 'node_key': 'ticket', 'capacity': 8, 'region': 'custom-region'}
        target = pathlib.Path('/releases/example')
        selected = deployment.update_release_configuration(master, game, {'capacity': 6}, target)
        self.assertIs(selected, master['nodes'][0])
        self.assertEqual(['Community Room', 'Remote Room'], [node['name'] for node in master['nodes']])
        self.assertEqual(6, game['capacity'])
        self.assertEqual('custom-region', game['region'])
        self.assertEqual('mixed', game['mode'])
        self.assertTrue(game['require_fresh_central_policy'])
        self.assertEqual(str(target / 'hunter_geometry.json'), game['hunter_geometry'])
        self.assertEqual(str(target / 'hunter_immunity.json'), game['hunter_immunity'])
        self.assertEqual(str(target / 'series_sites.json'), game['series_sites'])
        self.assertNotIn('simulation_directory', game)
        deployment.update_release_configuration(master, game, {'capacity': 6}, target, True)
        self.assertEqual(str(target / 'simulation'), game['simulation_directory'])
        self.assertEqual('policy.json', master['policy_file'])
        for node in master['nodes']:
            self.assertEqual(64, len(node['heartbeat_key']))
            self.assertNotIn('status_file', node)

    def test_updating_one_node_preserves_another_nodes_heartbeat_key(self):
        remote = {'id': 'remote', 'heartbeat_key': 'a' * 64}
        master = {'nodes': [{'id': 'local', 'key': 'ticket'}, remote]}
        game = {'node': 'local', 'node_key': 'ticket'}
        deployment.update_release_configuration(master, game, {'capacity': 8}, pathlib.Path('/data'))
        self.assertEqual(remote['heartbeat_key'], 'a' * 64)

    def test_incomplete_private_write_releases_its_pending_file(self):
        with tempfile.TemporaryDirectory() as folder:
            target = pathlib.Path(folder) / 'settings.json'
            target.write_bytes(b'original')
            with patch.object(deployment.os, 'fchown', create=True, side_effect=OSError('ownership')), \
                    patch.object(deployment.grp, 'getgrnam', create=True), self.assertRaises(OSError):
                deployment.write_private(target, {}, 'game')
            self.assertEqual(list(target.parent.iterdir()), [target])
            self.assertEqual(target.read_bytes(), b'original')

    def test_archive_failure_restarts_services_and_preserves_service_drop_ins(self):
        with tempfile.TemporaryDirectory() as folder:
            units = pathlib.Path(folder)
            overrides = units / 'vector-alpha-game.service.d'
            overrides.mkdir()
            with patch.object(deployment, 'UNITS', units), patch.object(deployment, 'command') as command, \
                    patch.object(deployment, 'archive_installation', side_effect=OSError('archive')) as archive, \
                    self.assertRaises(OSError):
                deployment.backup(units / 'backup')
            self.assertIn(str(overrides.relative_to(overrides.anchor)), archive.call_args.args[1])
            self.assertEqual([call.args for call in command.call_args_list],
                             [('systemctl', 'stop', *deployment.SERVICES), ('systemctl', 'start', *deployment.SERVICES)])

    def test_backup_integrity_is_checked_before_stopping_any_service(self):
        with tempfile.TemporaryDirectory() as folder:
            backup = pathlib.Path(folder)
            archive = backup / 'previous.tar'
            archive.write_bytes(b'previous')
            metadata = {'archive_sha256': deployment.archive_digest(archive)}
            (backup / 'verification.json').write_text(json.dumps(metadata))
            with patch.object(deployment, 'stop_services') as stop, self.assertRaisesRegex(RuntimeError, 'metadata'):
                deployment.rollback(backup, 'https://localhost')
            stop.assert_not_called()
            metadata.update(previous_game_sha256='a' * 64, previous_master_sha256='b' * 64)
            (backup / 'verification.json').write_text(json.dumps(metadata))
            self.assertEqual(deployment.verify_backup(backup), metadata)
            archive.write_bytes(b'changed')
            with patch.object(deployment, 'stop_services') as stop, self.assertRaisesRegex(RuntimeError, 'archive'):
                deployment.rollback(backup, 'https://localhost')
            stop.assert_not_called()

    def test_backup_name_collision_never_restores_a_previous_installation(self):
        with tempfile.TemporaryDirectory() as folder:
            backup = pathlib.Path(folder)
            (backup / 'verification.json').write_text('{}')
            arguments = ['Deploy-Online.py', 'replace', '--backup', folder, '--master-url', 'https://localhost',
                         '--release', folder, '--id', 'test', '--data', folder]
            with patch.object(sys, 'argv', arguments), patch.object(deployment.os, 'geteuid', create=True, return_value=0), \
                    patch.object(pathlib.Path, 'is_relative_to', return_value=True), \
                    patch.object(deployment, 'verify_release'), patch.object(deployment, 'command') as command, \
                    patch.object(deployment, 'rollback') as rollback, self.assertRaisesRegex(RuntimeError, 'new backup'):
                deployment.main()
            rollback.assert_not_called()
            self.assertEqual(command.call_count, 1)
            self.assertEqual(command.call_args.args[0], 'python3')

    def test_ticket_mismatch_preserves_configuration(self):
        master = {'nodes': [{'id': 'local', 'name': 'Room', 'key': 'ticket'}]}
        game = {'node': 'local', 'node_key': 'different'}
        original = copy.deepcopy((master, game))
        with self.assertRaisesRegex(RuntimeError, 'ticket keys differ'):
            deployment.update_release_configuration(master, game, {'capacity': 8}, pathlib.Path('/release'))
        self.assertEqual(original, (master, game))

    def test_health_check_uses_selected_origin(self):
        response = MagicMock()
        response.__enter__.return_value = response
        response.status = 200
        response.read.return_value = b'{}'
        with patch.object(deployment.urllib.request, 'urlopen', return_value=response) as request:
            deployment.wait_healthy('https://localhost:7443')
        request.assert_called_once_with('https://localhost:7443/healthz', timeout=3)

    def test_incomplete_release_arguments_fail_before_service_actions(self):
        for action in ('replace', 'reapply'):
            arguments = ['Deploy-Online.py', action, '--backup', '/var/backups/vector-alpha/test',
                         '--master-url', 'https://localhost']
            with self.subTest(action=action), patch.object(sys, 'argv', arguments), \
                    patch('sys.stderr', new_callable=io.StringIO), \
                    patch.object(deployment, 'command') as command, self.assertRaises(SystemExit) as result:
                deployment.main()
            self.assertEqual(2, result.exception.code)
            command.assert_not_called()


if __name__ == '__main__':
    unittest.main()