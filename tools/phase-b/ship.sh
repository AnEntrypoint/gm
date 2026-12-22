#!/usr/bin/env bash
cd "$(git rev-parse --show-toplevel)"
GATE=${GATE_TICKET:-$(for root in /workspace /config; do [ -f "$root/hyperagent/scripts/gate-ticket.cjs" ] && { echo "$root/hyperagent/scripts/gate-ticket.cjs"; break; }; done)}
BUILD=${RED_BUILD:-build/rel-edge}
TIMING="check-idle-cpu check-worker-growth"
COPY="check-update-checkout check-update-checked check-handover-in-flight check-relay-reexec"
ASAN="check-asan-retention"
HOSTED="check-update-lock"
PLATFORM="check-playwriter-platform"
SCRATCH=${GM_SCRATCH:-${TMPDIR:-/tmp}/gm-ship}
mkdir -p "$SCRATCH"
NINJA_DIR=${NINJA_DIR:-/config/tmp/ninja-venv/bin}
[ -x "$NINJA_DIR/ninja" ] && PATH="$NINJA_DIR:$PATH"
export PATH
command -v ninja >/dev/null || { echo "ship: ninja is not on PATH; set NINJA_DIR to the directory that holds it"; exit 1; }
CCACHE_BIN=${CCACHE_BIN:-$(command -v ccache 2>/dev/null || true)}
[ -x "$CCACHE_BIN" ] || CCACHE_BIN=/workspace/tmp/gm/ccache-bin/ccache
[ -x "$CCACHE_BIN" ] || { echo "ship: no ccache on PATH and none at /workspace/tmp/gm/ccache-bin/ccache; set CCACHE_BIN; nothing ran"; exit 1; }
if [ -z "${CCACHE_DIR:-}" ]; then CCACHE_DIR=/workspace/tmp/gm/ccache; [ -d /workspace/tmp/gm ] || CCACHE_DIR="${XDG_CACHE_HOME:-$HOME/.cache}/gm-ship-ccache"; mkdir -p "$CCACHE_DIR"; fi
export GM_SHIP_CCACHE="$CCACHE_BIN" CCACHE_DIR CCACHE_MAXSIZE=${CCACHE_MAXSIZE:-6G}
[ -d "$CCACHE_DIR" ] || { echo "ship: the compiler cache directory $CCACHE_DIR is missing; nothing ran"; exit 1; }
[ -n "$1" ] && tail --pid="$1" -f /dev/null
TREE=$(git rev-parse --short HEAD)
KEY=$(git rev-parse HEAD:native):$(git rev-parse HEAD:defaults)
PASS_KEY=$(sed -n 3p build/release/phase-b.pass 2>/dev/null)
SHARDS_KEYED=1
for shard in 1 2 3 4 5 6 7 8; do [ "$(sed -n 3p "$BUILD/phase-b-shard-$shard-of-8.pass" 2>/dev/null)" = "$KEY" ] || SHARDS_KEYED=0; done
EDGEJS_KEY=$(sh tools/edgejs/key.sh)
EDGEJS_KEYED=${SHARED_EDGEJS_DIR:-/workspace/tmp/edge/$EDGEJS_KEY}
sh tools/edgejs/populate.sh /workspace/tmp/gm/edgejs "$EDGEJS_KEYED" >/dev/null 2>&1 || true
EDGEJS_TREE=$PWD/build/release/edgejs
[ -d "$EDGEJS_TREE/src" ] && [ -f "$EDGEJS_TREE/build/libedge_cli.a" ] || EDGEJS_TREE=$EDGEJS_KEYED
[ -d "$EDGEJS_TREE/src" ] && [ -f "$EDGEJS_TREE/build/libedge_cli.a" ] || EDGEJS_TREE=/workspace/tmp/gm/edgejs
[ -d "$EDGEJS_TREE/src" ] && [ -f "$EDGEJS_TREE/build/libedge_cli.a" ] || EDGEJS_TREE=
echo "ship: edge.js tree ${EDGEJS_TREE:-none} (key $EDGEJS_KEY)"
export TMPDIR=$SCRATCH GMNEW_EDGEJS_DIR=${GMNEW_EDGEJS_DIR:-$EDGEJS_TREE}
part() {
  label=$1; shift
  began=$(date +%s)
  node "$GATE" run "$label" -- "$@" > "$SCRATCH/$label-$TREE.result" 2>&1
  code=$?
  echo "SHIP_PART $label exit=$code seconds=$(( $(date +%s) - began )) mem_available_mb=$(awk '/MemAvailable/{print int($2/1024)}' /proc/meminfo)"
  if [ "$code" != 0 ]; then
    echo "SHIP_PART $label output follows ($SCRATCH/$label-$TREE.result)"
    cat "$SCRATCH/$label-$TREE.result" 2>/dev/null
    exit "$code"
  fi
}
if [ "$PASS_KEY" = "$KEY" ] && [ "$SHARDS_KEYED" = 1 ]; then
  echo "ship: build key $KEY already has a green pass; the binary build and the checks are skipped"
  GM_SHIP_SHARD_DIR="$BUILD" GATE_TREE=$TREE GM_PHASE_B_ELSEWHERE="$TIMING" GM_PHASE_B_ONLY="$COPY" part gm-ship "$BUILD/native/components/tool/gm-tool" ship --push || exit 1
  echo SHIP_PARTS_DONE 0
  exit 0
