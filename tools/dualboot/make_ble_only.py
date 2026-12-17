"""生成"强制回蓝牙 slot A"的恢复/诊断包。

与 package.py 的区别：
  * 只打包 selector + 描述表 + slot A，包体更小、刷入更快；
  * slot B 的描述符 length=0 -> usable() 恒 false，selector 无论模式日志
    残留什么值都会落到 slot A，绝不会再卡进无 USB/无 BLE 的 2.4G 镜像；
  * 在 0x2000 模式页显式写入 mode=0 记录，使模式日志明确指向蓝牙。

用法:
    python3 make_ble_only.py <selector.bin> <slot_a.uf2> <out.uf2>
"""
import struct
import sys
import zlib
from pathlib import Path

import package as pkg

L = pkg.LAYOUT


def make(selector, a_path, out):
    image = pkg.read_uf2(a_path, L['SLOT_A_START'], L['SLOT_A_LIMIT'])
    boot = Path(selector).read_bytes()
    start = L['SELECTOR_START']
    meta = L['SELECTOR_META']
    if not 8 <= len(boot) <= meta - start:
        raise ValueError('Selector overlaps descriptor table')
    pkg.vector(boot, start)

    if len(image) > L['SLOT_A_LIMIT'] - L['SLOT_A_START']:
        raise ValueError('Slot A image too large')

    data = bytearray([255]) * (L['SLOT_A_LIMIT'] - start)
    data[:len(boot)] = boot
    data[L['SLOT_A_START'] - start:L['SLOT_A_START'] - start + len(image)] = image

    table = struct.pack('<4I', L['META_MAGIC'], 1, 2, 0)
    crc = zlib.crc32(image) & 0xFFFFFFFF
    table += struct.pack('<4I', 0, L['SLOT_A_START'], len(image), crc)
    table += struct.pack('<4I', 1, L['SLOT_B_START'], 0, 0)
    data[meta - start:meta - start + len(table)] = table

    mode = L['MODE_MAGIC']
    data[L['MODE_JOURNAL'] - start:L['MODE_JOURNAL'] - start + 8] = struct.pack(
        '<II', mode, (~mode) & 0xFFFFFFFF)

    pkg.emit(out, start, data)

    check = pkg.read_uf2(out, start, L['SLOT_A_LIMIT'])
    assert zlib.crc32(check[L['SLOT_A_START'] - start:L['SLOT_A_START'] - start + len(image)]) \
        == crc
    assert check[L['MODE_JOURNAL'] - start:L['MODE_JOURNAL'] - start + 8] == \
        struct.pack('<II', mode, (~mode) & 0xFFFFFFFF)
    print(f'ble-only {out}: slotA={len(image)}B crc={crc:#010x} slotB=disabled')


if __name__ == '__main__':
    make(*sys.argv[1:])
