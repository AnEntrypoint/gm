# gm

A single-worker long-horizon loop: one worker, one append-only log, governance rules re-read at every step. Design: `DESIGN.md`.

Status: the MCP server, the skill, the CLI wrapper, the measurement tools, and the search, wiki, review and call-site tools are built and witnessed. The live comparison with gm is closed, with its results in DESIGN.md.

Install the latest release, once per machine, on Linux, macOS or Windows (x64 or arm64). Download `gmnew-<target>.tar.gz` (`.zip` on Windows) for your target from the release manifest, extract it, and install from the extracted directory. The install verifies nothing itself beyond the archive's unpacking, so check the archive's sha256 against `manifest.json` first. The install copies the binaries, skills, leaves and defaults into `~/.gmnew/current` (or `%USERPROFILE%\.gmnew\current`), keeps the previous build, and prints the gm MCP server entry for your MCP client. It writes no harness settings file:

    tar -xzf gmnew-<target>.tar.gz
    ./gmnew-<target>/gm install --local ./gmnew-<target>

The install also places playwriter (AnEntrypoint/pw) under `~/.gmnew/pw` at the commit pinned in `native/include/gm/playwriter_pin.hpp`: it clones the repository, applies gm's patches, and runs `npm ci` and patch-package. So the install needs git, Node 22 or later, npm and network access to GitHub, and it fails when that step fails. The worker starts playwriter itself from the default entry in `defaults/mcp.json`, so nothing registers playwriter with your MCP client. In a Linux container where Chromium's sandbox is blocked, see the playwriter entry below.

To give the worker an MCP server config of your own, add `--mcp-config <path>`. On Windows, unzip the `.zip` and run `gm.exe install --local <dir>` the same way. A second install of the same build rewrites nothing and keeps the running processes.

To build from a checkout (CMake, Ninja, Python 3 and git; the build needs no Node and no npm, but the install step does), run `cmake --preset release && cmake --build build/release`. The first configure fetches the pinned edge.js sources (tools/edgejs/pins.json, each commit checked by sha256) and the build compiles them, about 2,000 steps and 1.3 GiB of memory; pass `-DGMNEW_EDGEJS_DIR=<dir>` to link a tree you already built (src and build inside it). run_code runs on edge.js, so the MSVC build, which has none, answers that run_code is unavailable. Then install the build with `build/release/native/components/host/gm install --local build/release --source .`. The commit gate, Phase B and shipping are `build/release/native/components/tool/gm-tool gate`, `... phase-b` and `... ship`.

Each build is versioned as `gmnew-<version>-<target>.tar.gz` (`.zip` on Windows), and the manifest is uploaded last, so an install never mixes two builds. The last three builds stay on `latest`. A push publishes every target that built; a target that failed keeps the build it had, and the run summary names it.

Windows x64 and arm64 build and test jobs pass in CI, and the release publishes their `.zip` assets. Their install is the same `gm install --local` command, which has not been run on a Windows machine here.

The entry is printed by the binary: `<path-to-gm> install [--mcp-config <file>]`. It prints `{"mcpServers":{"gm":{"command":"<path-to-gm>","args":["serve"]}}}`, with `--mcp-config <file>` appended to args when given, and you add it to your MCP client's configuration yourself. Every install and uninstall lists the files it touched under `~/.gmnew`; the install touches no file outside that directory. `gm uninstall` changes nothing; remove the `mcpServers.gm` entry from your client's configuration. Any flag other than the ones listed is an error and nothing is written.

Installs made earlier with add-mcp registered `node <checkout>/tools/relay.mjs` (the Node host). Remove that entry from your client's configuration and add the entry that install prints.

Linux container with Claude Code: `bash tools/setup-claude-code.sh`, as root, does the whole setup in one idempotent run. It downloads the `latest` archive for the machine (x64-linux or arm64-linux), checks its sha256 against `manifest.json`, and runs `gm install --local` (which also places playwriter); it builds from source only when the release cannot be fetched or has no asset for the machine. It then writes the `/usr/bin/chromium` wrapper that adds `--no-sandbox` (when `/opt/pw-browsers` holds a Chromium and `/usr/bin/chromium` does not exist), links `/usr/local/bin/gm`, links `/config/.gmnew` to `~/.gmnew` so the `.mcp.json` of this checkout resolves, and registers gm with Claude Code by `claude mcp add --scope user gm -- ~/.gmnew/current/gm serve`. `gm install` itself still writes no harness settings file, and the script leaves Claude Code's permissions alone; the optional deny list is under Tool permissions. To make it the setup script of a cloud environment, paste its contents.

