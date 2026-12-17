#!/usr/bin/env python3
"""把裸 bin 包成 UF2（nRF52840），给 selector 用。

UF2 每块固定 512 字节、携带 256 字节数据。这里按 256 字节对齐填充尾部，
因为 selector 链接出来通常不到 4KB。
"""

import struct
import sys

MAGIC0 = 0x0A324655
MAGIC1 = 0x9E5D5157
MAGIC_END = 0x0AB16F30
FAMILY_NRF52840 = 0xADA52840
FLAG_FAMILY_PRESENT = 0x00002000
PAYLOAD = 256


def pack(bin_path: str, base: int, out_path: str) -> None:
    with open(bin_path, "rb") as f:
        data = f.read()

    if len(data) % PAYLOAD:
        data += b"\xff" * (PAYLOAD - len(data) % PAYLOAD)

    blocks = len(data) // PAYLOAD
    with open(out_path, "wb") as out:
        for i in range(blocks):
            chunk = data[i * PAYLOAD : (i + 1) * PAYLOAD]
            header = struct.pack(
                "<IIIIIIII",
                MAGIC0,
                MAGIC1,
                FLAG_FAMILY_PRESENT,
                base + i * PAYLOAD,
                PAYLOAD,
                i,
                blocks,
                FAMILY_NRF52840,
            )
            out.write(header)
            out.write(chunk)
            out.write(b"\x00" * (476 - len(chunk)))
            out.write(struct.pack("<I", MAGIC_END))

    print(f"{out_path}: {blocks} blocks, base=0x{base:08X}, {len(data)} bytes")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        print("usage: uf2pack.py <in.bin> <base-hex> <out.uf2>")
        raise SystemExit(2)
    pack(sys.argv[1], int(sys.argv[2], 0), sys.argv[3])
