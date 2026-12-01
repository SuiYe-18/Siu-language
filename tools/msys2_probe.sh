#!/usr/bin/env bash
# tools/msys2_probe.sh — 验证 msys gcc 的预处理宏，证明不定义 _WIN32。
set -x

echo "=== which gcc ==="
which gcc
gcc --version
gcc -dumpmachine
uname -a

echo "=== gcc -dM predefined macros (filtered) ==="
echo '#include <stdio.h>' | gcc -dM -E - | grep -E '_WIN32|_WIN64|__MSYS__|__CYGWIN__|__CYGWIN32__|_MSC_VER|__MINGW' || echo "(no match for _WIN32/__MSYS__/__CYGWIN__/__MINGW*)"

echo "=== explicit: does gcc define _WIN32? ==="
if echo | gcc -dM -E - | grep -qE '^#define[[:space:]]+_WIN32[[:space:]]'; then
    echo "RESULT: _WIN32 IS DEFINED (BAD — would activate platform_win.c)"
else
    echo "RESULT: _WIN32 is NOT defined (GOOD — will activate platform_posix.c)"
fi

echo "=== explicit: does gcc define __CYGWIN__ / __MSYS__? ==="
echo | gcc -dM -E - | grep -E '__CYGWIN__|__MSYS__' || echo "(neither)"

echo "=== probe done ==="
