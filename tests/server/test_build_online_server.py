import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest


path = Path(__file__).resolve().parents[2] / 'tools/Build-OnlineServer.py'
specification = importlib.util.spec_from_file_location('build_online_server', path)
builder = importlib.util.module_from_spec(specification)
specification.loader.exec_module(builder)


class SimulationPackageTests(unittest.TestCase):
    def test_release_is_published_only_after_success_and_can_be_retried(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / 'build' / 'release'
            with self.assertRaisesRegex(RuntimeError, 'publish failed'):
                with builder.release_directory(output) as stage:
                    (stage / 'partial').write_bytes(b'incomplete')
                    self.assertFalse(output.exists())
                    raise RuntimeError('publish failed')
            self.assertEqual(list(output.parent.iterdir()), [])
            with builder.release_directory(output) as stage:
                (stage / 'release.json').write_bytes(b'{}')
            with self.assertRaises(FileExistsError):
                with builder.release_directory(output) as stage:
                    (stage / 'release.json').write_bytes(b'changed')
            self.assertEqual((output / 'release.json').read_bytes(), b'{}')

    def test_prepared_content_is_verified_before_packaging(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            catalog = directory / 'catalog.json'
            catalog.write_bytes(b'{}')
            manifest = {'schema': 1, 'levels': ['DOWNTOWN_STORY_02'],
                        'files': {'catalog.json': hashlib.sha256(catalog.read_bytes()).hexdigest()}}
            (directory / 'manifest.json').write_text(json.dumps(manifest))
            self.assertEqual(builder.simulation_files(directory), [Path('manifest.json'), Path('catalog.json')])
            catalog.write_bytes(b'changed')
            with self.assertRaisesRegex(ValueError, 'resource mismatch'):
                builder.simulation_files(directory)

    def test_manifest_cannot_package_a_file_outside_the_content_directory(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            manifest = {'schema': 1, 'levels': ['DOWNTOWN_STORY_02'], 'files': {'../outside': '0' * 64}}
            (directory / 'manifest.json').write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, 'simulation path'):
                builder.simulation_files(directory)


if __name__ == '__main__':
    unittest.main()