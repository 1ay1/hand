#!/usr/bin/env python3
# tools/icns.py OUT.icns DIR -- packs DIR/<size>.png (16 32 64 128 256 512
# 1024) into a macOS .icns, each slot holding its PNG as iconutil does.
import struct
import sys

out, d = sys.argv[1], sys.argv[2]
slots = [("icp4", 16), ("icp5", 32), ("ic11", 32), ("icp6", 64), ("ic12", 64), ("ic07", 128),
         ("ic13", 256), ("ic08", 256), ("ic14", 512), ("ic09", 512), ("ic10", 1024)]
body = b""
for kind, size in slots:
    png = open(f"{d}/{size}.png", "rb").read()
    body += kind.encode() + struct.pack(">I", 8 + len(png)) + png
open(out, "wb").write(b"icns" + struct.pack(">I", 8 + len(body)) + body)
