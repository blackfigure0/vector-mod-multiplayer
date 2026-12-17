from copy import deepcopy
import xml.etree.ElementTree as ET

from prepare_simulation_assets import encode_rule


class TriggerTemplateCompiler:
    def __init__(self, root):
        self.templates = {node.attrib["Name"]: node for node in root}

    def loop(self, reference):
        template, name = reference.split(".", 1)
        for loop in self.templates[template].findall("Loop"):
            if loop.get("Name") == name:
                return loop
        raise ValueError("Missing trigger template loop: " + reference)

    def variable_names(self, loop, prefix):
        if prefix is None:
            return {}
        return {"_" + node.attrib["Name"]: "_" + prefix + node.attrib["Name"]
                for node in loop.findall("Using/*") if "ComplexName" in node.attrib}

    def container(self, node, kind, names=None, ancestors=()):
        if node is None:
            return None
        names = names or {}
        if "Template" in node.attrib:
            reference = node.attrib["Template"]
            if reference in ancestors:
                raise ValueError("Recursive trigger template: " + reference)
            return self.container(self.loop(reference).find(kind), kind, ancestors=ancestors + (reference,))
        result = ET.Element(node.tag, node.attrib)
        for child in node:
            if child.tag == {"Events": "EventBlock", "Conditions": "ConditionBlock", "Actions": "ActionBlock"}[kind]:
                reference = child.attrib["Template"]
                if reference in ancestors:
                    raise ValueError("Recursive trigger template block: " + reference)
                loop = self.loop(reference)
                expanded = self.container(loop.find(kind), kind,
                    self.variable_names(loop, child.get("Prefix")), ancestors + (reference,))
                if expanded is not None:
                    result.extend(expanded)
                continue
            copied = deepcopy(child)
            if child.tag not in ("SetVariable", "AppendValue"):
                copied.attrib = {key: names.get(value, value) for key, value in copied.attrib.items()}
            if child.tag == "Choose":
                nested = self.container(child, "Actions", ancestors=ancestors)
                copied[:] = list(nested)
            elif child.tag == "Operator":
                nested = self.container(child, "Conditions", ancestors=ancestors)
                copied[:] = list(nested)
            result.append(copied)
        return result

    def compile_loop(self, node):
        if "Template" in node.attrib:
            node = self.loop(node.attrib["Template"])
        compiled = ET.Element("Loop", {"Name": node.get("Name", "")})
        for kind in ("Events", "Conditions", "Actions"):
            expanded = self.container(node.find(kind), kind)
            if expanded is not None:
                compiled.append(expanded)
        return compiled

    def compile(self, trigger):
        content = trigger.find("Content")
        if content is None:
            raise ValueError("Trigger has no Content: " + trigger.get("Name", ""))
        compiled = ET.Element("TriggerProgram")
        initial = content.find("Init")
        if initial is not None:
            compiled.append(deepcopy(initial))
        template = content.find("Template")
        if template is not None:
            for loop in self.templates[template.attrib["Name"]].findall("Loop"):
                compiled.append(self.compile_loop(loop))
        for loop in content.findall("Loop"):
            compiled.append(self.compile_loop(loop))
        return encode_rule(compiled)