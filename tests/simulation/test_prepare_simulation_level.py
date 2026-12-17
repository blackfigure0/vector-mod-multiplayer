from pathlib import Path
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/resources"))
from prepare_simulation_level import LevelCompiler


class SimulationLevelPreparationTests(unittest.TestCase):
    def compile(self, track, definition=""):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            (directory / "TriggerTemplates.xml").write_text("<Root/>")
            (directory / "objects.xml").write_text("<Root><Objects>" + definition + "</Objects></Root>")
            (directory / "TEST.xml").write_text(
                '<Root><Sets><Objects FileName="objects.xml"/></Sets><Track>' + track + "</Track></Root>")
            return LevelCompiler(directory, "common").compile("TEST")

    def test_inline_content_keeps_xml_order_and_nested_objects_are_visited_after_own_content(self):
        level = self.compile('''<Object><Content><Image Name="first"/>
            <Object><Content><Image Name="nested"/></Content></Object>
            <Platform Name="last"/></Content></Object>''')
        self.assertEqual([runner["attributes"]["Name"] for runner in level["runners"]], ["first", "last", "nested"])
        self.assertEqual(level["native_order"], [0, 1, 2])
        self.assertTrue(all("native_runners" not in obj for obj in level["objects"]))

    def test_definition_items_precede_inline_content_and_other_kinds_merge_in_native_order(self):
        level = self.compile('''<Object><Content><Object Name="Template"><Content>
            <Image Name="inline_image"/><Item Name="inline_item"/></Content></Object></Content></Object>''',
            '''<Object Name="Template"><Content><Area/><Camera/><Spawn/><Animation/><Particle/>
            <Trigger><Content/></Trigger><Image Name="defined_image"/><Platform/>
            <Item Name="defined_item_1"/><Trapezoid/><Item Name="defined_item_2"/>
            </Content></Object>''')
        self.assertEqual(level["native_order"], [10, 12, 0, 1, 11, 9, 8, 7, 6, 5, 4, 3, 2])
        self.assertEqual([runner["id"] for runner in level["runners"]], list(range(13)))
        self.assertEqual(level["runners"][0]["attributes"]["Name"], "inline_image")

    def test_definition_without_inline_content_still_uses_native_merge_order(self):
        level = self.compile('<Object><Content><Object Name="Template"/></Content></Object>',
            '<Object Name="Template"><Content><Image/><Platform/><Item/></Content></Object>')
        self.assertEqual(level["native_order"], [2, 1, 0])

    def test_windows_animation_factory_excludes_dust_without_excluding_other_classes(self):
        level = self.compile('''<Object><Content><Animation ClassName="p_dust2"/>
            <Animation ClassName="p_paper1"/><Animation ClassName="door"/></Content></Object>''')
        self.assertEqual([runner["attributes"]["ClassName"] for runner in level["runners"]], ["p_paper1", "door"])
        self.assertEqual(level["native_order"], [0, 1])

    def test_model_runner_basis_and_authored_model_offset_are_separate(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            (directory / "TriggerTemplates.xml").write_text("<Root/>")
            compiler = LevelCompiler(directory, "common")
            compiler.compose(ET.fromstring('''<Object X="100" Y="200"><Content>
                <Model X="430" Y="-70" ClassName="truck" Type="1"/></Content></Object>'''))
            compiler.flatten(0)
            runner = compiler.runners[0]
            self.assertEqual(runner["position"], [100, 200, 0])
            self.assertEqual((runner["attributes"]["X"], runner["attributes"]["Y"]), ("430", "-70"))


if __name__ == "__main__":
    unittest.main()