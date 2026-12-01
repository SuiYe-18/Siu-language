#!/usr/bin/env bash
# tools/msys2_compile_plat.sh — 单独 -c 编译 src/platform_posix.c，与 build.bat 同参。
set -x
cd /d/Siu

mkdir -p build/posixenv

echo "=== compile platform_posix.c standalone ==="
gcc -std=c11 -Wall -Wextra -Werror -O2 -I include -D_POSIX_C_SOURCE=200809L \
    -c src/platform_posix.c -o build/posixenv/platform_posix.o
ec=$?
echo "compile exit=$ec"
ls -l build/posixenv/platform_posix.o

echo "=== done ==="
exit $ec
