#!/bin/sh
# Restores what a sandbox restart can wipe under /config: gm's install under
# $HOME/.gmnew (the gm MCP server runs from it), the playwriter launcher in it,
# and the Chromium wrapper that PLAYWRITER_BROWSER_PATH names.
# /config can be wiped by a sandbox restart; run this again after any restart.
# Usage: tools/restore-config.sh   (from the checkout; needs a built tree)
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
build=${GM_BUILD:-$root/build/rel-edge}
host=$build/native/components/host
home=${HOME:-/config}
chrome_home=${CHROME_HOME:-/workspace/tmp/gm/chrome-home}
if [ ! -x "$host/gm" ]; then
  echo "restore-config: no built gm at $host/gm; build first: cmake --preset release -B $build && cmake --build $build" >&2
  exit 1
fi
if [ -z "${GMNEW_PLAYWRITER_SOURCE:-}" ] && [ -d /workspace/pw/.git ]; then
  GMNEW_PLAYWRITER_SOURCE=/workspace/pw
  export GMNEW_PLAYWRITER_SOURCE
fi
GMNEW_AUTO_UPDATE=0 "$host/gm" install --local "$build" --source "$root" > "${TMPDIR:-/tmp}/restore-config-install.log" 2>&1 || {
  echo "restore-config: gm install failed; see ${TMPDIR:-/tmp}/restore-config-install.log" >&2
  exit 1
}
echo "restore-config: gm installed: $("$home/.gmnew/current/gm" --version 2>/dev/null | head -1)"
mkdir -p "$home/.local/bin" "$chrome_home"
cat > "$home/.local/bin/chrome" <<EOF
#!/bin/bash
# Chromium needs a writable home for its crash reporter. The playwriter scan finds a browser by argv[0], so the browser runs as chromium. /config can be wiped by a sandbox restart; tools/restore-config.sh rewrites this file.
HOME=$chrome_home
export HOME
mkdir -p "\$HOME"
target=/usr/lib/chromium/chromium.real.orig
[ -x "\$target" ] || target=/usr/lib/chromium/chromium.real
exec -a chromium "\$target" \$(cat /data/cache/bin/browser-hwaccel-flags 2>/dev/null) "\$@"
EOF
chmod +x "$home/.local/bin/chrome"
port=${RESTORE_CHROME_PORT:-9470}
profile=$(mktemp -d "${TMPDIR:-/tmp}/restore-chrome.XXXXXX")
"$home/.local/bin/chrome" --headless=new --no-sandbox --disable-gpu --remote-debugging-port=$port --user-data-dir="$profile" --no-first-run about:blank > "$profile/chrome.log" 2>&1 &
chrome_pid=$!
answered=no
i=0
while [ $i -lt 30 ]; do
  if curl -s "http://127.0.0.1:$port/json/version" > "$profile/version.json" 2>/dev/null && grep -q Browser "$profile/version.json"; then answered=yes; break; fi
  i=$((i + 1)); sleep 1
done
page=no
if [ "$answered" = yes ] && curl -s -X PUT "http://127.0.0.1:$port/json/new?about:blank" | grep -q '"id"'; then page=yes; fi
kill $chrome_pid 2>/dev/null || true
wait $chrome_pid 2>/dev/null || true
echo "restore-config: chrome devtools=$answered page=$page at $home/.local/bin/chrome"
if [ "$answered" != yes ] || [ "$page" != yes ]; then
  echo "restore-config: Chrome did not open a page; see $profile/chrome.log" >&2
  exit 1
fi
sleep 2
rm -rf "$profile" 2>/dev/null || true
echo "restore-config: done"
