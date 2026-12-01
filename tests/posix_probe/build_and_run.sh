#!/usr/bin/bash
# 在 MSYS2 下编译并运行 posix_probe
set -e
cd /d/Siu
export SIU_PROBE_TMP="/tmp/siu_probe_run"
rm -rf "$SIU_PROBE_TMP"
mkdir -p "$SIU_PROBE_TMP"

echo "=== gcc version ==="
/usr/bin/gcc --version | head -1

echo "=== compiling probe ==="
# 注意：不能用 -Isrc，否则 src/stdlib.h 会影子替换系统 <stdlib.h>。
# 用 -iquote src 只影响 #include "..."，不影响 #include <...>。
/usr/bin/gcc -std=c11 -Wall -Wextra -Werror \
    -Iinclude -iquote src \
    tests/posix_probe/probe.c \
    src/platform_posix.c \
    src/common.c \
    -o build/posix/posix_probe.exe

echo "=== running probe ==="
./build/posix/posix_probe.exe > build/posixmatrix/probe.log 2>&1
echo "=== exit=$? ==="
echo "=== tail of log ==="
tail -n 5 build/posixmatrix/probe.log
