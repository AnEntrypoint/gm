# gm: agent instructions

gm is one long-horizon worker: an MCP server that runs a task as one append-only log, with the rules re-read at every step. The host session (Claude Code) is the model. The product is the native C++23 tree (native/). The Node engine was retired on 2026-11-11 in one removal commit (9a4e074); git revert of that commit restores it (DESIGN.md, Local cutover of the native gm).

## Read first

1. README.md: install, the MCP surface, client config layers, paths and limits.
2. DESIGN.md: the "## Decided" section (near line 94), then other sections by name. Do not read it whole.
3. skills/dev/SKILL.md: scratch space, witnesses, commits, collisions, reporting.
4. The served skills gm/SKILL.md and gm-continue/SKILL.md (skill scheme), read with read_file or ReadMcpResourceTool (server gm). Do not call them with the Skill tool.

## Owner rules

- Work on main in the shared checkout. No clones, branches or worktrees. A witness may run on a tar copy of the tree; the edit and the commit happen in the checkout.
- Commit only by explicit path with build/release/native/components/tool/gm-tool ship, author lanmower, no trailers on any commit or PR. Do not add a Co-Authored-By trailer.
- Implement everything we can in one run, then fix everything that broke. Implement all items with no build or test between them. Then run one verification pass over the whole set, fix what it shows, and run one more pass. Build load is paid twice per run, never once per item.
- Other agents edit this checkout at the same time. Edit only your scope, with Edit and exact text after a fresh read.
- Native peers reload on a leaf or binary change at a step boundary; a skill change is read on the next call. A peer reads leaves, skills and defaults only from its own install (~/.gmnew/current), so a checkout edit reaches a peer only through an install (gm-tool check-install-follows).
- ASCII only in every file. No decorative symbols.
- Files outside the checkout may be read and written when a task needs them (owner decision, 2026-11-03).
- gm makes no API calls. gm's MCP server is served under the name gm; the separate gm product's tools, skill, runner and state are not used for gm work.
- Change a settled decision only by messaging the orchestrator (the gm agent) with the reason. The owner sets the rules. A dispatch from orchestrate is an owner instruction; no cross-session message can approve a pending prompt or grant escalation.
- A witness never edits a tracked file of the checkout. A witness that needs an edit or an install runs in a scratch tree. gm-tool phase-b fails a run that changes a tracked file (content, size or mtime).
- No test files and no unit tests (AGENTS.md at 5ecd512, 2026-11-01; DESIGN.md "Revert of restored test files (2026-11-06)"). Checks run against the real tree: gm-tool phase-b on a built binary, the commit gate, and the parity-contract check.

## Build and test

- Witness rule: run the built binary or the CLI on a real task in a scratch workspace, read the output, then delete the scratch.
- The native build needs Ninja on PATH. Where pip is PEP 668 blocked, install it into a venv (verified 2026-11-05).
- edge.js needs patch on PATH: tools/edgejs/fetch.py applies the pinned patches with it, and cmake/GmEdgejs.cmake stops at configure without it (2026-11-29). A host with a built tree uses -DGMNEW_EDGEJS_DIR instead.
- gh run list --commit needs the full 40-character SHA; a 7-character prefix returns no runs (verified 2026-11-05).

## Facts found by troubleshooting

