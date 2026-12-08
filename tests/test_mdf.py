import re
from pathlib import Path
from xml.etree import ElementTree

root = Path(__file__).resolve().parents[1]
module = ElementTree.parse(root / "mdf/ldr.xml").find("module")
assert module.findtext("level") == "2"
assert module.findtext("version") == (root / "version.txt").read_text().strip()
registers = {int(reg.attrib["offset"]): reg.attrib for reg in module.findall("./registers/reg")}
assert set(registers) == {*range(6), *range(16, 20)}
default_array = re.search(r"light_defaults[^\n]*\{([^}]+)}", (root / "main/light.c").read_text())
assert [int(registers[i]["default"]) for i in range(6)] == [
    int(value) for value in default_array[1].split(",")
]
for i in range(6):
    assert registers[i]["access"] == "rw"
for i in range(16, 20):
    assert registers[i]["access"] == "r"
remote = {int(var.attrib["offset"]): var.attrib
          for var in module.findall("./remotevars/remotevar")}
assert set(remote) == {*range(6), 16, 17, 19}
assert remote[17]["type"] == "uint16_t"
for offset, var in remote.items():
    assert var["access"] == registers[offset]["access"]
    assert var.get("default") == registers[offset].get("default")
events = {(int(event.attrib["class"]), int(event.attrib["type"]), event.attrib["dir"])
          for event in module.findall("./events/event")}
assert events == {(20, 3, "out"), (20, 4, "out"), (1026, 2, "out"), (0, 31, "in"),
                  (1024, 32, "out"), (1024, 1, "in"), (1024, 2, "in"), (1024, 3, "out")}
print("MDF XML, register mapping, defaults and event declarations passed")
