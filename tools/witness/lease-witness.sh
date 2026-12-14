#!/bin/sh
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
gm=$root/build/rel-edge/native/components/host/gm
work=$(mktemp -d "${TMPDIR:-/data/workspace/tmp}/gm-lease-witness.XXXXXX")
home="$work/home"
ws="$work/ws"
mkdir -p "$home" "$ws" "$work/run"
status=0
serve=""

started_pids() {
  cat "$work/out.txt" "$work/err.txt" 2>/dev/null | grep -o 'gate pid [0-9]*\|browser running pid [0-9]*\|browser pid [0-9]*' | grep -o '[0-9]*$' | sort -u
  printf '%s\n' "$serve"
}

cleanup() {
  pids=$(started_pids)
  for pid in $pids; do
    [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null && kill -TERM "$pid" 2>/dev/null
  done
  sleep 3
  for pid in $pids; do
    [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null && kill -KILL "$pid" 2>/dev/null
  done
  sleep 1
  alive=""
  for pid in $pids; do
    [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null && alive="$alive $pid"
  done
  if [ -n "$alive" ]; then echo "lease-witness: processes it started are still alive:$alive" >&2; status=1; fi
  if [ "$status" -eq 0 ]; then rm -rf "$work"; else echo "lease-witness: kept $work for inspection" >&2; fi
}
trap 'cleanup; exit $status' EXIT INT TERM

python3 - "$work" <<'PY'
import json, sys
work = sys.argv[1]
skill = {"jsonrpc": "2.0", "id": 4, "method": "tools/call", "params": {"name": "run_code", "arguments": {"body": "await gm.read_file({ path: 'skill://gm/SKILL.md' });"}}}
open_body = "await gm.read_file({ path: 'skill://gm/SKILL.md' }); const open = await gm.playwriter_execute({ code: \"state.p = await context.newPage(); await state.p.goto('data:text/html,<title>lease-witness</title>'); return 'opened';\" }); const gap = await gm.run_shell({ command: 'sleep 180', timeoutMs: 300000 }); const after = await gm.playwriter_execute({ code: 'return await state.p.title();' }); return { open: open.output, gapExit: gap.output.exitCode, after: after.output };"
lines1 = [
  {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "std", "version": "0"}}},
  {"jsonrpc": "2.0", "method": "notifications/initialized"},
  {"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": "next_context", "arguments": {}}},
  {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "run_code", "arguments": {"body": open_body}}},
]
lines2 = [
  {"jsonrpc": "2.0", "id": 5, "method": "tools/call", "params": {"name": "run_code", "arguments": {"body": "await gm.read_file({ path: 'skill://gm/SKILL.md' }); return await gm.job_status({ job: 'body-7', waitMs: 90000 });"}}},
]
open(work + "/in1.txt", "w").write("\n".join(json.dumps(l) for l in lines1) + "\n")
open(work + "/in2.txt", "w").write("\n".join(json.dumps(l) for l in lines2) + "\n")
PY

export HOME="$home" TMPDIR="$work"
export PLAYWRITER_CHROMIUM_ARGS='["--headless=new","--no-sandbox","--enable-unsafe-webgpu"]'
export PLAYWRITER_BROWSER_PATH="${PLAYWRITER_BROWSER_PATH:-/data/cache/bin/chromium}"

HOME="$home" GMNEW_AUTO_UPDATE=0 "$gm" install --local "$root/build/rel-edge" --source "$root" > "$work/install.txt" 2>&1 || { echo "lease-witness: install failed; see $work/install.txt" >&2; status=1; exit 1; }
( cat "$work/in1.txt"; sleep 240; cat "$work/in2.txt"; sleep 100 ) | "$gm" serve --workspace "$ws" --run-dir "$work/run" > "$work/out.txt" 2> "$work/err.txt" &
serve=$!
wait "$serve" 2>/dev/null

if grep -q 'after.*lease-witness' "$work/out.txt"; then
  echo "lease-witness: the page survived the gap"
else
  echo "lease-witness: the page did not survive the gap" >&2
  status=1
fi
