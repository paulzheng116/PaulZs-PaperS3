#!/usr/bin/env python3
"""把首页像素图标（tools/home_icons.json）生成 main/apps/home_icons.h。

home_icons.json 来自 Figma「Paper S3 · 首页像素图标」页的 12 个组件（「锁」是 v0.12 锁屏加的，还没进 Figma）：每个图标 32 行，
每行 8 位十六进制（最高位 = 最左像素，1 = 黑）。在 Figma 里改了像素后，读回 json 再跑：
  python3 tools/gen_home_icons.py
"""
import json
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'tools', 'home_icons.json')
OUT = os.path.join(ROOT, 'main', 'apps', 'home_icons.h')

NAMES = [('读书', 'READ'), ('Token', 'TOKEN'), ('日历', 'CAL'), ('提醒', 'REMIND'), ('日签', 'CARD'),
         ('吃什么', 'EAT'), ('木鱼', 'MUYU'), ('摇骰子', 'DICE'), ('番茄钟', 'POMODORO'), ('天气', 'WEATHER'),
         ('数独', 'SUDOKU'), ('手冲台', 'BREW'), ('锁', 'LOCK')]

# 日历图标上的日期用 5×7 点阵、放大 2 倍画（每天由固件画当天日期）
D57 = {
    '0': ['.###.', '#...#', '#...#', '#...#', '#...#', '#...#', '.###.'],
    '1': ['..#..', '.##..', '..#..', '..#..', '..#..', '..#..', '.###.'],
    '2': ['.###.', '#...#', '....#', '...#.', '..#..', '.#...', '#####'],
    '3': ['####.', '....#', '....#', '.###.', '....#', '....#', '####.'],
    '4': ['...#.', '..##.', '.#.#.', '#..#.', '#####', '...#.', '...#.'],
    '5': ['#####', '#....', '####.', '....#', '....#', '#...#', '.###.'],
    '6': ['..##.', '.#...', '#....', '####.', '#...#', '#...#', '.###.'],
    '7': ['#####', '....#', '...#.', '..#..', '.#...', '.#...', '.#...'],
    '8': ['.###.', '#...#', '#...#', '.###.', '#...#', '#...#', '.###.'],
    '9': ['.###.', '#...#', '#...#', '.####', '....#', '...#.', '.##..'],
}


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
    lines.append('// 日历日期数字：5×7 点阵，每行低 5 位（bit4 = 最左）。画在图标 (CAL_DIGIT_X, CAL_DIGIT_Y) 起，放大 2 倍。')
    lines.append('constexpr int CAL_DIGIT_Y = 13;')
    lines.append('inline constexpr uint8_t DIGIT57[10][7] = {')
    for d in '0123456789':
        vals = ['0x%02x' % int(r.replace('#', '1').replace('.', '0'), 2) for r in D57[d]]
        lines.append('    {' + ', '.join(vals) + '},')
    lines.append('};')
    lines.append('')
    lines.append('}  // namespace icons')
    lines.append('')
    open(OUT, 'w', encoding='utf-8').write('\n'.join(lines))
    print('wrote', OUT)


if __name__ == '__main__':
    main()
