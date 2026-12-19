#!/usr/bin/env python3
"""通过 USB 串口操作 Paper S3：模拟点击、导出屏幕画面为 PNG。

打开串口会让板子重启，所以每次运行都从首页开始。导出的是帧缓冲（程序要画的内容），
看排版、文字、坐标用；墨水屏实际的残影 / 灰阶效果仍要看真机。

用法（先 source scripts/env.sh，用 IDF 自带的 python，它有 pyserial）：
  python tools/devshot.py /dev/cu.usbmodem4101 out/ shot:home tap:270,600 wait:1.5 shot:dice
命令：
  shot:NAME   导出画面到 OUTDIR/NAME.png
  tap:X,Y     模拟点击（坐标同屏幕，540×960 竖屏）
  wait:SEC    等待
  home        回首页
  imu         打印加速度计读数
  kvdel:KEY   删掉一项存档（清理测试数据）
  swipe:L / swipe:R     模拟往左 / 往右划
  drag:X0,Y0,X1,Y1[,N]  模拟按住从 (X0,Y0) 拖到 (X1,Y1)，分 N 步（默认 20，每步一轮主循环约 10ms；锁屏滑块用）
  put:本地路径,板上路径  把文件写进 SD 卡（板上路径以 /sdcard/ 开头，会自动建目录）
  rm:板上路径           删掉 SD 卡上的文件
  ls:板上目录           列出 SD 卡目录
"""
import os
import struct
import sys
import time
import zlib

import serial


def write_png(path, w, h, rows):
    raw = b"".join(b"\x00" + bytes(r) for r in rows)

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


class Dev:
    def __init__(self, port):
        self.s = serial.Serial(port, 115200, timeout=0.2)
        self.s.dtr = False
        self.s.rts = False
        self.buf = b""

    def readline(self, timeout):
        end = time.time() + timeout
        while time.time() < end:
            i = self.buf.find(b"\n")
            if i >= 0:
                line, self.buf = self.buf[:i], self.buf[i + 1:]
                return line.decode("utf-8", "replace").rstrip("\r")
            self.buf += self.s.read(65536)
        return None

    def wait_for(self, prefix, timeout):
        end = time.time() + timeout
        while time.time() < end:
            line = self.readline(end - time.time())
            if line is None:
                break
            if line.startswith("@@") or "E (" in line or "Guru" in line or "abort" in line:
                print("  ", line)
            if line.startswith(prefix):
                return line
        return None

    def send(self, cmd):
        self.s.write((cmd + "\n").encode())
        self.s.flush()

    def drain(self, secs):
        end = time.time() + secs
        while time.time() < end:
            line = self.readline(end - time.time())
            if line is None:
                break
            if line.startswith("@@") or "E (" in line or "Guru" in line or "abort" in line or "W (" in line or \
                    (os.environ.get("DEVSHOT_LOG") and line.startswith("I (")):  # DEVSHOT_LOG=1 时也打印普通日志
                print("  ", line)

    def put(self, local, remote):
        data = open(local, "rb").read()
        self.send("put " + remote)
        if not self.wait_for("@@OK put", 5):
            print("  !! 板上打不开", remote)
            return
        lines = [f"w {data[i:i + 300].hex()}\n".encode() for i in range(0, len(data), 300)]
        t0 = time.time()
        # 板上串口驱动收满会丢数据：最多 8 行在路上，每收到一个 @@W 回执再发下一行
        sent = acked = 0
        while acked < len(lines):
            while sent < len(lines) and sent - acked < 8:
                self.s.write(lines[sent])
                sent += 1
            line = self.readline(10)
            if line is None:
                print("  !! 回执超时，已确认", acked, "/", len(lines), "行")
                return
            if line.startswith("@@W "):
                acked += 1
            elif line.startswith("@@ERR"):
                print("  ", line[:80])
        self.send("end")
        r = self.wait_for("@@OK end", 120)
        ok = r and int(r.split()[-1]) == len(data)
        print(f"  {'写好' if ok else '!! 大小不符'} {remote}（{len(data)} 字节，{time.time() - t0:.1f} 秒）")

    def shot(self, path):
        self.send("shot")
        head = self.wait_for("@@SHOT", 10)
        if not head:
            print("  !! 没收到画面")
            return
        _, w, h = head.split()
        w, h = int(w), int(h)
        rows = []
        while len(rows) < h:
            line = self.readline(10)
            if line is None:
                print("  !! 画面传输中断")
                return
            if len(line) != w:
                continue
            rows.append([int(c, 16) * 17 for c in line])
        write_png(path, w, h, rows)
        print("  saved", path)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(1)
    port, outdir, cmds = sys.argv[1], sys.argv[2], sys.argv[3:]
    os.makedirs(outdir, exist_ok=True)
    d = Dev(port)
    if not d.wait_for("@@PAGE", 15):
        print("  (没等到开机标记，直接开始)")
    d.drain(2.5)  # 等首页刷完
    for c in cmds:
        print(">", c)
        if c.startswith("shot:"):
            d.shot(os.path.join(outdir, c[5:] + ".png"))
        elif c.startswith("tap:"):
            x, y = c[4:].split(",")
            d.send(f"tap {x} {y}")
            d.drain(1.2)
        elif c.startswith("wait:"):
            d.drain(float(c[5:]))
        elif c.startswith("kvdel:"):
            d.send("kvdel " + c[6:])
            d.drain(0.5)
        elif c.startswith("swipe:"):
            d.send("swipe " + ("-1" if c[6:].upper().startswith("L") else "1"))
            d.drain(1.2)
        elif c.startswith("drag:"):
            d.send("drag " + " ".join(c[5:].split(",")))
            d.drain(1.5)
        elif c.startswith("put:"):
            local, remote = c[4:].split(",", 1)
            d.put(local, remote)
        elif c.startswith("rm:"):
            d.send("rm " + c[3:])
            d.wait_for("@@", 5)
        elif c.startswith("ls:"):
            d.send("ls " + c[3:])
            d.wait_for("@@OK ls", 5)
        elif c in ("home", "imu"):
            d.send(c)
            d.drain(1.2)
        else:
            print("  未知命令", c)


if __name__ == "__main__":
    main()
