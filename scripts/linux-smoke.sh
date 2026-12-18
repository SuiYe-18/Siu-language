#!/usr/bin/env bash
# Linux baseline smoke: every example, every acceptance input, POSIX helpers,
# and the JSON diagnostic contract used by the VS Code extension.
set -euo pipefail
cd "$(dirname "$0")/.."

./build-linux.sh
mkdir -p build

echo "[smoke] version"
./bin/siu --version | head -1

echo "[smoke] examples"
for f in examples/*.siu; do
  ./bin/siu "$f" >/dev/null 2>/tmp/siu-example.err
done

echo "[smoke] acceptance"
for f in tests/accept/*.siu; do
  base="$(basename "$f")"
  set +e
  ./bin/siu "$f" >/tmp/siu-out 2>/tmp/siu-err
  rc=$?
  set -e
  case "$base" in
    bad_type.siu)    [ "$rc" -eq 65 ] || { echo "FAIL $base exit=$rc"; exit 1; } ;;
    stack_error.siu) [ "$rc" -eq 70 ] || { echo "FAIL $base exit=$rc"; exit 1; } ;;
    *)               [ "$rc" -eq 0 ]  || { echo "FAIL $base exit=$rc"; cat /tmp/siu-err; exit 1; } ;;
  esac
done

echo "[smoke] POSIX time/rand/env"
cat >/tmp/siu-posix-smoke.siu <<'SIU'
import time
import rand
import env
println(time.iso())
println(str(time.monotonic() >= 0))
println(str(rand.int(1, 2)))
println(env.cwd())
SIU
./bin/siu /tmp/siu-posix-smoke.siu >/tmp/siu-posix.out 2>/tmp/siu-err
grep -q 'T.*Z' /tmp/siu-posix.out

echo "[smoke] net (tests/net, loopback only, no internet)"
for f in tests/net/*.siu; do
  ./bin/siu "$f" >/tmp/siu-net.out 2>/tmp/siu-err || {
    echo "FAIL $f"; cat /tmp/siu-err; exit 1;
  }
done
./bin/siu tests/net/net_urlencode.siu >/tmp/siu-net.out
grep -qx 'a%20b%2Fc%3Fd%3De%26f~' /tmp/siu-net.out
./bin/siu tests/net/net_loopback.siu >/tmp/siu-net.out
grep -qx 'ping:4' /tmp/siu-net.out
grep -qx 'hello 127.0.0.1' /tmp/siu-net.out

echo "[smoke] platform-only modules"
printf 'import audio\n' >/tmp/siu-audio.siu
set +e
./bin/siu /tmp/siu-audio.siu -check >/dev/null 2>/tmp/siu-audio.err
rc=$?
set -e
[ "$rc" -eq 65 ] || { echo "FAIL audio should be rejected, exit=$rc"; exit 1; }
grep -q 'SIU-E0306' /tmp/siu-audio.err

echo "[smoke] JSON diagnostics"
printf 'fn main() { let x = 1 + "a" }\n' >build/ci_bad.siu
set +e
./bin/siu build/ci_bad.siu -check --json >/tmp/siu-out 2>/tmp/siu-diag.jsonl
rc=$?
set -e
[ "$rc" -eq 65 ] || { echo "FAIL bad-type exit=$rc"; exit 1; }
grep -q '"schema_version":1' /tmp/siu-diag.jsonl
grep -q '"code":"SIU-E0501"' /tmp/siu-diag.jsonl
rm -f build/ci_bad.siu

echo "[smoke] --pc=elf"
rm -f /tmp/siu-smoke-fizz.elf
./bin/siu examples/fizzbuzz.siu -o /tmp/siu-smoke-fizz --pc=elf >/tmp/siu-elf-build.log
[ -s /tmp/siu-smoke-fizz.elf ] || { echo "FAIL no ELF output"; cat /tmp/siu-elf-build.log; exit 1; }
od -An -tx1 -N4 /tmp/siu-smoke-fizz.elf | tr -d ' \n' | grep -qx '7f454c46' || {
  echo "FAIL output is not ELF"; exit 1;
}
out="$(/tmp/siu-smoke-fizz.elf)"
printf '%s\n' "$out" | grep -qx 'Fizz'

echo "[smoke] native net.url_encode"
./bin/siu tests/net/net_urlencode.siu -o /tmp/siu-smoke-ue --pc=elf >/dev/null
[ -s /tmp/siu-smoke-ue.elf ] || { echo "FAIL no ELF for url_encode"; exit 1; }
first="$(/tmp/siu-smoke-ue.elf | head -1)"
[ "$first" = "a%20b%2Fc%3Fd%3De%26f~" ] || { echo "FAIL url_encode elf: $first"; exit 1; }

echo "[smoke] PASS"
