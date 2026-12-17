"""彻底清空 nosd 布局下的主控 flash（保留 bootloader 与 0x1000 起的 4KB 入口）。

用法:
    python3 blank_full.py all     <out.uf2>   0x2000..0xf4000  全清（双镜像区 + 单固件 NVS）
    python3 blank_full.py storage <out.uf2>   0xd4000..0xf4000 只清 nosd 单固件的 NVS

覆盖范围:
  0x1000  - 0x1fff   4KB 启动入口。bootloader 固定跳 0x1000，不能清：
                     双镜像布局下是 selector 代码 + 0x1f00 描述表，
                     nosd 单固件下是 app 向量表 + 头部。
  0x2000  - 0x9dfff  双镜像布局：模式页 / SLOT_A / SLOT_B / NVS_B / NVS_A
  0x9e000 - 0xd3fff  空闲（两个布局都没用）
  0xd4000 - 0xf3fff  nosd 单固件的 storage_partition（NVS，128KB）
  0xf4000 ...        Adafruit bootloader（绝不触碰）

原理同 blank_dual.py：UF2 只能写数据，不能下发擦除命令；Adafruit bootloader
落盘 UE2 时对目标页先擦后写，写入 0xFF 即等价擦除，不需要板上跑任何代码。
"""
import struct
import sys
from pathlib import Path

PAYLOAD = 256
MAGIC0, MAGIC1, MAGIC_END = 0x0A324655, 0x9E5D5157, 0x0AB16F30
FLAG_FAMILY, FAMILY_NRF52840 = 0x00002000, 0xADA52840

RANGES = {
    "all": [(0x2000, 0xF4000)],
    "storage": [(0xD4000, 0xF4000)],
}


def block(seq, total, addr, data):
    b = bytearray(512)
    struct.pack_into("<I", b, 0, MAGIC0)
    struct.pack_into("<I", b, 4, MAGIC1)
    struct.pack_into("<I", b, 8, FLAG_FAMILY)
    struct.pack_into("<I", b, 12, addr)
    struct.pack_into("<I", b, 16, len(data))
    struct.pack_into("<I", b, 20, seq)
    struct.pack_into("<I", b, 24, total)
    struct.pack_into("<I", b, 28, FAMILY_NRF52840)
    b[32:32 + len(data)] = data
    struct.pack_into("<I", b, 508, MAGIC_END)
    return bytes(b)


def main(mode, out_path):
    if mode not in RANGES:
        raise SystemExit(f"unknown mode: {mode} (expected all|storage)")
    spans = []
    for start, end in RANGES[mode]:
        assert start % PAYLOAD == 0 and end % PAYLOAD == 0, "not 256-byte aligned"
        spans.extend(range(start, end, PAYLOAD))
    total = len(spans)
    blob = bytearray()
    for i, addr in enumerate(spans):
        blob += block(i, total, addr, b"\xff" * PAYLOAD)
    Path(out_path).write_bytes(bytes(blob))
    lo = min(a for start, end in RANGES[mode] for a in (start,))
    hi = max(end for start, end in RANGES[mode])
    print("blank[%s] %#x..%#x  %d blocks  %d bytes -> %s"
          % (mode, lo, hi, total, len(blob), out_path))


if __name__ == "__main__":
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    main(sys.argv[1], sys.argv[2])
