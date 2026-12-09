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
