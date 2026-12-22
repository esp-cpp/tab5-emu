#!/usr/bin/env python3
"""After linking (builds that execute from flash): store the code that runs
from PSRAM in its flash slot, and write the build's core files for the SD
card.

usage: post_link.py <app.elf> --cores=<dir> [--sdk-core=<file>...]

1. .tab5_res (code that runs from PSRAM for good: LVGL and the GUI,
   components/tab5-emu/psram_code.ld) is copied into its slot in
   .flash.tab5_res_store (_tab5_res_lma) and changed to NOBITS, so elf2image
   leaves the PSRAM section out of the image; src/ext_ram_data.c copies it
   back at boot. Running it again is harmless (the section is NOBITS then).
2. <dir>/cores.json lists the emulator-SDK core files the firmware ships
   (--sdk-core, built with it: components/emu-sdk), copied there as
   shared_files: they fit any firmware with the SDK, so on the card they go
   in the shared folder (cores/), where the hosts copy them only when the
   card's file differs (its size or its header's SHA-256). "placeholder": a
   core made without its game (its version says "no game"), which the hosts
   never copy over one made with it. It still names
   the build's own folder (cores/<the first 8 hex digits of the ELF's
   SHA-256: esp_app_desc_t::app_elf_sha256, which elf2image takes from this
   script's output>), which holds no files now: the game cores were a code
   overlay linked with the firmware, and the link's hosts still make it.
"""
import hashlib
import json
import os
import shutil
import struct
import sys
import zlib

SHT_PROGBITS, SHT_NOBITS = 1, 8
SHF_ALLOC = 0x2

elf_path = sys.argv[1]
cores_dir = next((a.split("=", 1)[1] for a in sys.argv[2:] if a.startswith("--cores=")), None)
sdk_cores = [a.split("=", 1)[1] for a in sys.argv[2:] if a.startswith("--sdk-core=")]
if not cores_dir:
    sys.exit("post_link: --cores=<dir> is missing")
elf = bytearray(open(elf_path, "rb").read())
(shoff,) = struct.unpack_from("<I", elf, 0x20)
shentsize, shnum, shstrndx = struct.unpack_from("<HHH", elf, 0x2E)
secs = [list(struct.unpack_from("<10I", elf, shoff + i * shentsize)) for i in range(shnum)]


def cstr(off):
    return bytes(elf[off : elf.index(b"\0", off)]).decode()


names = [cstr(secs[shstrndx][4] + s[0]) for s in secs]
symtab = secs[names.index(".symtab")]
strtab_off = secs[symtab[6]][4]
symbols = {}
for off in range(symtab[4], symtab[4] + symtab[5], 16):
    st_name, value, size, info, other, shndx = struct.unpack_from("<IIIBBH", elf, off)
    symbols.setdefault(cstr(strtab_off + st_name), value)


def holder(addr):
    """the loaded section that holds addr: (index, file offset)"""
    for i, s in enumerate(secs):
        if s[1] not in (0, SHT_NOBITS) and s[2] & SHF_ALLOC and s[3] <= addr < s[3] + s[5]:
            return i, s[4] + addr - s[3]
    return None, None


# 1. .tab5_res into its slot
stored = 0
if ".tab5_res" in names:
    i = names.index(".tab5_res")
    size = secs[i][5]
    if secs[i][1] == SHT_PROGBITS:
        if size:
            if "_tab5_res_lma" not in symbols:
                sys.exit("post_link: _tab5_res_lma is not linked (is components/tab5-emu/psram_code.ld in the link?)")
            lma = symbols["_tab5_res_lma"]
            hi, foff = holder(lma)
            if hi is None or names[hi] != ".flash.tab5_res_store" or lma + size > secs[hi][3] + secs[hi][5]:
                sys.exit(f"post_link: the PSRAM code's slot at {lma:#x} is not inside .flash.tab5_res_store")
            elf[foff : foff + size] = elf[secs[i][4] : secs[i][4] + size]
            stored = size
        struct.pack_into("<I", elf, shoff + i * shentsize + 4, SHT_NOBITS)
        open(elf_path, "wb").write(elf)

# 2. the core files (named by the SHA-256 of the ELF as it leaves this step)
elf_sha256 = hashlib.sha256(bytes(elf)).digest()
card_dir = f"cores/{elf_sha256[:4].hex()}"
os.makedirs(cores_dir, exist_ok=True)
for f in os.listdir(cores_dir):
    if f.endswith((".bin", ".core")) or f == "cores.json":
        os.remove(os.path.join(cores_dir, f))
shared = []
for path in sdk_cores:
    # (components/emu-sdk/include/emu/core_file.h: its name)
    data = open(path, "rb").read()
    if data[:8] != b"EMUCORE\0":
        sys.exit(f"post_link: {path} is not an emulator-SDK core file")
    name = data[32:48].split(b"\0")[0].decode()
    file = os.path.basename(path)
    shutil.copyfile(path, os.path.join(cores_dir, file))
    shared.append({"core": name, "file": file, "size": len(data), "crc32": f"{zlib.crc32(data) & 0xFFFFFFFF:08x}",
                   "header_sha256": hashlib.sha256(data[:512]).hexdigest()})
    if data[84:116].startswith(b"no game"):  # (its version: made without the game, e.g. tpm.core without a disc)
        shared[-1]["placeholder"] = True
json.dump({"elf_sha256": elf_sha256.hex(), "card_dir": card_dir, "files": [],
           "shared_dir": "cores", "shared_files": shared},
          open(os.path.join(cores_dir, "cores.json"), "w"), indent=2)
print(f"post_link: {len(sdk_cores)} SDK core files ({sum(f['size'] for f in shared) // 1024} KB, {cores_dir}); "
      f"{stored // 1024} KB of PSRAM code stored in flash")
