#!/usr/bin/env python3
"""Install the dodge-specific firmware into the checked-out Mu-Silicium tree."""
import shutil
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parent
upstream, zlib = map(Path, sys.argv[1:])
device = upstream / "Platforms/OnePlus/dodgePkg"
module = device / "BootMenu"

shutil.copytree(root / "firmware", module, dirs_exist_ok=True)
puff = zlib / "contrib/puff"
shutil.copyfile(puff / "puff.h", module / "puff.h")
shutil.copyfile(zlib / "LICENSE", module / "LICENSE.zlib")
(module / "puff.c").write_text(
    '#include <Uefi.h>\n' + (puff / "puff.c").read_text().replace(
        "#include <setjmp.h>", '#include "PuffUefi.h"'
    )
)

def edit(relative_path, replacements):
    path = upstream / relative_path
    original = subprocess.check_output(
        ["git", "show", f"HEAD:{relative_path}"], cwd=upstream, text=True
    )
    for old, new in replacements:
        if original.count(old) != 1:
            raise RuntimeError(f"Unexpected Mu-Silicium source in {relative_path}: {old}")
        original = original.replace(old, new)
    path.write_text(original)

edit("Platforms/OnePlus/dodgePkg/dodge.dsc", [
    ("[LibraryClasses]", "[LibraryClasses]\n"
     "  PlatformBootManagerLib|dodgePkg/BootMenu/BootMenu.inf"),
])
edit("Platforms/OnePlus/dodgePkg/Include/DXE.inc", [
    ("  INF MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf\n", ""),
])
edit("Platforms/OnePlus/dodgePkg/Library/MemoryMapLib/MemoryMapLib.c", [
    ('{"UEFI_FD_Reserved",   0xA7400000, 0x00200000,',
     '{"BootMenuHandoff",    0xA7400000, 0x00001000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},\n'
     '  {"UEFI_FD_Reserved",   0xA7401000, 0x001FF000,'),
])
edit("BootShim/BootShim.S", [
    ("_Entry:\n  br", "_Entry:\n  ldr x7, =0xA7400000\n  str x0, [x7]\n  dsb sy\n  br"),
    ("\n.text\n.align 4", '\n.ascii "DODGE-BOOT-MENU"\n.text\n.align 4'),
])
# ABL already assembles vendor_boot and init_boot. The menu adds no ramdisk.
edit("build_uefi.py", [
    ('"Resources/ramdisk",', '"Resources/bootmenu-empty-ramdisk",'),
])
(upstream / "Resources/bootmenu-empty-ramdisk").write_bytes(b"")
