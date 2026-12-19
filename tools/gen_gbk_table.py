#!/usr/bin/env python3
"""生成 GBK（GB18030 双字节部分）→ Unicode 对照表，给读书应用解码 GBK 编码的 TXT 用。

数据来自 Python 自带的 gb18030 编解码器，不用下载任何东西。
用法：python3 tools/gen_gbk_table.py > main/gbk_table.inc
表的下标 = (首字节 - 0x81) * 191 + (次字节 - 0x40)，0 表示这个码位没有字。
"""
rows = []
for lead in range(0x81, 0xFF):
    for trail in range(0x40, 0xFF):
        cp = 0
        if trail != 0x7F:
            try:
                s = bytes([lead, trail]).decode("gb18030")
                if len(s) == 1 and ord(s) <= 0xFFFF:
                    cp = ord(s)
            except UnicodeDecodeError:
                pass
        rows.append(cp)
print("// 由 tools/gen_gbk_table.py 生成，别手改")
print(f"static const uint16_t GBK2U[{len(rows)}] = {{")
for i in range(0, len(rows), 16):
    print("    " + ",".join(f"0x{c:04x}" for c in rows[i:i + 16]) + ",")
print("};")
