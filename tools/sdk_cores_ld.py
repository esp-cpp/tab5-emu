#!/usr/bin/env python3
"""The emulator-SDK core files this firmware ships, as symbols for its link.

usage: sdk_cores_ld.py <out.ld> <core file>...

For each <name>.core (components/emu-sdk/include/emu/core_file.h), <out.ld>
defines two absolute symbols:
- tab5_sdk_core_size_<name>: the file's size, which the firmware tells the
  link's hosts it needs in its core folder (main.cpp);
- tab5_sdk_core_crc_<name>: the CRC-32 of its image, which nothing uses: it
  makes the firmware's ELF, and so its core folder on the card
  (cores/<ELF SHA-256 prefix>/, tools/overlay_image.py), change whenever the
  core does. The hosts copy only files that are not there at their size, so
  a folder's files must never change.
Writes <out.ld> only when that changes (a relink otherwise).
"""
import os
import struct
import sys

out, files = sys.argv[1], sys.argv[2:]
lines = ["/* the emulator-SDK core files this firmware ships (tools/sdk_cores_ld.py) */"]
for path in files:
    data = open(path, "rb").read(148)
    if len(data) < 148 or data[:8] != b"EMUCORE\0":
        sys.exit(f"sdk_cores_ld: {path} is not a core file")
    name = os.path.basename(path).rsplit(".", 1)[0]
    crc = struct.unpack_from("<I", data, 8 + 4 + 4 + 16 + 16 + 4 + 4 * 7)[0]  # image_crc32
    lines.append(f"tab5_sdk_core_size_{name} = {os.path.getsize(path)};")
    lines.append(f"tab5_sdk_core_crc_{name} = 0x{crc:08x};")
text = "\n".join(lines) + "\n"
if not os.path.exists(out) or open(out).read() != text:
    open(out, "w").write(text)
