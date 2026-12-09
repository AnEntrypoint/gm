#!/bin/sh
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
KEY=$("$ROOT/tools/edgejs/key.sh")
SRC=${EDGEJS_SRC:-/workspace/tmp/edge/$KEY/src}
TOOLS=${WASIXCC_HOME:-/data/workspace/tools/cache/thebird/wasixcc}
test -d "$SRC/wasix" || { echo "no keyed tree at $SRC; run tools/edgejs/populate.sh first" >&2; exit 1; }
test -x "$TOOLS/bin/wasixcc" || { echo "no wasixcc at $TOOLS/bin; set WASIXCC_HOME" >&2; exit 1; }
fetch_at() {
  dir="$SRC/$1"; url="$2"; sha="$3"
  if [ -e "$dir/.git" ] && [ "$(git -C "$dir" rev-parse HEAD 2>/dev/null)" = "$sha" ]; then return 0; fi
  rm -rf "$dir"; mkdir -p "$dir"
  git -C "$dir" init -q
  git -C "$dir" fetch -q --depth 1 "$url" "$sha"
  git -C "$dir" checkout -q --detach FETCH_HEAD
}
fetch_at deps/libuv-wasix https://github.com/wasix-org/libuv.git 6fe6259894375cef3a7289d7dcc0a35e539191b3
fetch_at deps/openssl-wasix https://github.com/wasix-org/openssl.git a8632cb81bc5a62f77f6286019ac922d1cd8e270
export WASIXCC_SYSROOT_PREFIX="$TOOLS/toolchain"
export WASIXCC_LLVM_LOCATION="$TOOLS/toolchain/llvm"
export WASIXCC_BINARYEN_LOCATION="$TOOLS/toolchain/binaryen"
export PATH="$TOOLS/bin:$TOOLS/toolchain/llvm/bin:$TOOLS/toolchain/binaryen/bin:$PATH"
cd "$SRC"
./wasix/build-wasix.sh
WASM="$SRC/build-wasix/edgejs.wasm"
test -s "$WASM" || { echo "no edgejs.wasm at $WASM" >&2; exit 1; }
echo "EDGEJS_WASIX key=$KEY wasm=$WASM bytes=$(wc -c < "$WASM") sha256=$(sha256sum "$WASM" | cut -d' ' -f1)"
