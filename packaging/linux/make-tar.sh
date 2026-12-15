#!/usr/bin/env bash
# Build a self-contained Linux x64 tarball: binary, examples, docs, licenses.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$root"

version="$(sed -n 's/^#define SIU_VERSION "\(.*\)"/\1/p' include/siu/version.h | head -1)"
version="${version:-0.2.1}"
stage="dists/Siu-${version}-linux-x64"

./build-linux.sh
rm -rf "$stage"
mkdir -p "$stage" dists
cp build_linux/siu "$stage/siu"
cp build_linux/siu-rt "$stage/siu-rt"
cp -r examples "$stage/examples"
cp -r docs "$stage/docs"
cp README.md LICENSE COPYING COPYING.LESSER COPYING.RUNTIME "$stage/"
cp packaging/linux/install.sh "$stage/install.sh"
chmod +x "$stage/siu" "$stage/siu-rt" "$stage/install.sh"

tar -czf "dists/Siu-${version}-linux-x64.tar.gz" -C dists "Siu-${version}-linux-x64"
echo "wrote dists/Siu-${version}-linux-x64.tar.gz"