fi
if [ -n "$GM_SHIP_CCACHE" ]; then
  export CCACHE_BASEDIR="$PWD" CCACHE_NOHASHDIR=1
  CCACHE_ARGS="-DCMAKE_C_COMPILER_LAUNCHER=$GM_SHIP_CCACHE -DCMAKE_CXX_COMPILER_LAUNCHER=$GM_SHIP_CCACHE"
fi
GATE_TREE=$TREE-build part gm-ship-build sh -c "cmake --preset release -B $BUILD -DGMNEW_VERSION=$TREE-1 -DGMNEW_EDGEJS_DIR=$GMNEW_EDGEJS_DIR $CCACHE_ARGS && cmake --build $BUILD -j${GM_BUILD_JOBS:-8}"
PW_SOURCE=$(readlink -f "$HOME/.gmnew/pw" 2>/dev/null)
[ -d "$PW_SOURCE/.git" ] || PW_SOURCE=/workspace/tools/gm/.gmnew/pw
GATE_TREE=$TREE-timing GATE_EXCLUSIVE=1 part gm-ship-timing bash -o pipefail -c "HOME=$SCRATCH/ship-timing-home GMNEW_PLAYWRITER_SOURCE=$PW_SOURCE $BUILD/native/components/host/gm install --local $BUILD --source . 2>&1 | tee $SCRATCH/ship-timing-install.log || exit 1; HOME=$SCRATCH/ship-timing-home GMNEW_AUTO_UPDATE=0 $BUILD/native/components/tool/gm-tool check $BUILD/native/components/host/gm $TIMING"
parts_failed=0
(GATE_TREE=$TREE-asan part gm-ship-asan sh -c "cmake --build build/asan --target gm gm-core gm_skills -j2 && env -u LD_PRELOAD GMNEW_ASAN_PROBE=1 GM_CHECK_DEADLINE_S=1800 $BUILD/native/components/tool/gm-tool check build/asan/native/components/host/gm $ASAN") || { echo "SHIP_PART gm-ship-asan failed"; parts_failed=1; }
for shard in 1 2 3 4 5 6 7 8; do
  (GM_CHECK_JOBS=${GM_CHECK_JOBS:-$(nproc)} GATE_TREE=$TREE-shard$shard GM_PHASE_B_SHARD=$shard/8 GM_PHASE_B_PLAN="$PWD/tools/phase-b/shard-plan.txt" GM_PHASE_B_ELSEWHERE="$TIMING $COPY $ASAN $PLATFORM $HOSTED" part gm-ship-$shard "$BUILD/native/components/tool/gm-tool" phase-b "$BUILD") || { echo "SHIP_PART gm-ship-$shard failed"; parts_failed=1; }
done
[ "$parts_failed" = 0 ] || exit 1
for shard in 1 2 3 4 5 6 7 8; do
  [ "$(sed -n 3p "$BUILD/phase-b-shard-$shard-of-8.pass" 2>/dev/null)" = "$KEY" ] || { echo "SHIP_PART shard $shard does not name build key $KEY"; exit 1; }
done
push_step() {
  for n in 1 2 3 4 5; do
    GM_SHIP_SHARD_DIR="$BUILD" GATE_TREE=$TREE GM_PHASE_B_ELSEWHERE="$TIMING" GM_PHASE_B_ONLY="$COPY" part gm-ship "$BUILD/native/components/tool/gm-tool" ship --push && return 0
    grep -q "could not be fetched" "$SCRATCH/gm-ship-$TREE.result" 2>/dev/null || return 1
    echo "ship: push step retry $n after a fetch failure; the parts stay passed"
    sleep $((n * 30))
  done
  return 1
}
if [ "${SHIP_ONLY_PUSH:-0}" = 1 ]; then
  push_step || exit 1
  echo SHIP_PUSH_DONE 0
  exit 0
fi
push_step
echo SHIP_PARTS_DONE 0
