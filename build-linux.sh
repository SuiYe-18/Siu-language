#!/usr/bin/env bash
# Build Siu for Linux/POSIX. Windows build.bat is deliberately untouched.
set -euo pipefail
cd "$(dirname "$0")"

CC="${CC:-gcc}"
CFLAGS="${CFLAGS:--std=c11 -Wall -Wextra -Werror -O2 -D_GNU_SOURCE -D_POSIX_C_SOURCE=200809L -I include}"
OUT="${OUT:-build_linux}"

CORE="array ast bytecode common compiler diag errors hashmap json_internal lexer main nativegen parser resolver stdlib strbuf tokens platform_posix utf8 value vm pe"
MODS="mod_math mod_str mod_list mod_map mod_io mod_fs mod_path mod_json mod_time_posix mod_rand_posix mod_env_posix mod_hash mod_re mod_os mod_fmt mod_test mod_diag mod_game_stub mod_net_stub"

mkdir -p "$OUT" build
rm -f "$OUT"/*.o "$OUT/siu"

echo "[linux] compiler: $($CC --version | head -1)"
OBJS=""
for n in $CORE $MODS; do
  echo "[linux] compiling $n.c"
  $CC $CFLAGS -c "src/$n.c" -o "$OUT/$n.o"
  OBJS="$OBJS $OUT/$n.o"
done

echo "[linux] linking $OUT/siu"
$CC -o "$OUT/siu" $OBJS -lm
mkdir -p bin
cp "$OUT/siu" bin/siu
echo "[linux] OK: $OUT/siu"