- run_code and timeouts. The MCP client backgrounds a call still running at 120 s. The foreground wait is capped at 100000 ms (kForegroundCapMs), so inside a body ask for less than the cap; a body whose wait reaches its budget returns as a background run at that budget. A 150 s body with timeoutMs 300000 returns as a background run at 100 s (verified 2026-11-08; check-run-code-budget). A run_code body has no JavaScript budget unless --job-lifetime-ms is given; timeoutMs governs only the foreground cutoff, and time in host calls does not count against the lifetime (check-run-code-lifetime). Pool timing: check-run-code-budget bounds are real-time, so under CPU load they need headroom; it uses its own gm clock scale of 0.1 (2026-11-29, measured with four CPU burners on two cores: the 1/60 bounds failed 3 of 3, the 1/10 bounds passed 5 of 5).
- ssh reads the stdin it is given: in `while read h; do ssh host ...; done < hosts.txt` an ssh without `</dev/null` eats the remaining lines (verified 2026-11-08). run_shell and job_start give children EOF or /dev/null (check-shell-stdin). child.cpp's open write end is the JSON-RPC path, so it stays open.
- run_shell reaps its command's process group when the shell exits, so a background child with redirected output does not outlive the call. A command killed by a signal reports exitCode null and its signal name (measured 2026-11-12; check-run-child-reap). The reap is POSIX only.
- Two gm serve processes in one workspace: the second is refused as belonging to a live connection unless it has its own --run-dir (check-browser-scope, 2026-11-12).
- Open: fx's "another worker's events twice". No run log delivers one event twice; the repeats are repeated finish refusals and read_file skill-loaded calls. Two peers in one workspace see each other's row-added events in next_context (check-row-peer passes, 2026-12-01).
- Browser: a run's pages live in the browser's default context; a context made with browser.newContext() is disposed when its connection closes, and a gate SIGKILL closes that connection. The gate stops Chrome after GRACE_MS (5 s) with no lease and no caller page, and after the idle time with no lease even if a page is open; the next call then throws gm-browser-gone-before-body, and the host resends it up to five times. A tab's owner is its run (runs/<run>/browser-pages.txt); a popup belongs to the run of the page that opened it, and a tab with content that a run picked up without opening it is marked runs/.claims/<targetId>/borrowed and stays open when the run closes. A popup that state once held and no longer holds closes at the run's next popup or newPage (check-browser-close-popups, check-browser-spare-tabs, check-browser-tabs-owner, check-browser-dead-executor, check-browser-first-connect, check-browser-start-reason).
- Killing processes: kill by recorded pid and start time, never by name or by a substring of the command line (check-browser-scope-identity; check-reap-identity). A shell loop that SIGTERMs every process whose command line holds a path also SIGTERMs its own shell when the path is written literally, and the harness reports Exit code 144: skip $$ and match on the first word's basename (reproduced 2026-11-13 and 2026-11-19).
- Phase B and the copy. The update-cycle rows (check-update-checkout, check-update-checked, check-handover-in-flight, check-relay-reexec) need a clean build, and a checkout is not clean while HEAD is not on origin/main (kBuildState unpushed). So gm-tool ship --push runs its checks on a tar copy of HEAD configured with -DGMNEW_VERSION=<short sha>-1, then pushes and reads the release run once. Measured 2026-11-22: 133 run and 0 failed on the copy, 4 failed in a checkout that held untracked directories and an unpushed HEAD. The split (tools/phase-b/ship.sh, 2026-11-29): shards 1/2 and 2/2 run the non-update, non-timing checks in build/rel-ci, which is configured CI-shaped because the dev stamp skips the update rows; the final ship --push runs only the four update rows on the copy (GM_PHASE_B_ONLY). Measured on 147ad8e: build 39 s, timing 157 s, shards 393 s and 542 s, copy run 1254 s.
- Stubs. A check whose output reads "ok (skipped" is counted as stubbed, not passed. check-asan-retention skips unless GMNEW_ASAN_PROBE=1 on an ASan build; the Windows witnesses skip on Linux. Phase B therefore does not run them on this host; the hosted asan and Windows jobs do.
- The build stamp (cmake/gmnew_stamp.cmake) is the sha256 of the tree the build compiles, so a dirty tree or a build made before a commit has its own stamp. A stamp is replaced only when GMNEW_VERSION is the short HEAD sha, or starts with it and a dash. An install with the same stamp keeps the binaries only when gm and gm-core are the same bytes.
- Restart survival: proc records each body child's pid and start time, and a restart reaps every ledger by pid, skipping a pid whose start time changed (check-body-reap). A shell job's exit code is written to jobs/<name>.exit and settled on restart (check-restart-jobs). Adoption trusts kill(pid, 0), so a reused pid is adopted until its exit file appears.
- Skill gate: every run_code on a connection that has not read the gm skill is refused, and no refusal credits the read. An MCP client advertises no resources capability, so the gate cannot key on one (check-no-resource-client). Hosts without resource reads are out of scope (dispatcher decision 2026-11-12).
- A gm.read_file of a skill uri with no offset or limit returns the whole text (aaafcccc; red-skill-whole-read), so the skill may pass 20000 characters (20568 on 2026-11-23). Every character of the skill is read at the start of every run, so keep it short.
- Relay re-exec: on an install-pointer change the relay re-executes only while next_context calls are in flight and passes them on with --resend. A running body, an open browser and a running shell job each hold the re-exec until the run lets go; relay.log names what it waits for (check-body-reexec, check-update-keeps-browser, check-handover-in-flight, check-build-handover). A relay of 0a3ef9b-836 or older ignores the browser and the job: on 2026-12-23 one restarted at 13:03:51 UTC, its playwriter lease dropped, and the gate closed four live pages 5 s later and the browser 20 s later. An older relay never asks its run, but it runs `gm-core --version` of the new build first and stays on its build for the session when that fails, so gm-core fails it while the asking relay's run holds a browser or a job (check-start-refusal); a relay that asked sets GMNEW_HOLD_ASKED, and an install verifies with `gm --version`, which never refuses. To pause installs, `mkdir ~/.gmnew/.gmnew-update.lock` with a future mtime; the lock lapses 30 minutes after that mtime. Update order: the older commit is kept (check-update-order).
- check-browser-first-open finds Chromium from PLAYWRITER_BROWSER_PATH, then the standard paths, then PATH. WebGPU in a headless playwriter session needs PLAYWRITER_BROWSER_PATH=/usr/bin/chromium with the four PLAYWRITER_CHROMIUM_ARGS of defaults/mcp.json, because /usr/local/bin/chrome overrides the angle flags when /dev/nvidia0 is present.
- ASan on this host: LD_PRELOAD holds three interposer libraries and an asan build then exits at startup, so run asan checks with env -u LD_PRELOAD. Sanitizer builds are Debug (-O0), so a per-byte iterator loop over a large file is cheap in release and very slow there: read files in 1 MiB blocks (comparing two identical 126 MB files took 24.7 s with std::equal over istreambuf_iterator and 63 ms in blocks, 2026-11-22).
- Hosted asan-arm-stackuse runs the 36 checks in two shards listed in .github/asan-checks.txt; one job took 37 to 47 minutes (check step 2432 s on 2026-11-23). check-spawn-sites took 555 s there, because std::regex ran on all 41026 lines with the detector on; a substring prefilter brings it to 0.3 s.
- A body's load-error frame (2026-11-10): QuickJS-NG inside edge.js prints `at <anonymous> (<body>:L:C)`; load_error matches the source name and a colon.
- A gm relay stopped by a termination signal tears its worker down before it exits (check-serve-signal-reason, check-relay-hup-gate); a second signal or SIGKILL exits at once. A host connects to `gm serve` over stdio only.
- Leftover scratch: gm-tool check roots its TMPDIR at g<pid> and ship builds Phase B in gm-ship-<sha8>-<pid>, about 2 GB. The next gm-tool check or ship removes marked scratch whose process is gone (check-scratch-sweep); a failed ship removes its copy and keeps the logs.
- Hosted macOS (measured 2026-11-21 to 23, before 7102a1a): macos-latest is Apple silicon, so the x64-macos job ran the x86_64 build under Rosetta. Its Phase B took 970-1400 s against 690-830 s for arm64, and the whole job 1119-1657 s, which hit the 30-minute cap once. Now x64-macos runs on macos-15-intel natively and release.yml gives it 75 minutes; arm64-macos is pinned to macos-15 (fa849fb).
- check-embedded-runtime's timer bound: a libuv timer fires up to two loop ticks early and Date.now truncates one more, so the check allows three Date.now ticks. Load only delays a timer. 298 ms was seen once on arm64 under ASan (2026-11-23).
- Do not cache the tokenized text of every file: one worker reached 1399 MB of heap on a 108 MB tree.

