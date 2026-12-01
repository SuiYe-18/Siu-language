#!/usr/bin/env bash
# tools/msys2_fullbuild.sh — 在 MSYS2 下全量编译链接 Siu POSIX 版。
# 与 tools/build_posix.sh 同参，但日志更详细、失败不立即退出以便收集全部错误。
set -u
cd /d/Siu

CC=gcc
CFLAGS="-std=c11 -Wall -Wextra -Werror -O2 -I include -D_POSIX_C_SOURCE=200809L"
OUT=build/posix
mkdir -p "$OUT"

CORE="array ast bytecode common compiler diag errors hashmap json_internal lexer main parser resolver stdlib strbuf tokens utf8 value vm pe platform_posix"
MODS="mod_math mod_str mod_list mod_map mod_io mod_fs mod_path mod_json mod_time mod_rand mod_env mod_hash mod_re mod_os mod_fmt mod_test mod_diag"

fail=0
for n in $CORE $MODS; do
    echo "=== cc src/$n.c ==="
    if ! $CC $CFLAGS -c "src/$n.c" -o "$OUT/$n.o" 2>&1; then
        echo "!!! FAILED: src/$n.c"
        fail=1
    fi
done

if [ "$fail" -ne 0 ]; then
    echo "=== compile phase had failures; skipping link ==="
    exit 1
fi

echo "=== link $OUT/siu ==="
OBJS=""
for n in $CORE $MODS; do
    OBJS="$OBJS $OUT/$n.o"
done
$CC -O2 -o "$OUT/siu" $OBJS
ec=$?
echo "link exit=$ec"
ls -l "$OUT/siu" 2>&1 || true
exit $ec
