#!/usr/bin/env bash
# tools/msys2_run.sh — 在 MSYS2 下跑 POSIX 版 siu 的冒烟测试。
set -u
cd /d/Siu

SIU=./build/posix/siu

echo "=== which siu ==="
ls -l $SIU

echo "=== run hello.siu ==="
$SIU run examples/hello.siu
echo "hello exit=$?"

echo "=== run vars.siu ==="
$SIU run examples/vars.siu
echo "vars exit=$?"

echo "=== run forloop.siu ==="
$SIU run examples/forloop.siu
echo "forloop exit=$?"

echo "=== run closure.siu ==="
$SIU run examples/closure.siu
echo "closure exit=$?"

echo "=== run recursion.siu ==="
$SIU run examples/recursion.siu
echo "recursion exit=$?"

echo "=== run os_run.siu ==="
$SIU run examples/os_run.siu
echo "os_run exit=$?"

echo "=== run jsonrw.siu ==="
$SIU run examples/jsonrw.siu
echo "jsonrw exit=$?"

echo "=== os.platform ==="
echo 'print(os.platform())' > /tmp/t1.siu
$SIU run /tmp/t1.siu
echo "platform exit=$?"

echo "=== os.pid ==="
echo 'print(os.pid())' > /tmp/t2.siu
$SIU run /tmp/t2.siu
echo "pid exit=$?"

echo "=== fs.list_dir('.') ==="
echo 'for (n in fs.list_dir("examples")) { print(n) }' > /tmp/t3.siu
$SIU run /tmp/t3.siu
echo "listdir exit=$?"

echo "=== fs.write/read roundtrip ==="
echo 'fs.write_text("/tmp/siu_posix_probe.txt", "posix-ok")
print(fs.read_text("/tmp/siu_posix_probe.txt"))' > /tmp/t4.siu
$SIU run /tmp/t4.siu
echo "fs roundtrip exit=$?"

echo "=== done ==="
