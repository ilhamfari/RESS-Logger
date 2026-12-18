"""Build work/webui-preview.html: the real web page with a fake gateway in front.

    python work/webui-preview/make_preview.py

Open the result in any browser (double-click). Needs build/web/dump.json from
the web PC test (python work/pc_tests/run_all.py web).
"""
import json
from pathlib import Path

HERE = Path(__file__).resolve().parent
WORK = HERE.parent
PAGE = WORK.parent / "ESP32/web/index.html"
DUMP = WORK / "pc_tests/build/web/dump.json"

data = json.loads(DUMP.read_text(encoding="utf-8"))
mock = (HERE / "mock.js").read_text(encoding="utf-8").replace("__DATA__", json.dumps(data))
page = PAGE.read_text(encoding="utf-8")
marker = '<script>\n"use strict";'
if marker not in page:
    marker = '<script>\r\n"use strict";'
assert page.count(marker) == 1
out = WORK / "webui-preview.html"
out.write_text(page.replace(marker, "<script>" + mock + "</script>\n" + marker), encoding="utf-8")
print("written", out)
