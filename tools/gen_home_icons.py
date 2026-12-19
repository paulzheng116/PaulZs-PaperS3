#!/usr/bin/env python3
"""把首页像素图标（tools/home_icons.json）生成 main/apps/home_icons.h。

home_icons.json  中每个图标 32 行，
每行 8 位十六进制（最高位 = 最左像素，1 = 黑）。修改 json 后运行：
  python3 tools/gen_home_icons.py
"""
import json
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'tools', 'home_icons.json')
OUT = os.path.join(ROOT, 'main', 'apps', 'home_icons.h')

NAMES = [('读书', 'READ'), ('Token', 'TOKEN'), ('日历', 'CAL'), ('提醒', 'REMIND'), ('日签', 'CARD'),
         ('番茄钟', 'POMODORO'), ('天气', 'WEATHER'),
         ('数独', 'SUDOKU'), ('手冲台', 'BREW'), ('锁', 'LOCK')]

# 日期数字的横竖笔画与日历边框等粗，空隙略窄。
D35 = ['75557', '26227', '71747', '71717', '55711',
       '74717', '74757', '71111', '75757', '75717']


def main():
    data = json.load(open(SRC, encoding='utf-8'))
    lines = [
        '// 首页像素图标：1-bit 32×32，每行一个 uint32_t（最高位 = 最左像素，1 = 黑）。',
        '// 由 tools/gen_home_icons.py 从 tools/home_icons.json 生成，别手改。',
        '#pragma once',
        '#include <cstdint>',
        '',
        'namespace icons {',
        '',
        'constexpr int N = 32;',
        '',
    ]
    for cn, sym in NAMES:
        h = data[cn]
        assert len(h) == 256, cn
        rows = ['0x' + h[i:i + 8] + 'u' for i in range(0, 256, 8)]
        lines.append(f'// {cn}')
        lines.append(f'inline constexpr uint32_t {sym}[N] = {{')
        for i in range(0, 32, 8):
            lines.append('    ' + ', '.join(rows[i:i + 8]) + ',')
        lines.append('};')
        lines.append('')
    lines.append('// 日期数字每行低 3 位，bit2 为最左列。')
    lines.append('inline constexpr uint8_t DIGIT35[10][5] = {')
    for rows in D35:
        lines.append('    {' + ', '.join(rows) + '},')
    lines.append('};')
    lines.append('')
    lines.append('}  // namespace icons')
    lines.append('')
    open(OUT, 'w', encoding='utf-8').write('\n'.join(lines))
    print('wrote', OUT)


if __name__ == '__main__':
    main()
