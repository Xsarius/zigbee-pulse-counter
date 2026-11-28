#!/usr/bin/env python3
"""Make a local Zigbee2MQTT OTA index from the .zigbee file of a firmware build.

    make_ota_index.py <build>/<file>.zigbee --out <folder>

Writes <folder>/water_counter_ota.json and <folder>/ota/<file>.zigbee. Copy both
into the Zigbee2MQTT data folder and set, in Zigbee2MQTT's configuration.yaml:

    ota:
      zigbee_ota_override_index_location: water_counter_ota.json

Only the newest file is kept in the index. Needs no extra Python packages.
"""
import argparse
import hashlib
import json
import pathlib
import shutil
import struct
import sys

MAGIC = 0x0BEEF11E
MODEL = "water-counter"      # Basic model ID, see zb_device.c
MANUFACTURER_CODE = 0x127F   # CONFIG_ZIGBEE_FOTA_MANUFACTURER_ID
IMAGE_TYPE = 0x5743          # CONFIG_ZIGBEE_FOTA_IMAGE_TYPE


def read_header(data):
    if len(data) < 56:
        sys.exit("not a Zigbee OTA file: too short")
    magic, _, hdr_len, _, mfr, itype, version, _ = struct.unpack_from("<IHHHHHIH", data, 0)
    (size,) = struct.unpack_from("<I", data, 52)
    if magic != MAGIC:
        sys.exit("not a Zigbee OTA file: wrong magic number")
    if size != len(data):
        sys.exit(f"file is {len(data)} bytes, its header says {size}")
    if (mfr, itype) != (MANUFACTURER_CODE, IMAGE_TYPE):
        sys.exit(f"not this device's image: 0x{mfr:04X}/0x{itype:04X}, "
                 f"expected 0x{MANUFACTURER_CODE:04X}/0x{IMAGE_TYPE:04X}")
    return version


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", type=pathlib.Path)
    ap.add_argument("--out", type=pathlib.Path, required=True)
    args = ap.parse_args()

    data = args.image.read_bytes()
    version = read_header(data)
    (args.out / "ota").mkdir(parents=True, exist_ok=True)
    shutil.copyfile(args.image, args.out / "ota" / args.image.name)
    entry = {
        "fileName": args.image.name,
        "fileVersion": version,
        "fileSize": len(data),
        "url": f"ota/{args.image.name}",       # relative to the Zigbee2MQTT data folder
        "imageType": IMAGE_TYPE,
        "manufacturerCode": MANUFACTURER_CODE,
        "modelId": MODEL,
        "sha512": hashlib.sha512(data).hexdigest(),
    }
    index = args.out / "water_counter_ota.json"
    index.write_text(json.dumps([entry], indent=2) + "\n")
    v = version.to_bytes(4, "big")
    print(f"v{v[0]}.{v[1]}.{v[2]}+{v[3]} (0x{version:08X}), {len(data)} bytes -> {index}")


if __name__ == "__main__":
    main()
