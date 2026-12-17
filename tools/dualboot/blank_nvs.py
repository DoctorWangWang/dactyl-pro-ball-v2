"""只清"模式页 + 两块 NVS"，保留 selector、描述表、slot A/B。

用途：换主控 / 出现 Security failed err 2 / 左右手一直"在线－断开"跳 时，
      清掉配对信息和当前模式，但不动固件镜像。刷完直接能启动，
      不需要再重刷 1MB 的 dual 包。

为什么这样够：
  蓝牙模式的 bond 存在 central 侧（右手 NVS_A），peripheral 侧也有自己的
  bond 记录。换主控后新芯片的静态地址与旧 bond 对不上 -> 认证失败。
  清掉两边 NVS 即可重新配对；ESB（2.4G）没有 bond，靠固定 pipe，本身不受影响。

覆盖范围（其余全部不碰）：
  0x2000   - 0x3000   模式日志         -> 清（刷完 mode=0，进 slot A 蓝牙）
  0x8e000  - 0x9e000  NVS B + NVS A    -> 清（两块配对信息一起清）
  0x1000   - 0x1f00   selector 代码    -> 保留
  0x1f00   - 0x2000   描述表 CRC       -> 保留
  0x3000   - 0x8e000  slot A / slot B  -> 保留
  0xf4000  bootloader                  -> 绝不触碰

用法:
    python3 blank_nvs.py <out.uf2>
"""
import struct
import sys
from pathlib import Path

RANGES = [(0x2000, 0x3000), (0x8E000, 0x9E000)]
PAYLOAD = 256

MAGIC0 = 0x0A324655
MAGIC1 = 0x9E5D5157
MAGIC_END = 0x0AB16F30
FLAG_FAMILY = 0x00002000
FAMILY_NRF52840 = 0xADA52840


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


def main(out_path):
    spans = []
    for start, end in RANGES:
        assert (end - start) % PAYLOAD == 0
        spans += list(range(start, end, PAYLOAD))
    total = len(spans)
    blob = bytearray()
    for i, addr in enumerate(spans):
        blob += block(i, total, addr, b"\xff" * PAYLOAD)
    Path(out_path).write_bytes(bytes(blob))
    print("blank %s  %d blocks  %d bytes -> %s"
          % (", ".join("%#x..%#x" % r for r in RANGES), total, len(blob), out_path))


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "firmware/wipe_nvs.uf2")