Auto-update: the server checks the `latest` release at start and then every 15 minutes. Each check is a conditional request for the manifest (`If-None-Match`), so an unchanged release costs one small response, and a build is downloaded only when its target's archive has changed. Set `GMNEW_AUTO_UPDATE=0` to turn that off. Development builds never update.

The served tools are listed in `DESIGN.md`, Decisions. `search` and `wiki_search` rank by BM25 in process, over the tracked files and the wiki pages. `callers` and `impact` parse JavaScript and TypeScript with tree-sitter (vendored under `native/third_party/tree-sitter/`). `wiki_write` and the three `review_*` tools write to the run log and the wiki.

## The worker: an MCP server

gm runs as a stdio MCP server, and the agent session is the model.

The default surface serves three tools: `next_context`, `run_code` and `finish` (with an optional `gaps` array, logged in the end event, and `stopBackground`, which kills a background run that is still running). Every other verb is a function on `gm` inside `run_code`, for example `await gm.read_file({ path: 'a.txt' })`, and `--surface tools` serves each verb as a tool. The verbs are `read_file`, `write_file`, `edit_file`, `stat_file`, `list_dir`, `run_shell`, `job_start`, `job_status`, `job_stop` and `query_log` (`list_dir` pages with `prefix`, `offset` and `limit`, and replies with `total` and `next`); the search tools `search` (BM25 over the lines of tracked files) and `grep` (literal, regex or whole word); the git tools `git_status`, `git_state`, `git_add`, `git_rm`, `git_commit`, `git_push`, `git_log`, `git_diff`, `git_show`, `git_fetch`, `git_pull`, `git_checkout`, `git_branch` (`git_push({ gate: '<command>' })` runs the command in the repository first and pushes main only when it exits 0, with no tracked change uncommitted before or after it); `ci_status` (through the gh CLI, every page of runs, from origin's host); `fetch` (an HTTP GET of an http, https or data URL through curl, at most 30 redirects and a 16 MiB body; `saveTo` writes the raw body, binary or larger, to a file); and the row tools `prd_add`, `prd_list`, `prd_park`, `prd_reopen`, `prd_resolve`, `prd_delete`, `unknown_add`, `unknown_list`, `unknown_resolve`. Rows are files under `work/rows/`. `prd_resolve({ id, witness, push: true })` closes a row whose work is already on origin: it writes `closes/<id>.txt`, removes the row file, commits the close and pushes it by full sha to origin/main. In place, `prd_resolve({ id, event, commit })` keeps the row as resolved, with a seq of the run log and a commit that exists in the repository. `prd_reopen` moves a parked row back to open and does not reopen a resolved one. `callers` and `impact` parse JavaScript and TypeScript with tree-sitter (vendored under `native/third_party/tree-sitter/`); `wiki_search` ranks the wiki pages; `wiki_write`, `review_packet`, `review_record` and `review_join` write to the run log and the wiki (DESIGN.md). Each `next_context` call is one step. After `finish`, the first `next_context` opens a successor run that inherits the ended run's task, so a different task on that call needs `owner: true`; `next_context({ task: '<new task>', owner: true })` opens the successor and sets its task in one call. Protocol 2026-07-28 is offered only with `--protocol-2026-07-28 on` on the serve entry; it is off by default, and a client that asks for it otherwise gets 2025-11-25. A call starts at once while one of `--max-inflight` slots (default 8) is free. Calls that touch one file, with a write among them, wait in order, and a shell runs alone. The server answers each request by its id, so a session's parallel calls overlap, and the log shows `inFlight`. On the code surface, `run_code` runs a body; one still running after its budget (180 seconds by default, `timeoutMs` at most 300000) becomes a background run, which `job_status` watches. Its kill, its lifetime and its restart are in DESIGN.md, Background budget.

Both skills are served as MCP skills under SEP-2640 (the `io.modelcontextprotocol/skills` extension): `skill://gm/SKILL.md` from `skills/gm/SKILL.md`, which holds the loop prose and the seven rules of a run, word for word, and `skill://gm-continue/SKILL.md` from `skills/gm-continue/SKILL.md`. The methods skills/list and skills/get answer for both, and each file of a skill is a resource with its sha256 digest and size. Both are also MCP prompts, which `prompts/list` answers: the gm skill is the prompt `gm`, invoked as mcp__gm__gm (an expected name, not witnessed) and takes the run's task, and gm-continue is the prompt `gm-continue`, invoked as mcp__gm__gm-continue (an expected name, not witnessed) and takes none. The route to each is its resource, read with ReadMcpResourceTool (server gm). Do not call gm or gm-continue with the Skill tool; it is not listed there. Both are also resources, skill://gm/SKILL.md and skill://gm-continue/SKILL.md, as above. A prompt's text is its skill's body (gm adds the task), so a host gets either skill from the server, and no user-level copy of either skill is needed. The gate checks the rules in the gm skill against the server's text (`MCP_RULES` in `src/prompt.mjs`), and it checks each served skill's frontmatter.

The first tool call of a connection is a read of `skill://gm/SKILL.md` (`resources/read`, or ReadMcpResourceTool with server gm). Until that read has happened, `run_code` answers with a refusal that names the reads that clear the gate (resources/read, ReadMcpResourceTool with server gm, or the gm prompt), and the read sets the flag only on the connection it arrives on; `prompts/get` gm also sets it. The refusal also names the skill's path on disk as a pointer to the rules: a host's own file tool can open it, but that file read does not clear the gate. The flag lives in the worker process. The relay (native, `replay_handshake`) and core (`replaySkillRead`) replay the host's read to a restarted worker, after the handshake, so a restart keeps the gate open.

The gm skill also serves `skills/gm/WORKFLOWS.md` as `skill://gm/WORKFLOWS.md`, read on demand with `gm.read_file({ path: 'skill://gm/WORKFLOWS.md' })`. It holds the workflow-graph discipline (the work order, pipeline over barrier, adversarial verify, loop until dry, no silent caps, budget guard, witness counts and the stepsLeft hand-off); SKILL.md points to it, so the seven rules and the connect-time instructions stay unchanged.

## Other MCP servers in run_code

The worker is also an MCP client. It starts the MCP servers that its config names, and adds each of their tools to `gm` inside `run_code` as `gm.<server>_<tool>(args)`, beside the native verbs. `gm.verbs()` and run_code's description list them. run_code's description also names `gm.try(fn)`, which wraps a call that may throw and returns its value or `{ ok: false, error }` as data. The config is three files in the `mcpServers` shape of `.mcp.json`, read in this order. A later entry with the same name replaces the earlier one whole:

1. `defaults/mcp.json` in the checkout. It is required, and a missing file is logged as an `mcp-config` problem. It starts playwriter as `node ${HOME}/.gmnew/pw/bin/playwriter-project`, the launcher of the playwriter install that `gm install` places at the pinned commit, with `PLAYWRITER_TELEMETRY=0` in its environment, which turns off playwriter's anonymous usage stats, and with `"ignore": [".playwriter/"]`. Each server starts with `PLAYWRITER_PROJECT_DIR` set to the run's workspace unless its entry sets that variable, so each project root gets its own playwriter gate, Chrome and profile at `<root>/.playwriter/browser-profile`. The `pw` package declares `engines` `node >=22`; the install does not check the Node version. A failed start gives its reason in the stderr of the `mcp-server` failed event.
2. `.gm/mcp.json` in the workspace, if it exists.
3. The file that `--mcp-config <file>` names, if given. It is required.

A layer that sets `"disabled": true` for a name removes that server, so `{"mcpServers":{"playwriter":{"disabled":true}}}` in the workspace file turns playwriter off. An entry looks like this:

    {"mcpServers":{"files":{"command":"npx","args":["-y","<an MCP server package>","/abs/dir"],"env":{"TOKEN":"${MY_TOKEN}"},"timeoutMs":60000}}}

A Linux container where Chromium's sandbox is blocked makes the browser refuse to start, with `no usable sandbox`. The default entry does not set `PLAYWRITER_NO_SANDBOX`, because that turns off Chromium's sandbox on every machine that runs the default. On the Ubuntu container this work runs in, `/usr/bin/chromium` is a wrapper that adds `--no-sandbox`, so the default starts there without the flag. Where Chromium is not wrapped that way, set it in a layer, restating the whole playwriter entry:

    {"mcpServers":{"playwriter":{"command":"node","args":["${HOME}/.gmnew/pw/bin/playwriter-project"],"env":{"PLAYWRITER_TELEMETRY":"0","PLAYWRITER_NO_SANDBOX":"1"},"envDefaults":{"PLAYWRITER_BROWSER_PATH":"/usr/bin/chromium","PLAYWRITER_CHROMIUM_ARGS":"[\"--enable-unsafe-webgpu\",\"--enable-features=Vulkan\"]"},"ignore":[".playwriter/"],"deny":["reset"],"lazy":true,"releaseAtRunEnd":false,"timeoutMs":300000,"startupTimeoutMs":600000}}}

Setup registers only gm with the host, so the worker is the only thing that starts playwriter.

The project browser follows its clients: it stays up while a client holds a lease or a page is open, and stops after its idle time once nothing holds it. The default entry sets no `PLAYWRITER_IDLE_MS`, so the launcher's own rule applies; a project that wants a longer or shorter idle time sets `PLAYWRITER_IDLE_MS` in its own `env`. A project that wants another time sets `PLAYWRITER_IDLE_MS` there. A layer that restates the whole playwriter entry replaces the defaults, so it sets `PLAYWRITER_IDLE_MS` itself. The gate reads the value once when it starts, so a gate that is already running keeps its earlier time until it stops. `playwriter-project start` holds the browser for the same time after it reports ready.

- `ignore` lists gitignore lines for the workspace's `.gitignore`. When the server connects in a git repository (a `.git` file or directory exists in the workspace), each line the file does not already hold is appended, and the file is created when it is missing. Existing lines and their line endings are kept, and no line is removed. Each change is logged as a `gitignore` event with the lines added, and a connect with nothing to add logs nothing. A workspace that is not a git repository gets one `gitignore` event with state `skipped`, and no file is written. Each line must be relative, with no `..` segment, and a leading slash makes a line absolute, so an anchored pattern is written without it. A bad `ignore` fails that server only, with its problem in the log.
- Only stdio servers run, from `command`, `args`, `env` and `cwd`; a relative `cwd` is taken from the workspace. A server with a `url` is not supported yet. A `${NAME}` in a value takes the environment variable NAME, and a missing variable stops that server from starting, with the reason in the log. On Windows, a command of `npx` or `npm` starts through `cmd.exe`. `disabled: true` keeps an entry without starting it, and in a later layer it removes the server.
- `deny` lists tool names of that server that are not registered as verbs. `defaults/mcp.json` denies the `reset` tool of playwriter, so `playwriter_reset` is not registered. That tool recreates the browser connection and resets the context that every worker shares.
- The servers start with the worker, in parallel, and tools/list and run_code wait for them, each for at most `startupTimeoutMs` (default 30000, or 600000 when the command is `npx` or `npm`, because a first npx install of a git package took 174 s and 458 s on the measured host). A server that exits before it answers `initialize` is started again, up to three attempts in all, and a server that does not start fails with every attempt's cause, its startup budget and the tail of its stderr, all logged as `mcp-server` and returned to the caller; the others still run. A server that exits later is started again by its next call. A server that stays down after its startup is retried in the background, the delay doubling from 2 s to a 60 s cap. A server whose command cannot be started at all (a path that does not exist, for example) is tried three times in all and then stays down until gm restarts, with its reason in its health row and its `down` replies.
- A call is an `action` and a `code-call` in the log, with its arguments and output. A call that runs past `timeoutMs` (default 60000) fails with that message, and the server is sent `notifications/cancelled`. A numeric `timeout` argument in milliseconds raises that one call's deadline to it plus 5000 ms when that is longer.
- A tool whose verb name is a native verb is skipped and logged as `mcp-tool-skipped`. The other MCP tools are on the code surface only, not on `--surface tools`.
- A worker started as an MCP server starts its own servers only to a depth of two (`GMNEW_MCP_DEPTH`), so a config that names gm itself stops after two levels.
- The servers are stopped when the worker exits. Their state lives in the servers, so a restart of the worker starts them again with a fresh state.

## Paths and limits

- Paths given to `read_file`, `write_file`, `edit_file`, `stat_file` and `list_dir` (and the spec and references of `review_packet`) may point inside or outside the workspace. A relative path is taken from the workspace, and an outside path should be absolute. A `..` segment and a symlink that leads outside are followed, not refused. `search` and `grep` cover the workspace's git-tracked text files, and `query_log` reads the run's log; neither takes a path outside. The git tools and the row files stay inside the workspace. Writes that touch one file run in order, including through a symlink alias or a hard link. A `run_code` body takes the same paths, for its file verbs and for the literal `require()` and `import()` specifiers it loads.
- `run_shell` is not confined. A shell command can hard-link a file from outside the workspace, and a path check does not see that.
- A background job and a foreground shell run in their own process group. A job kill (`job_stop`), a cancel of a foreground shell, a foreground timeout, the end of a run and an interrupt all end the group. A worker restart does not end a job: the job's shell writes its exit code to `jobs/<name>.exit`, and the new worker adopts a job whose process is still alive, with its remaining timeout, and settles a job that exited while no worker ran. Background bodies are still stopped at a restart.
- The server speaks the five protocol versions the MCP SDK accepts: 2025-11-25, 2025-06-18, 2025-03-26, 2024-11-05 and 2024-10-07. `initialize` echoes the version the client asks for when it is one of these, and any other version is answered with 2025-11-25. `server/discover` lists 2025-11-25 and 2025-06-18. Each tools/call result carries the run id in `_meta` under `com.anentrypoint.gmnew/run`, and the `traceparent`, `tracestate` and `baggage` of a call's `_meta` are copied into its action event.
- A `notifications/cancelled` for a `run_shell` call kills its process group, and that call gets no answer. A cancel of any other call is logged as `cancel-ignored`, and the call runs on. A `run_shell` call whose `_meta` has a `progressToken` gets `notifications/progress` every 5 seconds, with the elapsed seconds.
- The repository is pushed publicly to `AnEntrypoint/gm`.

## Tool permissions

Every gm capability is reachable through `run_code`. Each verb (`read_file`, `write_file`, `run_shell`, the `git_*` verbs, `fetch`, `search` and the rest) is a `gm.<verb>(args)` call inside one body. A host can therefore do the same work with its built-in tools or with gm's verbs. We recommend denying the host's built-in tools (Bash, Read, Write, Edit, MultiEdit, Grep, Glob, WebFetch), so that agents use gm's verbs instead: they condense output, batch the steps of one change into one body, and land each step in the run log. The built-in tools do none of that.

Two trade-offs come with this. Git and build commands that ran through Bash move to `gm.git_*` (git) and `gm.run_shell` (builds and tests), and they are written inside `run_code`. WebSearch stays allowed, because gm has no web-search verb to replace it. A deny in the user-wide file also overrides an allow in a project file, so a project cannot re-enable a tool the user-wide file denies; to let one project use a denied built-in tool, remove that tool from the user-wide deny list.

The settings below allow the gm tools and deny the built-in ones. With `defaultMode` set to `dontAsk`, a tool that is in neither list is refused without a prompt. `Agent` is not in the allow list; add it to `allow` if the host should spawn subagents.

User-wide, for every project (`~/.claude/settings.json`):

```json
{
  "permissions": {
    "defaultMode": "dontAsk",
    "allow": [
      "mcp__gm__run_code",
      "mcp__gm__next_context",
      "mcp__gm__finish",
      "ReadMcpResourceTool",
      "ToolSearch"
    ],
    "deny": [
      "Bash",
      "Read",
      "Write",
      "Edit",
      "MultiEdit",
      "Grep",
      "Glob",
      "WebFetch"
    ]
  }
}
```

Project only, in `<project>/.claude/settings.json`, when the settings should apply to one repository and not to every project. Use this block there:

```json
{
  "permissions": {
    "defaultMode": "dontAsk",
    "allow": [
      "mcp__gm__run_code",
      "mcp__gm__next_context",
      "mcp__gm__finish",
      "ReadMcpResourceTool",
      "ToolSearch"
    ],
    "deny": [
      "Bash",
      "Read",
      "Write",
      "Edit",
      "MultiEdit",
      "Grep",
      "Glob",
      "WebFetch"
    ]
  }
}
```

To remove the settings, edit the file that holds them (`~/.claude/settings.json` or `<project>/.claude/settings.json`): delete the `defaultMode`, `allow` and `deny` keys under `permissions`, or the whole `permissions` object if nothing else is in it, and delete the file if it is left as `{}`. Keep any other settings in the file. Then start a new session, so the host reads the file again.

`gm install` writes no harness settings file. It does not read or change `~/.claude/settings.json` or any project `.claude/settings.json`, so you add the block above by hand, as the install text above says.

## Native build

    cmake --preset release
    cmake --build build/release
    build/release/native/components/tool/gm-tool phase-b build/release

- Build with `cmake --preset release` and `cmake --build build/release`; `GMNEW_PRESET` names the preset to use in its place. The project has no unit tests; checks run on the built binary through `gm-tool check`.
- The binary is build/PRESET/native/components/host/gm.
- One workflow runs on pushes to main: `.github/workflows/release.yml` builds and packages six targets and publishes `latest`; `.github/workflows/arm-diagnose.yml` runs asan and gdb on arm64 when dispatched by hand, not on push. There is no ci.yml.