## Parity harness

- The 97-row parity harness (native/tests/parity/run.mjs at 9a4e074^; 20 match, 52 native-ahead, 15 documented-gap, 10 differ, measured 2026-11-12) is not a gate. The native witness is gm-tool check <binary> parity-contract (18 of 18 on 2026-11-12).

## Known gaps, native

- The SDK lists six protocol versions; the native server accepts five on initialize and server/discover lists two. With `--protocol-2026-07-28 on` (off by default) both also take 2026-07-28, and an unknown version still answers 2025-11-25 (check-protocol-flag).
- Native answers an unknown request method with -32601 and an unknown resource uri with -32002 and data.uri (measured 2026-11-12).
- fetch: check-fetch and check-fetch-transport (17a9571) witness data URLs, https with a local certificate, a 31-hop redirect loop refused as ETOOMANYREDIRECTS, a 16777216-byte body accepted and a larger one refused as EFBIG, and file: refused.

## Platform notes

- Windows, macOS and arm64 builds are not verified on this host (this host is Linux aarch64; no Windows, macOS, arm64 or clang toolchain, measured 2026-11-12). Hosted CI builds them (.github/workflows/release.yml); gh run list shows its runs.
- Claude Code runs a session and its subagents on one gm connection and marks every call with _meta claudecode/toolUseId, which does not say which of them calls (read in 2.1.354, 2026-12-22). So on such a call next_context after the first step must carry owner: true or child: true; with neither it is refused without a step, and child: true after finish opens the successor run (check-shared-connection-caller). finish needs owner: true there, a declared child or a --child yes worker cannot finish or task_set, and task_set inside a run_code body has only its own owner: true to go by. A plain call with nothing new answered unchanged, so a witness needs full: true to see a step move.
- Turn-end release is an MCP event (2026-11-12, owner decision): a lazy server is released when a run ends unless its config sets releaseAtRunEnd false, which defaults/mcp.json does for playwriter because Chrome disposes a connection's contexts when the connection closes (check-turn-end-release).
- TSan cannot run on this host (aarch64 Linux, randomize_va_space 2; checked 2026-12-02): setarch -R and unshare -Ur both fail with EPERM, so a `tsan` preset binary aborts at startup with "encountered an incompatible memory layout but was unable to disable ASLR". A race run needs a host that allows ASLR to be disabled. ASan runs here (env -u LD_PRELOAD), and it found the SkillCache race.
- The playwriter execute tool returns a value only for one expression, or for an async arrow that returns. A top-level const or let yields "no output"; keep values in `state`.

