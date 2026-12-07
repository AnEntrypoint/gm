#!/bin/sh
# Restores what a sandbox restart can wipe under /config. The real files live under
# $GM_STATE (default /workspace/tools/gm, which survives restarts): gm install (.gmnew)
# and the Chromium wrapper (bin/chrome). /config/.gmnew and /config/.local/bin/chrome
# are links to them, so the paths gm MCP entry and PLAYWRITER_BROWSER_PATH name keep working.
# Run it again after any restart. Usage: tools/restore-config.sh (from the checkout).
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
build=${GM_BUILD:-$root/build/rel-edge}
host=$build/native/components/host
home=${HOME:-/config}
state=${GM_STATE:-/workspace/tools/gm}
chrome_home=${CHROME_HOME:-$state/chrome-home}
if [ ! -x "$host/gm" ]; then
  echo "restore-config: no built gm at $host/gm; build first: cmake --preset release -B $build && cmake --build $build" >&2
  exit 1
fi
mkdir -p "$state/bin" "$chrome_home" "$home/.local/bin"
if [ -d "$home/.gmnew" ] && [ ! -L "$home/.gmnew" ]; then
  if [ -e "$state/.gmnew" ]; then
    echo "restore-config: $home/.gmnew is a real directory and $state/.gmnew exists too; move one aside, then run again" >&2
    exit 1
  fi
  mv "$home/.gmnew" "$state/.gmnew"
  echo "restore-config: moved $home/.gmnew to $state/.gmnew"
fi
if [ -z "${GMNEW_PLAYWRITER_SOURCE:-}" ] && [ -d /workspace/pw/.git ]; then
  GMNEW_PLAYWRITER_SOURCE=/workspace/pw
  export GMNEW_PLAYWRITER_SOURCE
fi
log="${TMPDIR:-/tmp}/restore-config-install.log"
HOME="$state" GMNEW_AUTO_UPDATE=0 "$host/gm" install --local "$build" --source "$root" > "$log" 2>&1 || {
  echo "restore-config: gm install failed; see $log" >&2
  exit 1
}
ln -sfn "$state/.gmnew" "$home/.gmnew"
if command -v python3 >/dev/null 2>&1; then
python3 - "$home/.claude.json" "$home/.gmnew/bin/gm" <<'PY' || echo "restore-config: could not check $home/.claude.json"
import json, os, sys
path, want = sys.argv[1], sys.argv[2]
if not os.path.exists(path):
    print("restore-config: no " + path + "; mcpServers.gm is not repaired")
    sys.exit(0)
target = os.path.realpath(path)
with open(target) as f:
    data = json.load(f)
servers = data.get("mcpServers") or {}
gm = servers.get("gm")
if not isinstance(gm, dict):
    print("restore-config: " + path + " has no mcpServers.gm; add one with command " + want + " and args [\"serve\"]")
    sys.exit(0)
cmd = gm.get("command", "")
if isinstance(cmd, str) and os.path.exists(cmd) and os.path.realpath(cmd) == os.path.realpath(want) and gm.get("args") == ["serve"]:
    print("restore-config: mcpServers.gm already runs " + want)
    sys.exit(0)
print("restore-config: mcpServers.gm ran " + repr(cmd) + "; repointing it at " + want + " serve")
gm["command"] = want
gm["args"] = ["serve"]
servers["gm"] = gm
data["mcpServers"] = servers
tmp = target + ".restore-tmp"
with open(tmp, "w") as f:
    json.dump(data, f, indent=2, ensure_ascii=False)
    f.write("\n")
os.replace(tmp, target)
PY
else
  echo "restore-config: python3 is missing, so mcpServers.gm was not checked"
fi
echo "restore-config: gm installed: $("$home/.gmnew/current/gm" --version 2>/dev/null | head -1)"
cat > "$state/bin/chrome" <<EOF
#!/bin/bash
# Chromium needs a writable home for its crash reporter. The playwriter scan finds a browser by argv[0], so the browser runs as chromium. tools/restore-config.sh rewrites this file.
HOME=$chrome_home
export HOME
mkdir -p "\$HOME"
target=/usr/lib/chromium/chromium.elf
[ -x "\$target" ] || target=/usr/lib/chromium/chromium.real.orig
[ -x "\$target" ] || target=/usr/lib/chromium/chromium.real
exec -a chromium "\$target" $(cat /data/cache/bin/browser-hwaccel-flags 2>/dev/null) "\$@"
EOF
chmod +x "$state/bin/chrome"
ln -sfn "$state/bin/chrome" "$home/.local/bin/chrome"
port=${RESTORE_CHROME_PORT:-9470}
profile=$(mktemp -d "${TMPDIR:-/tmp}/restore-chrome.XXXXXX")
"$home/.local/bin/chrome" --headless=new --no-sandbox --disable-gpu --remote-debugging-port=$port --user-data-dir="$profile" --no-first-run > "$profile/chrome.log" 2>&1 &
chrome_pid=$!
answered=no
i=0
while [ $i -lt 30 ]; do
  if curl -s "http://127.0.0.1:$port/json/version" > "$profile/version.json" 2>/dev/null && grep -q Browser "$profile/version.json"; then answered=yes; break; fi
  i=$((i + 1)); sleep 1
done
page=no
if [ "$answered" = yes ] && curl -s "http://127.0.0.1:$port/json/list" | grep -q '"type": *"page"'; then page=yes; fi
kill $chrome_pid 2>/dev/null || true
wait $chrome_pid 2>/dev/null || true
echo "restore-config: chrome devtools=$answered page=$page at $home/.local/bin/chrome -> $state/bin/chrome"
if [ "$answered" != yes ] || [ "$page" != yes ]; then
  echo "restore-config: Chrome did not open a page; see $profile/chrome.log" >&2
  exit 1
fi
sleep 2
rm -rf "$profile" 2>/dev/null || true
echo "restore-config: done"
