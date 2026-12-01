#!/usr/bin/env bash
# tools/build_posix.sh — Linux/POSIX 原生构建入口
# 用法：./tools/build_posix.sh
# 产物：build/posix/siu
# 注意：本脚本只在类 Unix 系统（Linux/macOS）运行；Windows 请用 tools/build_posix.ps1
#       做前置检查，不要在 Windows 上真跑本脚本。
set -euo pipefail

cd "$(dirname "$0")/.."

CC="${CC:-gcc}"
CFLAGS="-std=c11 -Wall -Wextra -Werror -O2 -I include -D_POSIX_C_SOURCE=200809L"
OUT=build/posix
mkdir -p "$OUT"

CORE="array ast bytecode common compiler diag errors hashmap json_internal lexer main parser resolver stdlib strbuf tokens utf8 value vm pe platform_posix"
MODS="mod_math mod_str mod_list mod_map mod_io mod_fs mod_path mod_json mod_time mod_rand mod_env mod_hash mod_re mod_os mod_fmt mod_test mod_diag"

OBJS=()
for n in $CORE $MODS; do
    echo "[cc] src/$n.c"
    $CC $CFLAGS -c "src/$n.c" -o "$OUT/$n.o"
    OBJS+=("$OUT/$n.o")
done

echo "[link] $OUT/siu"
$CC -O2 -o "$OUT/siu" "${OBJS[@]}"

echo "[ok] $OUT/siu"