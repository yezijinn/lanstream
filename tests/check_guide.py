"""Check the packaged UTF-8 instructions and each automation button against the GUI source."""
import ctypes as c
import re
from pathlib import Path

base = Path(__file__).resolve().parents[1]
kernel = c.WinDLL("kernel32", use_last_error=True)
handle = c.c_void_p
kernel.LoadLibraryExW.restype = handle
kernel.FindResourceW.restype = handle
kernel.LoadResource.restype = handle
kernel.LockResource.restype = handle
module = handle(kernel.LoadLibraryExW(str(base / "bin/LanStream.exe"), None, 2))
if not module:
    raise c.WinError(c.get_last_error())


def read_resource(number, name):
    resource = handle(kernel.FindResourceW(module, number, 10))
    if not resource:
        raise c.WinError(c.get_last_error())
    blob = handle(kernel.LoadResource(module, resource))
    data = c.string_at(kernel.LockResource(blob), kernel.SizeofResource(module, resource))
    if data != (base / "docs" / name).read_bytes():
        raise ValueError(f"stale embedded document {name}")
    return data.decode("utf-8-sig").replace("\r", "")


guide = read_resource(301, "automation-guide.md")
prompt = read_resource(302, "AI-AGENT-MCP.md")
kernel.FreeLibrary(module)
if prompt.count("{{URL}}") != 1 or "pc_status" not in prompt:
    raise ValueError("invalid endpoint placeholder or missing status tool")
pages = re.split(r"^## ", guide, flags=re.M)[1:]
if not pages or any(len(page.splitlines()) > 15 or max(map(len, page.splitlines())) > 49 for page in pages):
    raise ValueError("check modal pagination")
gui = (base / "src/gui/gui_main.cpp").read_text(encoding="utf8")
body = gui.split("static void drawAutomationPage(App& a) {")[1].split("static void render(")[0]
labels = re.findall(r'button\(a,.*?L"([^"]+)"', body)
for label in labels:
    label = re.sub(r"\\u([0-9a-fA-F]{4})", lambda m: chr(int(m[1], 16)), label)
    if not label or guide.count("【" + label + "】") < labels.count(label):
        raise ValueError("missing help for " + label)
print("PASS", len(pages), "pages", len(labels), "buttons, both resources match")
