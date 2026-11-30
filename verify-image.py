#!/usr/bin/env python3
"""Check the dodge boot container and its compressed AArch64 BootShim."""
import argparse
import struct
import sys
import zlib
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("image", type=Path)
parser.add_argument("--flash-output", type=Path)
args = parser.parse_args()
image = args.image.read_bytes()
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

if args.flash_output is not None:
    partition_size = 100_663_296
    if len(image) > partition_size:
        sys.exit("Boot image exceeds the dodge boot partition size")
    if args.image.resolve() == args.flash_output.resolve():
        sys.exit("Keep the compact and flash image paths distinct")
    with args.flash_output.open("wb") as flash_image:
        flash_image.write(image)
        flash_image.truncate(partition_size)
    if args.flash_output.stat().st_size != partition_size:
        sys.exit("Flash image size verification failed")
    print(f"Created flash boot.img ({partition_size:,} bytes)")
