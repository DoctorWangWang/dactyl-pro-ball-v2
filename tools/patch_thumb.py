"""裁掉右手拇指区 3 个 &none 空位，并修正轨迹球标识坐标。

索引对应（transform / keys / keymap 三层必须同步）：
  52 -> RC(4,6)  keys 950,290
  60 -> RC(5,6)  keys 800,490
  61 -> RC(5,7)  keys 925,515

每层 keymap 的第 5 行删第 5 个 binding，第 6 行删第 5、6 个 binding。
"""
import re
import sys
from pathlib import Path

DTSI = Path("config/boards/shields/charybdis_nano/charybdis_nano.dtsi")
KEYMAP = Path("config/charybdis_nano.keymap")

DROP_RC = {"RC(4,6)", "RC(5,6)", "RC(5,7)"}
DROP_KEYS_HINT = ("950  290", "800  490", "925  515")


def groups(line):
    """按 '&' 切出每个 binding 的起止位置。"""
    idx = [m.start() for m in re.finditer(r"&", line)]
    return idx + [len(line)]


def drop_groups(line, drops):
    idx = groups(line)
    if len(idx) - 1 <= max(drops):
        raise SystemExit(f"行内 binding 不足: {line!r}")
    out = []
    for i in range(len(idx) - 1):
        if i in drops:
            continue
        seg = line[idx[i]:idx[i + 1]]
        out.append(seg)
    text = "".join(out)
    # 收掉遗留的多余空白，保持可读
    return re.sub(r"[ \t]{2,}", "  ", text)


def patch_dtsi(path):
    lines = path.read_text(encoding="utf-8").split("\n")
    out = []
    removed_rc = 0
    removed_keys = 0
    for line in lines:
        stripped = line.strip()
        # transform map: 整行只有 RC(...) tokens
        if stripped and all(t.startswith("RC(") for t in stripped.split()):
            toks = stripped.split()
            kept = [t for t in toks if t not in DROP_RC]
            removed_rc += len(toks) - len(kept)
            if removed_rc and len(kept) != len(toks):
                out.append("                " + " ".join(kept))
                continue
        # keys: 每个 item 单独一行
        if "key_physical_attrs" in line and any(h in line for h in DROP_KEYS_HINT):
            removed_keys += 1
            continue
        out.append(line)
    if removed_rc != len(DROP_RC):
        raise SystemExit(f"transform 只删到 {removed_rc} 个 RC，期望 {len(DROP_RC)}")
    if removed_keys != len(DROP_KEYS_HINT):
        raise SystemExit(f"keys 只删到 {removed_keys} 项，期望 {len(DROP_KEYS_HINT)}")
    path.write_text("\n".join(out), encoding="utf-8")
    print(f"{path}: 删 RC {removed_rc} 个、keys {removed_keys} 项")


def patch_keymap(path):
    lines = path.read_text(encoding="utf-8").split("\n")
    inside = False
    row = 0
    trimmed = 0
    out = []
    for line in lines:
        if "bindings = <" in line and ">;" not in line:
            inside = True
            row = 0
            out.append(line)
            continue
        if inside and line.strip().startswith(">;"):
            inside = False
            out.append(line)
            continue
        if inside and line.strip():
            row += 1
            if row == 5:
                line = drop_groups(line, {4})
                trimmed += 1
            elif row == 6:
                line = drop_groups(line, {4, 5})
                trimmed += 1
        out.append(line)
    path.write_text("\n".join(out), encoding="utf-8")
    print(f"{path}: 处理 {trimmed} 行（应为层数×2）")


def patch_trackball(path):
    text = path.read_text(encoding="utf-8")
    text = text.replace("""        size = <140>;
        x = <600>;
        y = <380>;""", """        size = <140>;
        x = <920>;
        y = <290>;""")
    path.write_text(text, encoding="utf-8")
    print(f"{path}: trackball x/y -> 920/290")


if __name__ == "__main__":
    if "--dry" in sys.argv:
        print("dry-run 不做修改")
        sys.exit(0)
    patch_dtsi(DTSI)
    patch_keymap(KEYMAP)
    patch_trackball(Path("config/boards/shields/charybdis_nano/charybdis_nano_right.overlay"))
