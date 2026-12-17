"""同时跟踪所有键盘 CDC 口：按端口号分文件记录，新插入的口自动加入。"""
import serial, serial.tools.list_ports as lp, time

DUR = 600
end = time.time() + DUR
conns = {}

def candidates():
    out = []
    for p in lp.comports():
        hw = p.hwid or ''
        if 'BTHENUM' in hw:
            continue
        if '1D50:615E' in hw or '2FE3:0004' in hw:
            out.append(p.device)
    return out

while time.time() < end:
    for dev in candidates():
        if dev in conns:
            continue
        try:
            s = serial.Serial(dev, 115200, timeout=0.2)
            f = open('D:/zmk-nano/tools/debug/cap_%s.log' % dev, 'ab')
            f.write(("\n=== attached %s at %.1fs ===\n" % (dev, DUR - (end - time.time()))).encode())
            f.flush()
            conns[dev] = (s, f)
        except Exception:
            pass
    for dev, (s, f) in list(conns.items()):
        try:
            n = s.in_waiting
            if n:
                f.write(s.read(n)); f.flush()
        except Exception:
            f.write(("\n=== detached %s ===\n" % dev).encode()); f.flush()
            try: s.close(); f.close()
            except Exception: pass
            del conns[dev]
    time.sleep(0.02)

for s, f in conns.values():
    f.close()
print("done", flush=True)
