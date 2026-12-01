#!/usr/bin/env bash
# tools/msys2_diffprobe.sh — 实测 MSYS2 (Cygwin) 与真 Linux 的行为差异。
echo "=== 1. /proc 是否存在 ==="
if [ -d /proc ]; then echo "/proc EXISTS"; ls /proc | head -5; else echo "/proc MISSING"; fi

echo "=== 2. /proc/self/exe ==="
if [ -e /proc/self/exe ]; then ls -l /proc/self/exe; else echo "/proc/self/exe MISSING"; fi

echo "=== 3. fork 基本行为 ==="
$SIU_EXE --version 2>/dev/null || true
bash -c 'if (echo hello-from-fork) | cat; then echo "pipe+fork OK"; fi'

echo "=== 4. symlink ==="
touch /tmp/siu_target.txt
ln -s /tmp/siu_target.txt /tmp/siu_link.txt 2>&1 && echo "symlink create OK" || echo "symlink FAILED"
ls -l /tmp/siu_link.txt 2>&1 || true

echo "=== 5. hardlink ==="
ln /tmp/siu_target.txt /tmp/siu_hard.txt 2>&1 && echo "hardlink create OK" || echo "hardlink FAILED"

echo "=== 6. 文件权限位 ==="
touch /tmp/siu_perm.txt
chmod 600 /tmp/siu_perm.txt
ls -l /tmp/siu_perm.txt
stat -c "mode=%a uid=%u gid=%g" /tmp/siu_perm.txt 2>&1 || true

echo "=== 7. poll on pipe ==="
bash -c 'echo test | { read line; echo "read: $line"; }' && echo "pipe read OK"

echo "=== 8. /bin/sh ==="
ls -l /bin/sh
/bin/sh -c 'echo "sh works: $0"'

echo "=== 9. msys-2.0.dll 依赖 ==="
ldd ./build/posix/siu 2>&1 | head -10

echo "=== 10. uname ==="
uname -a

echo "=== 11. clock_gettime CLOCK_MONOTONIC ==="
python3 -c "import time; print('monotonic:', time.monotonic())" 2>&1 || true

echo "=== done ==="