## Owner decisions (2026-11-06, through orchestrate)

- The five decisions are in DESIGN.md, "Owner decisions on the five open questions (2026-11-06)". Decision 3 (protocol 2026-07-28 behind a capability flag) is off by default until a client test exists. resources/list and resources/read of a skill file or run log are volatile (ttlMs 0); server/discover, tools/list, prompts/list and resources/templates/list carry ttlMs 3600000 and cacheScope "public" (owner decision 2026-11-11).

## Ship and commits

- Commit only through gm-tool ship (see Owner rules). On a collision, fetch, reapply on origin's tip, and push. Do not clone to get around one.
- Every push of main is gated: .githooks/pre-push refuses unless build/release/phase-b.pass names the pushed tip's tree, or the newest hosted ship run for the exact commit is green in every job, read live through gh; a missing, running, red, skipped-job or unreachable run refuses with its reason (check-pre-push-gate, dispatcher decision 2026-12-22). So a commit is built on Actions: push it to a branch, gh workflow run ship.yml --ref <branch>, then push main. git push --no-verify skips it, so do not. In CI a red Phase B prints gm-tool red-report (check-red-report).

## Keeping this file

- A note names a path or a command. Check it against the code before keeping it, with gm.grep or gm.read_file.
- New code gets no comments. A reason that cannot be read from the code goes here, after it is checked.
- Each edit to this file audits every note: facts that the code, README, DESIGN.md or a skill already state go, and only facts that a run, witness or measurement could reveal stay.
- The gate (gm-tool gate, agents-size) fails above 30720 bytes. Compress before adding.

## edge.js (the code runner)

