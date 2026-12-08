#!/bin/sh
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
source_tree=$1
target=$2
if [ -f "$target/build/libedge_cli.a" ]; then
  exit 0
fi
if [ ! -f "$source_tree/build/libedge_cli.a" ] || [ ! -d "$source_tree/src" ]; then
  exit 1
fi
for p in "$ROOT"/tools/edgejs/patches/*.patch; do
  if ! (cd "$source_tree/src" && patch -p1 -R --dry-run -s -i "$p" >/dev/null 2>&1); then
    echo "edgejs populate: $(basename "$p") is not applied in $source_tree/src; not copied" >&2
    exit 1
  fi
done
rm -rf "$target.partial"
mkdir -p "$target.partial"
cp -a "$source_tree/src" "$source_tree/build" "$target.partial/"
rm -rf "$target"
mv "$target.partial" "$target"
echo "edgejs populated $target from $source_tree"
