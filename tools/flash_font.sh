#!/bin/sh
# 把阅读器的点阵字库 fonts/bookfont.bin 烧进 flash 的 font 分区（只有换字体 / 改字号时才需要再烧）。
# 用法（先 source ~/DEV/Hardware/scripts/env.sh，并且 idf.py build 过）：
#   tools/flash_font.sh /dev/cu.usbmodemXXXX
set -e
cd "$(dirname "$0")/.."
PORT=${1:?用法: tools/flash_font.sh 串口}
BIN=fonts/bookfont.bin
TABLE=build/partition_table/partition-table.bin
[ -f "$BIN" ] || { echo "没有 $BIN，先按 README 生成字库"; exit 1; }
[ -f "$TABLE" ] || { echo "没有 $TABLE，先 idf.py build"; exit 1; }
python "$IDF_PATH/components/partition_table/parttool.py" --port "$PORT" --baud 921600 \
    --partition-table-file "$TABLE" write_partition --partition-name font --input "$BIN"
