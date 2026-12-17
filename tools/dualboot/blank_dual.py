"""生成"清空双镜像区"的 UF2。

用途：从双镜像布局退回单镜像布局前，把 dual 专用的区域整片写回 0xFF，
      让 selector 描述表、模式日志、slot A/B、两块 NVS 全部变成出厂空状态。

为什么是"写 0xFF"而不是"擦除"：
  UF2 只能写数据，不能下发擦除命令。NOR flash 写入 0xFF 后存储单元
  仍处于擦除态（0xFF），所以效果等同于擦除，且不需要跑任何固件代码。

覆盖范围：0x2000 .. 0x9e000
  0x1000-0x1fff  selector 代码 + 描述表      -> 保留（单固件写入时会覆盖）
  0x1f00         描述表                     -> 保留
  0x2000         模式日志                   -> 清
  0x3000-0x6dfff slot A                     -> 清
  0x6e000-0x8dfff slot B                    -> 清
  0x8e000-0x95fff NVS B                     -> 清
  0x96000-0x9dfff NVS A                     -> 清
  0x9e000 之后    空闲
  0xf4000         bootloader                 -> 绝不触碰

用法:
    python3 blank_dual.py <out.uf2>
"""
import struct
import sys
from pathlib import Path

START = 0x2000
END = 0x9E000
PAYLOAD = 256  # 256 字节对齐，nRF52 flash 写粒度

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
    total = (END - START) // PAYLOAD
    assert (END - START) % PAYLOAD == 0
    blob = bytearray()
    for i in range(total):
        blob += block(i, total, START + i * PAYLOAD, b"\xff" * PAYLOAD)
    Path(out_path).write_bytes(bytes(blob))
    print("blank %#x..%#x  %d blocks  %d bytes -> %s"
          % (START, END, total, len(blob), out_path))


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "firmware/wipe_dual_area.uf2")
