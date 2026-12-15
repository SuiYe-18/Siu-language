#!/usr/bin/env bash
# Install the packaged Linux binary into the user prefix.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
prefix="${PREFIX:-$HOME/.local}"

mkdir -p "$prefix/bin"
install -m 0755 "$here/siu" "$prefix/bin/siu"
install -m 0755 "$here/siu-rt" "$prefix/bin/siu-rt"
echo "installed: $prefix/bin/siu"
echo "installed: $prefix/bin/siu-rt"
case ":$PATH:" in
  *":$prefix/bin:"*) ;;
  *) echo "add this to PATH: export PATH=\"$prefix/bin:\$PATH\"" ;;
esac
