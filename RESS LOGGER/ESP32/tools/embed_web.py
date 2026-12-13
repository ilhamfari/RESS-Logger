# PlatformIO pre-build step: gzip web/index.html into include/web_ui.h so the
# whole web UI lives in flash and costs no RAM to serve.
import gzip
import os

Import("env")  # noqa: F821  (provided by PlatformIO)

root = env.subst("$PROJECT_DIR")  # noqa: F821
source = os.path.join(root, "web", "index.html")
target = os.path.join(root, "include", "web_ui.h")

with open(source, "rb") as f:
    # Normalise line endings so the output does not depend on the checkout.
    raw = f.read().replace(b"\r\n", b"\n")
data = gzip.compress(raw, 9, mtime=0)

rows = [",".join(str(b) for b in data[i:i + 20]) for i in range(0, len(data), 20)]
text = (
    "// Generated from web/index.html by tools/embed_web.py. Do not edit.\n"
    "#pragma once\n#include <Arduino.h>\n\n"
    "static const size_t WEB_UI_GZ_LEN = %d;\n"
    "static const uint8_t WEB_UI_GZ[] PROGMEM = {\n%s\n};\n" % (len(data), ",\n".join(rows))
)

old = None
if os.path.exists(target):
    with open(target, "r", encoding="utf-8") as f:
        old = f.read()
if old != text:
    with open(target, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)

print("Web UI: %d bytes -> %d bytes gzipped" % (len(raw), len(data)))
