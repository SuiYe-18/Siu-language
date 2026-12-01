#!/usr/bin/env bash
set -u
cd /d/Siu
SIU=./build/posix/siu

run() {
  local name="$1"; local code="$2"
  echo "=== $name ==="
  printf '%s\n' "$code" > /tmp/probe.siu
  $SIU run /tmp/probe.siu
  echo "exit=$?"
}

run "os.platform" 'import os
print(os.platform())'

run "os.pid" 'import os
print(os.pid())'

run "os.arch" 'import os
print(os.arch())'

run "os.run echo" 'import os
let r = os.run("echo hello-from-posix")
print("ok=" .. str(r.ok) .. " code=" .. str(r.code))
print("stdout=[" .. r.stdout .. "]")'

run "os.run exit3" 'import os
let r = os.run("exit 3")
print("code=" .. str(r.code))'

run "fs.write/read" 'import fs
fs.write_text("/tmp/siu_probe.txt", "posix-ok")
print(fs.read_text("/tmp/siu_probe.txt"))'

run "fs.exists/is_dir" 'import fs
print(fs.exists("examples"))
print(fs.is_dir("examples"))
print(fs.exists("nonexistent_xyz.siu"))'

run "fs.list_dir" 'import fs
let ns = fs.list_dir("examples")
for n in ns {
  if n == "hello.siu" { print("found hello.siu") }
}'

run "path.absolute" 'import path
print(path.absolute("examples/hello.siu"))'

echo "=== done ==="