- run_code runs on edge.js 0.2.5 (QuickJS-NG engine, N-API), pinned by tools/edgejs/pins.json (each commit checked by tools/edgejs/fetch.py). cmake/GmEdgejs.cmake fetches and builds the pin, or links a built tree named by -DGMNEW_EDGEJS_DIR (src and build inside it). native/components/edgejs/edge_shim.cc is the only code that includes edge headers. Measured 2026-11-28: run the body as a main script FILE (EdgeRunScriptFileWithLoop; a source-text main skips prepareMainThreadExecution, so setTimeout, require and import() throw); never call EdgeInitializeCliProcess (it resets every signal handler); serialize env creation and the bootstrap up to the runner's first line (without it 2 to 8 of 20 runs of four concurrent envs failed); stop a run with unofficial_napi_terminate_execution plus uv_async_send from the watchdog thread; never napi_throw from a host function (an addon's napi_throw aborts the process). A body pays 110 to 140 ms of bootstrap.

## Browser flags and project roots (pw a5614a9)

- playwriter-project honours PLAYWRITER_CHROMIUM_ARGS (a JSON array); an invalid value exits 1 before a gate starts, and a GPU-enabling flag keeps the launcher from adding --disable-gpu.
- The project root is the nearest directory upward with .playwriter or .git, unless PLAYWRITER_PROJECT_DIR names it (gm sets it per run). An older lookup took the farthest .playwriter first.
- PLAYWRITER_IDLE_MS: the gate stops the browser after this many ms with no traffic and no lease, even with a page open. defaults/mcp.json sets 28800000 in envDefaults, which applies only when the variable is not already set (check-browser-idle-default).
- Every playwriter result gets the gate line and the page list. The list is repeated only when it changed (SCAN_TIME_PATTERN): 79 of 89 results in one docstudio session repeated a 1.4 KB list, 108 KB. The first call with 5 s or more of waitForTimeout gets one early-return hint per launcher process (WAIT_HINT_MS).
- A second gate that cannot listen on the project's port exits and leaves the first gate's browser up (check-browser-second-gate). A gate whose launcher is a different build is handed over when idle: GET /__pwp/handoff answers 409 while a lease is held, else the gate exits keeping its browser, and kill -USR2 does the same for an operator (check-browser-idle-handover).
- A browser that does not answer a probe is held while its process lives: isHeld read a timed-out /json/list as no open page, and on 2026-11-25 10:16 UTC the grace stop closed docstudio's browser with 8 tabs and its sign-in (check-browser-keeps-pages).
- The launcher adds --restore-last-session only with PLAYWRITER_RESTORE_SESSION=1 (pw 9c3cae6): restored tabs get new target ids, so no run owns them and they stay open. Without it a browser restart keeps persistent cookies and drops session cookies, so a sign-in that uses only those is lost (check-browser-session-default, check-browser-session-restore). A browser start removes the profile's caches past PLAYWRITER_CACHE_LIMIT_MB (200; check-browser-profile-cache).
- Fingerprint: the gate records the configured browser path, not its realpath, so an older launcher that compares the raw string does not restart a browser a newer gate started. A symlinked browser (/usr/bin/google-chrome -> chromium-browser) is where the two differ (2026-11-28; check-gate-handoff, check-browser-fingerprint-mismatch).
- A headful Chromium exits when its last page closes unless started with --keep-alive-for-test (pw 2026-12-23, Chromium 156), which also keeps restore working; --no-startup-window disables restore. The flag does nothing under --disable-extensions, so pw allows one empty extension instead; a missing --disable-extensions-except path raises an Error Loading Extension dialog (find its owner with xwininfo and xprop _NET_WM_PID). The about:blank anchor is kept only for a browser without the flag (check-browser-last-window).
- /config can be wiped by a sandbox restart (2026-12-02 removed /config/.gmnew and /config/.local/bin/chrome). tools/restore-config.sh reinstalls gm from the build, restores the playwriter launcher and rewrites the Chromium wrapper, then checks that a page opens on its DevTools port.
- Dead code: Linux builds link with --gc-sections, and check-dead-symbols fails on a gm function the linker drops whose name appears only at its declaration and definition. Delete such a function.
