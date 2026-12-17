import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from prepare_hunter_geometry import bake


class HunterGeometryTests(unittest.TestCase):
    def test_nested_ramps_expand_references_and_translations(self):
        fixtures = Path(__file__).resolve().parents[1] / 'fixtures'
        geometry, sources = bake(fixtures / 'hunter-level-xml')
        self.assertEqual(geometry, json.loads((fixtures / 'test-ramps.json').read_bytes()))
        self.assertEqual(len(sources), 3)
        self.assertEqual(geometry['downtown_story_02.xml|player'][1]['vertices'],
                         [[380., -35.], [1280., -485.], [1280., 38.], [380., 38.]])

    def test_parallax_is_excluded_and_inline_content_is_translated_once(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary)
            (path / 'DOWNTOWN_STORY_01.xml').write_text('''<Root><Track>
              <Object Factor="0.5"><Content><Trapezoid Width="5" Height="1" Height1="3"/></Content></Object>
              <Object X="10" Y="20"><Content><Object X="30" Y="40"><Content>
                <Trapezoid X="2" Y="3" Width="100" Height="10" Height1="60" Type="1"/>
              </Content></Object></Content></Object>
            </Track></Root>''')
            geometry, _ = bake(path)
            self.assertEqual(geometry['downtown_story_01.xml|player'],
                             [{'vertices': [[42., 63.], [142., 13.], [142., 73.], [42., 73.]]}])

    def test_invalid_collision_and_recursive_references_fail(self):
        for content in ('<Trapezoid Width="10" Height="1" Height1="0"/>',
                        '<Trapezoid Width="10" Height="1" Height1="5" Type="9"/>',
                        '<Platform Width="nan" Height="10"/>',
                        '<Object Name="Recursive"/>'):
            with self.subTest(content=content), tempfile.TemporaryDirectory() as temporary:
                path = Path(temporary)
                (path / 'DOWNTOWN_STORY_01.xml').write_text('''<Root><Objects>
                  <Object Name="Recursive"><Content><Object Name="Recursive"/></Content></Object>
                </Objects><Track>''' + content + '</Track></Root>')
                with self.assertRaises(ValueError):
                    bake(path)


if __name__ == '__main__':
    unittest.main()