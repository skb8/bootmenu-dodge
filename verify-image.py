#!/usr/bin/env python3
"""Check the dodge boot container and its compressed AArch64 BootShim."""
import struct
import sys
import zlib
from pathlib import Path

image = Path(sys.argv[1]).read_bytes()
if len(image) < 4096 or image[:8] != b"ANDROID!":
    sys.exit("Missing Android boot header")
kernel_size, ramdisk_size, _, header_size = struct.unpack_from("<4I", image, 8)
version, = struct.unpack_from("<I", image, 40)
if (version, header_size, ramdisk_size) != (4, 1584, 0):
    sys.exit("Expected a v4 boot image with an empty ramdisk")
if kernel_size == 0 or 4096 + kernel_size > len(image):
    sys.exit("Invalid kernel extent")
decoder = zlib.decompressobj(16 + zlib.MAX_WBITS)
payload = decoder.decompress(image[4096:4096 + kernel_size])
if not decoder.eof or payload[56:60] != b"ARM\x64":
    sys.exit("Invalid compressed BootShim")
if len(payload) <= 0x300000 or decoder.unused_data[:4] != b"\xd0\x0d\xfe\xed":
    sys.exit("Expected the firmware volume and the dodge DTB")
if b"_FVH" not in payload[:4096] or b"DODGE-BOOT-MENU" not in payload[:512]:
    sys.exit("Boot menu shim or firmware volume signature missing")
print(f"Validated dodge boot.img ({len(image):,} bytes)")
