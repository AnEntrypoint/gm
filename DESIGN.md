# gm design directions

This note turns the evidence in `research/deep-research.md` into design directions. Each direction is marked as confirmed by the evidence, or as a hypothesis gm must test on its own workload before it becomes a design rule.

## spawn-20 friction, 2026-11-04

Source: peer session spawn-20 (run 2026-11-04-16-36-00-a12151), section "gm (this session)" of /workspace/game-6/.spawn/reference/LESSONS.md. Each item: hypothesis, then live witness before and after the change.

- Item 1, slash-command args truncated. Not changed; the host side is not verified here. Hypothesis: the host splits the slash-command arguments on whitespace and gives the one declared argument only its first word. Witness: this run's task is "make" for a prompt that has more words. The server keeps the whole argument: native/components/mcp/tests/mcp_test.cpp:567 asserts prompts/get keeps the whole task, and the Node commit gate (src/gate.mjs:210-215) checks the same and passed on both commits below. The argument description (native/components/mcp/server.cpp:1911) already says some hosts pass only the first word.

- Item 2, background output dropped. Changed: 0cc8958d0e6511711fae8fd4b813be25e8a42675 (src/runcode.mjs). Hypothesis: a stopped background body (finish with stopBackground) replies only "the body stopped before it returned", so its return value and console output are lost without a statement. Witness before, node harness on runBody, stopped after 2.6 s: {"ok":false,"error":"the body stopped before it returned"}. After: "the body stopped before it returned: its return value and console output are lost; 6 verb calls completed before the stop, each in query_log as a code-call after seq 1". A body that completes after its budget still returns its full value through job_status (body-900 returned {"names":4,"ok":4,"fail":0,"parts":["step 0",...]}). The 120 s move to background was not reproduced: a 130 s body with timeoutMs 280000 returned in the foreground (elapsedMs 130001). The live stop path needs finish, which this child does not send, so the witness is the node harness.

- Item 3, gm.grep hides untracked files. Changed in the Item 3 change line below. The live grep is native/components/search/search_impl.cpp (footer at line 520, skip hints appended after it), and native/ belongs to gmc. Witness before: "(0 matches; showing 0 to 0; no more)" then "hint: 1316 files skipped (5 untracked, 1311 gitignored or in node_modules); use scope: 'all' to include them". An edit of src/search.mjs that moved the hints first left the live output unchanged, so it was reverted. Fix for the native owner: emit the skipped-count hint before the footer. scope all finds the untracked probe file (spawn20-leak-probe.txt:1), so the data is reachable.

- Item 3 change, commit 270639743b55ba83ac2773bc846fcd075212d522 (native/components/search/search_impl.cpp, search.cpp, tests/search_test.cpp, AGENTS.md). Hypothesis: the default scope reads only the git ls-files tracked paths, so an untracked file that git does not ignore is never searched, and the skipped hint comes after the footer. Refuting witness: after the change, a probe that is untracked and not ignored is not found by default. Witness before, live gm.grep with default arguments (run 2026-11-04-07-53-54-3c7bb2, actionSeq 1189): "(0 matches; showing 0 to 0; no more)" then "hint: 1316 files skipped (5 untracked, 1311 gitignored or in node_modules)". Witness after, the built binary over stdio (build/release/native/components/host/gm serve, run 2026-11-04-17-42-32-927f11): the untracked probe is found by default as ".grep-untracked-probe.tmp:2"; a gitignored probe is not found by default and the reply begins "hint: 1402 files skipped (17 in node_modules or vendor, 1385 gitignored)"; scope all finds the gitignored probe as "build/grep-ignored-probe.tmp:1". Build: cmake --build build/release, all 63 targets; ctest in build/release, 13 of 13 passed. src/search.mjs, the Node reference, keeps the tracked-only default and is not changed here.

- Item 4, body load error had no location. Changed: 691fa75e9893a09970293683894740552c5f0468 (src/runcode.mjs, src/body-worker.mjs). Hypothesis: Node's ESM SyntaxError carries no file line in its message or stack, so the location comes from node --check. Witness before: "the body does not load: Unexpected identifier 'spawn'". After: "the body does not load: Unexpected identifier 'spawn' (line 2, column 19)" for the statement on body line 2, and "(line 3, column 19)" for the same statement after an import line that is removed from the code. The lesson's "${PIPESTATUS[0]}" example does not fail to load: it runs and fails with "PIPESTATUS is not defined". A backtick inside a template literal ends it early and produces the reported message.

- Item 5, refusal does not name next_context. Not changed; already correct. src/mcp.mjs:600-601 and native/components/mcp/server.cpp:923-924 both name next_context ("call next_context to open a new run", and for a child "the session that opened it calls next_context to open the next run"). native/components/mcp/tests/mcp_test.cpp:284 asserts the text. Not reproduced live, since that needs finish.

Not in the five items:
- gm.grep accepts a file as root (commit 6d708a2, search.cpp): one tracked file, or any file with scope all; path cannot be combined with it. gm.search still refuses a file root ("refused: root is not a directory").
- The live server is mixed: run_code bodies run from src/ and pick up edits at once, while grep and the MCP surface are native. A fix in src/ may not reach a verb served natively.
- Four untracked work/rows/unknown-*.yml files in the shared checkout belong to another session and were left alone.

## Hot reload language (2026-11-04)

Owner direction, 2026-11-04: choose the ideal language for hot reload. QuickJS is not mandatory, and every option is a candidate. Decision: hot code is ES2023 JavaScript run by QuickJS-NG, in one fresh context per leaf call. This supersedes decisions 4 and 7 of "Rewrite on deoxidene" for the leaves: the leaves are JavaScript modules in native/leaves/, not native plugins in native/plugins/.

Candidates, judged on reload cost, crash isolation, toolchain needed at edit time, portability to the six targets, and one language with run_code bodies:

| Option | Reload cost | Verdict |
| --- | --- | --- |
| Native C++ plugin, rebuilt on change and loaded with dlopen (deoxidene tier 0, spike in docs/spikes/hmr) | A compile per edit, then a load. A loaded DLL cannot be overwritten on Windows, so each load needs a copied file. A crash in a plugin takes the worker down. | Rejected for leaves. Every machine that edits gm would need a C++ toolchain at edit time. Core code stays native and restarts through the relay instead of reloading. |
| QuickJS-NG, leaves as JavaScript modules, fresh context per call (chosen) | No compile step. A changed file is read and its bytecode cached by mtime; the next call uses it. Deoxidene measured about 0.1 ms per runtime and context. | Chosen. One language for leaves and run_code bodies, C source with no dependency, builds with any C compiler on the six targets, and an exception stays inside its call. |
| Lua 5.4 or LuaJIT | As QuickJS | Rejected: run_code bodies are JavaScript, so Lua would be a second language for the leaves. |
| Hermes | As QuickJS | Rejected: a much larger source tree and build for the same job. |
| WebAssembly modules (wasm3 or WAMR as the interpreter) | A compile to wasm per edit | Rejected: needs a compiler at edit time, as native does, plus an extra runtime. |
| Node.js as the host (gm today) | An ESM loader hook, cheap | Rejected for the rewrite: it keeps the Node runtime the rewrite removes. It stays the live runtime until cutover. |
| Embedded Python | Interpreter reload | Rejected: a heavy runtime and a third language. |

Rules that follow from the choice:
- A leaf is native/leaves/<name>.mjs. It exports verbs, an array of objects with name, description, inputSchema and call(args). A leaf keeps no state at module level, because each call runs in a fresh context.
- A leaf reaches the host only through host.<name>(args), where the name is a native verb (read_file, write_file, list_dir, stat_file, edit_file, search, grep, and the others) or one of the extra primitives (run, shell, logAppend). It uses no Node or engine-specific API, so the same file also runs under node in its tests.
- Reload: a call recompiles a leaf when its mtime or size changes. A file that does not compile keeps its last good bytecode, and the error goes to the caller and the log, as the Node loader keeps old code on a refused reload.
- The core (MCP server, run log, job table, verb table, primitives) is C++. A change to it restarts the worker through the relay, as today.
- Witness: an edit to a leaf takes effect on the next call with no restart. The latency is measured and recorded here.

## Rewrite on deoxidene (2026-11-04)

Owner direction, 2026-11-04 (`/mcp__gm__gm`): rewrite gm starting from `../deoxidene` as the boilerplate, keep gm's hot reload, and the orchestrating session decides the rest. Decided by the orchestrator under that delegation:

1. Language and build: C++23 with deoxidene's CMake presets, library headers (`include/deoxidene/`), vendored `third_party/tl/` and CTest setup. Preset names are the ones in `CMakePresets.json` (x64 and arm64 on Linux, Windows and macOS). Built and tested here with GCC 15.2, CMake 4.2, Ninja.
2. Node stays the live runtime until the native build reaches parity and is witnessed. `src/` and `tools/` are not edited during the port: a half-made edit there is live to every running worker (see AGENTS.md, "shared checkout is live"). Cutover is one commit that points `.mcp.json` at the native binary, and it needs a reconnect.
3. `run_code` bodies run in QuickJS-NG (deoxidene tier 1, measured in the QuickJS spike of deoxidene (its docs/spikes/quickjs)). The `gm.*` verbs are bound as native functions, so bodies stay JavaScript and existing prompts and skills keep working.
4. Hot reload: superseded by "Hot reload language (2026-11-04)".
5. `fetch` runs the system `curl` (present on macOS, Linux and Windows 10 and later), so there is no TLS library. No new library was added.
6. `callers` and `impact` (code-ast) need a JavaScript parser. acorn is pure JavaScript, so it is vendored as a file and run inside QuickJS-NG; no native parser is written.
7. Layout: `native/components/<name>` holds the core (json, log, host, quickjs, mcp, verbs, relay), and `native/plugins/<name>` holds the leaf plugins. `native/CMakeLists.txt` adds every directory that has a `CMakeLists.txt`, so a directory is added only once it configures and builds.
8. Comments: the new code has none. A reason that cannot be read from the code goes to AGENTS.md after it is checked (INVARIANT 6).
9. Commits are attributed to lanmower with no trailers and pushed to origin main at each witnessed milestone. Nothing is pushed that breaks the running gm.

Milestones: M0 the scaffold configures and its boilerplate tests pass. M1 json and the run log pass their tests. M2 the native binary serves the three-tool surface over stdio from a fresh run. M3 each verb group matches the JavaScript on the same inputs. M4 a plugin edit is live in the running process, shown by a new generation. M5 cutover.


## Finish waits for every row (2026-11-04)

Friction from oscraft: runs ended with rows open. Run 2026-11-04-07-24-35-be3eb8 ended at seq 6007 with 34 PRD rows open, recorded as gaps. Run 2026-11-04-14-27-00-a85d22 ended at seq 29 with its open rows listed as gaps (prd-mw1bzqqz7f60, prd-liveswapverify2setup). Cause: finish took `stopRows: true`, which ended the run with each open row listed as a gap, and skill step 6 named it as the way past open rows.

Rule (owner direction, 2026-11-04, from deepseek-ai/dsh-superagent-prototype docs/003-execution.md): a ticket ends only when no work remains open. A ticket that needs a person waits in a person stage and resumes on the person's reply. Closing one artefact does not end the ticket while work is unfinished.

Decision:
- `stopRows` is removed from finish (src/mcp.mjs) and from its description. finish is refused while any PRD or unknown row is open, and the refusal names the rows.
- A gap that names an open row id is refused: "gap names open row <id>; a gap cannot stand in for an open row".
- A question for the owner is an open unknown row (`gm.unknown_add`). It keeps the run open until `gm.unknown_resolve` records the answer.
- Only `gm.prd_delete` drops a row. Checked: prd_delete refuses an unknown row and a resolved PRD, and unknown_resolve refuses a commit that is not in the repository and an event that is not in the run's log. Both match skills/gm/SKILL.md step 6.
- skills/gm/SKILL.md step 6 and AGENTS.md (Surface, Rows) no longer name stopRows. README.md did not name it.

Changed: prd_add and unknown_add log a row-added event (fields row, rowKind, title) through host.logAppend, and row-added is a pending kind in native/components/mcp/pending.cpp and src/pending.mjs, so events --wait wakes when a PRD or question row is added. The owner's reply to a question still reaches the session as a message; the wait is started again after the answer.
Also: unknown_resolve needs a commit that exists. An answer that changes no file has no commit of its own, so its witness is an existing commit, for example HEAD.

Impact at the change: src/mcp.mjs is in src/worker-modules.json, so the change restarted each worker on the checkout. The live workers before it were gm pid 1087915 (open run 2026-11-04-07-53-54-3c7bb2), oscraft pid 2457829 (its last run 2026-11-04-14-27-00-a85d22 had ended) and gmc pid 2529361 (open run 2529320-17406516). No job or background body was running: each run's jobs directory held only exited or killed jobs, and no action was in flight after the last restart of an open run.

Witness, on a scratch copy of the tree under /tmp/gm-scratch/gm/finish-stop, through the MCP entry (node src/mcp.mjs over stdio, playwriter disabled with --mcp-config):
- Before, unchanged code, run 2026-11-04-14-58-01-13734a: seq 11 refusal "refused: 1 row(s) open: prd-mw28r5o6e8e3 witness row. Work them, or finish with stopRows: true to end with them listed as gaps". finish with stopRows true returned {"ok":true,"finished":true}, and seq 16 end {"status":"finished","gaps":["open row prd-mw28r5o6e8e3: witness row"]}.
- After, run 2026-11-04-14-58-32-c4ba7b: seq 11 and seq 13 refuse with "refused: 1 row(s) open: prd-mw28rtlu8146 witness row. Resolve each with its witness, or delete a PRD you will not implement with prd_delete. A question for the owner stays open until the owner answers" (stopRows true is refused the same way). Seq 15 refuses "refused: gap names open row prd-mw28rtlu8146; a gap cannot stand in for an open row, so resolve it or, for a PRD, delete it". gm.prd_delete returned "prd-mw28rtlu8146 deleted", and seq 25 end {"status":"finished","witness":"witness probe: row deleted by prd_delete, no open rows remain"} with no gaps.
- Question row, run 2026-11-04-14-58-49-68f62e in a git scratch workspace: unknown_add gave unknown-mw28s6t530fe, and seq 11 refusal names it. unknown_resolve was refused for commit deadbeefdeadbeef ("no commit deadbeefdeadbeef in this repository") and for event 99999 ("event 99999 is not in this run's log"). prd_delete was refused ("id must name a prd row, with an id that starts prd-"). unknown_resolve with commit 1f19c8fc8ad6 returned "unknown-mw28s6t530fe resolved by event 1 at commit 1f19c8fc8ad6", and seq 33 end finished.
- On the edited checkout itself, the same two scenarios: run 2026-11-04-14-59-38-146a42 gave refusals at seq 11, 13 and 15 and end at seq 25; run 2026-11-04-14-59-38-37844b gave refusal at seq 11 and end at seq 33.

## History squash (2026-11-04)

The Rust port and its removal are out of gm's history, because the rust/ blobs made every clone larger. Commits up to and including `c9172c4` keep their shas. From `19b14bd` on, every commit has a new sha, and `a360041` was dropped because it touched only rust/. The tree at HEAD is the same as before the squash (`2618522e`). Old to new: `19b14bd` to `6adfc95`, `4e9fa56` to `b937311`, `56e0586` to `d23e974`, `84f508a` to `247cee0`, `9b7ba65` to `ae4d5a5`, `bac1557` to `1161f49`, `5035c17` to `9140693`, `584f50d` to `b67df48`, `82a8104` to `e61140e`. Backup bundle of the pre-squash history: /config/gm-pre-squash-2026-11-04-b.bundle (outside the repo; the first backup is /config/gm-pre-squash-2026-11-04.bundle).

## Decided

Superseded: earlier conformance counts and row ids in this section are historical; native conformance is 63 checks in 23 scenarios.

- Fetch archives only on request (2026-11-15): archive: true writes sources/<id>.txt and sources/index.jsonl for wiki_write claims and returns source and sourceNew; the default writes nothing into the workspace. Reason: an unconditional archive created sources/ in /workspace/signal and broke that project's file-manifest check with "file not in index manifest" for both files. edit_file also accepts old_string and new_string as aliases for old and new, because a host-style call was refused inside a run_code batch where the body carried on and lost the edit.
- Scope: a fresh worker that replaces gm's loop, not a fork of gm. Reason: one worker, one log and one loop is the simplest design the evidence supports.
- Language: Node.js 22 or later, ES modules (see "Node floor 22 (2026-11-03)" at the end of this file). Dependencies: one pinned runtime dependency, acorn 8.18.0. No native code and no submodules. Any further dependency needs a measured gain in turns or accuracy, and a measured memory cost per worker, recorded here first. Decided 2026-11-02 as the joint decision of the owner and the orchestrator, which replaced the zero-dependency rule; see "Dependency rule, joint decision" below. The orchestrator rejected the agent's earlier change, which had added thorns and node:sqlite and raised Node to 22.5, and that change is reverted by the commit that records this rule. Reason: acorn is small and has no native code, and it gives exact call sites, which cuts the turns spent verifying callers and impact.
- Shape: gm is an MCP server (stdio, JSON-RPC written by hand with Node built-ins, no network listener) plus a skill at `skills/gm/SKILL.md`. The Claude Code session is the model. The CLI is a thin wrapper for scripted witnesses. Reason: owner decision, relayed by the gm agent (2026-11-01). It supersedes the earlier single-CLI shape, because the host model is already the worker.
- Self-iteration: gm runs on itself. The project .mcp.json starts tools/supervise.mjs with --runs runs/self and task tasks/self.md. Each server start gets its own run directory under runs/self. A run resumes only with an explicit --resume <run-id>. finish closes only that run, and a later session starts a new one. The skill and the self-task say the same. The step budget is 100000, which is correct for a shared project run. The gm agent decided this on the user's instruction (2026-11-01). The user approves the server once, in /mcp, the first time Claude Code opens the project, and nothing in gm can grant that. ccbridge sessions do not read project .mcp.json. gm writes nothing into any host's global config. The project .mcp.json is the only registration, and it lives in the repo.
- Hot reload: tools/relay.mjs holds the host connection and runs tools/supervise.mjs, which runs the worker as a child (see the relay bullet below). A change under src/ or skills/ holds new host requests, waits for calls in flight, pauses the worker with SIGTERM, starts a new one on the same run, and resumes the run from its log. A call still running is never interrupted or answered with an error: the restart waits until its result is logged. Background jobs stop at a restart, and each stop is logged. A broken source is reported, and the next good change recovers. It registers nothing in any config. Reason: the user asked for hot reload while the worker runs.
- Hot reload, decided and witnessed (gm agent, 2026-11-01): the project .mcp.json runs the host-facing relay, which runs the supervisor and the worker, so a running session reloads on a source change.

## Playwriter gate on Linux: browser handoff (2026-11-05)

- Friction: mikrotik's gate timed out on connectOverCDP for every connect. Its browser.log showed "Opening in existing browser session" on each launch, so the launched Chromium handed off to a running instance and exited. The debug port never answered, and the gate waited 30 s and replied 503.
- Cause: the launcher resolved to the snap Chromium (/snap/bin/chromium), whose handoff went to a running snap instance. The non-snap binary the oscraft gate used (/usr/lib/chromium/chromium.real) was gone.
- Fix, in three parts: pw 0.1.0 (AnEntrypoint/pw) fails fast when the launcher exits before the port answers, reporting the browser.log tail and the handoff (bb9bdb5). Its Linux resolver prefers /opt/google/chrome/chrome, then /usr/lib/chromium/chromium.real, ahead of snap (1488a92). gm pins pw#1488a92 in defaults/mcp.json and AGENTS.md (gm commits a9f42bc and 79d77be).
- Machine change, approved by the user: Google Chrome stable 155.0.8059.79 installed from Google's apt repo. snap Chromium removed with `sudo snap remove chromium`, which closed the default-profile browser (pid 8038).
- Witnessed end to end (mikrotik-70, 2026-11-06): the gate on port 9671 (pid 703613, pw#1488a92 under npx) started browser pid 800397 as `/opt/google/chrome/chrome --user-data-dir=/data/workspace/mikrotik/.playwriter/browser-profile --remote-debugging-port=10029`. A CDP connect to the gate succeeded. browser.log has only GCM DEPRECATED_ENDPOINT registration errors, with no fatal error. The pages listed were about:blank (not the gate's) and one mikrotik page.

- Owner decisions, 2026-11-05 (made by the session under the standing instruction to decide and finish): (1) Grep default stays tracked-only on Node; native keeps searching untracked files, and Node parity waits for the Node parity work. (2) Protocol 2026-07-28 stays unserved until a client requires it (superseded by Owner decisions on the five open questions, 2026-11-06). (3) A stopped background fetch follows the native behaviour: the body stop kills the curl, and Node follows when its parity work is scheduled. (4) The Spawn platform is an external service. Scope: reads plus gated writes, decided 2026-11-05 under the standing instruction to decide. tools/spawn.mjs makes GET calls for the read doors (me, worlds, inbox, docs, rooms, logs, health). Its write verbs (publish, crew-ask, chat-room, dm, exec, asset-put, mod, push) are dry runs until --yes is passed. The token is read in-process and never printed. Account doors (token revoke, signup, login link) are not wired: they change credentials.

## --version reports the build commit (2026-11-05)

- A locally built gm and gm-core printed only the version string for gm --version (default the literal dev), and .gmnew-update.json carries a release version but not the running commit, so an installed local build cannot be traced to its source. Only GMNEW_BUILD_VERSION was compiled in, from a fixed dev default in CMakeLists.txt and native/components/host/CMakeLists.txt.
- Configure-time fix in the new module cmake/gmnew_build_info.cmake: gmnew_configure_build_info runs git rev-parse --short HEAD guarded by find_package(Git QUIET) with ERROR_QUIET, stamps the short sha (or the clear value unknown when git is missing or the command fails) into GMNEW_COMMIT, and defaults GMNEW_VERSION to <short-sha>-dev. Both GMNEW_BUILD_VERSION and GMNEW_BUILD_COMMIT are compiled into gm_host (PUBLIC), so gm and gm-core carry them; the binary never runs git and holds no secrets. An explicit -DGMNEW_VERSION (the CI path ${GITHUB_SHA:0:7}-<run number>) still wins because that cache set is not FORCEd.
- native/components/host/main.cpp prints kBuildVersion, a space, then kBuildCommit in parentheses, for example: f8a9985-dev (f8a9985). native/components/host/include/gm/host/update.hpp adds kBuildCommit and is_dev_version.
- Auto-update guard: native/components/host/update.cpp used kBuildVersion != "dev" to disable auto-update on local builds. A <short-sha>-dev default would flip that to true and let a release replace a just-installed local build, so the guard now uses is_dev_version (dev or a -dev suffix); native/components/host/tests/update_test.cpp tests it.
- Regression test native/components/host/tests/version_test.cmake (ctest gm_version_test): both binaries --version must name the configured version and commit, the compiled commit must be a hex sha, the default version must derive from the commit, and an explicit GMNEW_VERSION must win.
- build_info verb or resource: not added. In both trees verb and resource registration lives in files outside this task scope (src/tools.mjs, src/mcp.mjs, the native mcp server), so adding one widens the change and risks a parity differ row. --version is already the read-only surface and codemode reads it through the existing shell verb; the task escape hatch is taken and recorded here.
- Witness: the binary rebuild, ctest pass line and --version quotes are recorded by the coordinator on reinstall.

- Relay, so the supervisor can be replaced without a reconnect (user request, 2026-11-01): tools/relay.mjs (retired 2026-11-11) is the only file the host runs, and it holds the host's stdio and never changes in normal work. It runs tools/supervise.mjs (retired 2026-11-11) as a child. A change to tools/supervise.mjs (retired 2026-11-11) swaps the supervisor: the relay refuses a file with a syntax error and keeps the running supervisor, otherwise it holds new host lines, waits for every request it sent to be answered, stops the supervisor with SIGTERM, and starts a new one on the same run. The supervisor pauses the worker on SIGTERM, so the run stays open, and the new supervisor restarts the worker with the reason `changed: supervise.mjs`. A supervisor that dies is replaced by the relay after a backoff (1 s, doubling to 30 s), and each call it had taken is answered with the failure text. The host sees one `notifications/tools/list_changed` notice per swap, and no disconnect. Reconnect needed: once, to move the project's `.mcp.json` from tools/supervise.mjs (retired 2026-11-11) to tools/relay.mjs (retired 2026-11-11). After that, only a change to tools/relay.mjs (retired 2026-11-11) or `.mcp.json` needs one. Reason: the user asked for no further reconnects while the worker is developed.
- Crash rules, decided with the relay (2026-11-01): a crash that the supervisor can catch (an uncaught exception or rejection) pauses the worker before it exits, so the run stays open. A SIGKILL of the supervisor cannot be caught by it, so the worker catches it instead: the worker runs with `--supervised yes`, and the end of its stdin pauses the run, and the next start resumes it. Before this fix a SIGKILL closed the run; the crash witness `crash-1793563150633` below shows that old behaviour and is superseded.
- Supervisor exit pauses, never closes (gm agent defect report, 2026-11-01): the old supervisor's SIGTERM ended the worker's stdin, which closed run `2026-11-01-19-50-16-6b638b` at seq 233 (inFlight 0, last result seq 231, commit 5d90f25, already pushed). Now every exit of tools/supervise.mjs (retired 2026-11-11) (SIGTERM, SIGINT, the end of its stdin) pauses the worker with SIGTERM and waits for it to exit before the supervisor exits, and the worker pauses on the end of its stdin when it runs supervised. Witness, scripted (`/tmp/gm-scratch/gm/pause-fix/run-1793563965152/run`, driver `drive.mjs` beside it): three supervisor lives on one run. Life 1 ended with SIGTERM (paused at seq 5, reason SIGTERM from the supervisor), life 2 with SIGKILL (paused at seq 10, reason the supervisor ended stdin), life 3 with the end of stdin (paused at seq 15). Each life ended with a paused event and no end event, and each next life resumed the same run (restart at seq 6 and 11). The run has no end event at the end. A pause kills the worker's shell and job groups first, then waits for the calls to settle, so a pause orphans no shell. Before the change, a SIGKILL after the 5 s pause left a `sleep` running, found after the catchable-crash test.
- Relay witnesses (scripted, copies of the tree under `/tmp/gm-scratch/gm/hmr2`, drivers `drive.mjs`, `drive-throw.mjs`, `drive-crash.mjs`): `run-1793563317775` (a 3 s `run_shell` in flight at the swap was answered ok before the swap; two `restart` events with reason `changed: supervise.mjs`, one `notifications/tools/list_changed` notice per swap; a syntax-broken edit was refused with the old supervisor still answering; the restored file swapped again; the relay pid and stdio stayed up and the relay exited 0 after stdin ended). `throw-1793563286672` (an injected throw while a `run_shell` ran: the call settled with signal SIGTERM, the run has `paused` then `restart` with reason `retry after a failed start`, one run, and no orphan `sleep`). `crash-1793563150633` (SIGKILL of the supervisor: the call got the failure text, the retry started, and the run closed as the known limit above). Each server start gets its own run, and finish closes only its run. Witness: two sessions in a row, runs 2026-11-01-18-14-03-4867a3 (closed when its stdin ended) and 2026-11-01-18-14-03-8d72d4 (finished). The second session took its first step, unaffected by the first run's finish.
- Replacement principle: gm changes anything that can be changed or improved. No design choice is kept because gm made it. Each inherited choice is re-decided on evidence, and gm-derived plumbing is removed rather than adapted. Reason: the user's instruction (2026-11-01), that gm exists to change everything, not to bear the weight of gm's decisions.
- Independence from gm: gm does not use gm. Its code, skill, MCP server, runner, tests and builds use no gm MCP tool, no gm skill, no gm runner and no gm state. gm is the comparison target for arm B only, and the arm B configuration in the removed live runner is comparison tooling. Reason: gm replaces gm, so it must not depend on it (the user's instruction, 2026-11-01). Earlier builder briefs that named the gm MCP for code search are superseded.
- Model: gm makes no API calls. In MCP mode the host session is the model. The CLI has one model, `scripted`, which is offline and deterministic. Reason: a project decision (2026-11-01), taken on the user's instruction that gm is an MCP tool and does not interact with any API. No API key is needed, because interactive Claude Code runs on OAuth. Anything that would call an API is reported to the gm agent to do, not done here.
- Anthropic adapter: removed. gm holds no API key and sends no Messages API request, so the earlier decisions (the default model, the key from `ANTHROPIC_API_KEY`, the fetch adapter) are superseded. Reason: a project decision (2026-11-01), taken on the user's instruction that gm is an MCP tool. Spend belongs to the host session on the Claude Code login, not to gm.
- Context: no summarisation. `next_context` returns the rules, the task, the witness requirement, the events new since the last step in full, and `prefixSha`; `query_log` reaches every event. Events from earlier steps are not repeated: since 2026-11-09 the feed holds only the events since the last step ("Feed delta"; the two-horizon replay of 2026-11-02 is gone). Reason: the log stays complete, so no lossy summary can drop a fact, and each event is transferred in full once.
- Governance: `rules.md` in the run directory is re-read at every step, placed first in the prompt and never compacted. Reason: rules that a summary drops are violated (finding 3).
- Tools (MCP): `next_context`, `read_file`, `write_file`, `list_dir`, `run_shell` (60 s default timeout), `job_start` (detached shell job), `job_status` (state, exit code and output tail, with a bounded `waitMs` poll), `query_log`, `finish` (needs a witness). The server writes every event to the log, and the host model calls `next_context` each step. The server answers concurrent requests: it reads stdin without blocking and replies by JSON-RPC id, so the host's parallel tool calls run in parallel and the server measures them. Reason: owner decision (2026-11-01). Each tool is one plannable step (finding 4), and background jobs let shell work overlap other actions (item 2).
- Kernel and phase plan (gm agent, 2026-11-02, decided by the gm agent, recorded here). The kernel comes from the gm agent's inventory of gm's 193 verbs: filesystem (read_file, write_file, edit_file, list_dir, stat_file), exec (run_shell and the job verbs; no language stem, since this Node project runs node through run_shell), git (the 11 verbs through the host git binary, with explicit paths for commit and add), ci_status (through gh api), and row tracking (prd_* and unknown_*). Dropped, plumbing only: the spool, leases, the FSM as data, the wasm sideload and sibling registry, install and skill serving, the hourly self-update, Dream-RSI, config sync over git, writer locks, and the witness ledger. Rows are files in `work/rows/<id>.yml`, and a row resolves with a witness of a seq in this run's log plus a commit that exists in the repository. Zero dependencies stays. The embedder and the vector store are dropped. The gh CLI stays as an external tool, because git push authentication and CI need it; it is not a gm component. Search is phase 2: BM25 over tracked files with no embedder, plus literal, regex and whole-word modes. callers and impact parse with acorn 8.18.0, decided by the joint decision of 2026-11-02 (see Dependency rule, joint decision). Phase 3 runs the project's tests and checks through run_shell, each with a witness, and no test files are written. Phase 4 (fetch, then browser over CDP) is optional. The gate for done: gm edits a small real change to itself through its own tools, in a live Claude session through airc, the commit goes through its own git verbs, and CI passes. Only after the gate do the gm dependencies come out, each removal in its own commit. The CLI prompt lists the original verbs only; the kernel verbs run in both modes, and the MCP tool list describes them to the model.
- Search (phase 2, gm agent 2026-11-02): `search` ranks the lines of git-tracked text files by BM25 (k1 1.2, b 0.75), and an identifier also matches its camelCase or snake_case parts. `grep` finds text by literal (default), regex, or word (a whole identifier), with optional ignoreCase and limit. Both are read-only and need no path, so they run beside writes; a result can show a file as it was just before a concurrent write. Files are read only if they are tracked, not symlinks, inside the workspace, text (no NUL in the first 8000 bytes), and at most 1 MB; each file is re-read only when its mtime or size changes. Known limits: a regex runs without a timeout, so a pattern with catastrophic backtracking blocks the server (patterns are capped at 200 characters); BM25 can rank a call site above the definition of a symbol that both lines contain; a workspace that is not a git repository is refused. callers and impact parse with acorn 8.18.0 (joint decision, 2026-11-02). Reason: the gm agent's phase plan (2026-11-02), phase 2.
- Events over polling (user direction, 2026-11-01): `job_status` with `waitMs` waits on the job's completion event, the promise that settles when the process exits, with one deadline timer. It no longer re-reads the status file every 100 ms. Witness, run 2026-11-01-19-05-04-223331: job `evjob` (`sleep 2`), then one `job_status` call with waitMs 10000. The job ended at seq 35 and the reply came at seq 36, 0.347 ms later, in one call. The scripted measurement before the change had a 9.5 ms gap with 100 ms polling, and six calls for the same job.
- Long-horizon scripted measurement (gm agent item 3, no API calls): `/tmp/gm-scratch/gm/longrun/drive.mjs`, run `/tmp/gm-scratch/gm/longrun/run-1793560405886/runs/longrun`. 1000 read_file calls gave 2002 events at the time of the queries. The log is 547700 bytes, which is 273.6 bytes per event. The 1000 reads took 634 ms, which is 0.63 ms per call. query_log medians of 7 calls each: a kind filter (kind result, first page) 3.14 ms; a time window (the middle 100 ms of the run) 4.89 ms; a cursor page near the end (after the last seq minus 300, kind result) 4.19 ms, with next 1790 after seq 1702; and no filter, the first page, as a baseline, 4.70 ms. This is a read-only scripted workload. It is not a long-horizon PRD workload, so the numbers give the log's cost, not a model's.
- git_rm verb (added to fix a missing verb, the owner's rule, 2026-11-01): `git_rm` removes the given workspace paths from the disk and the index with `git rm`, so the removal is staged, and git_commit commits it through the gate. Witness, scripted in a throwaway repo (`/tmp/gm-scratch/gm/gitrm/run-1793561647151`): `git_rm` of `a.txt` returns ok, the file is gone from disk, `git status` shows `D  a.txt`, and `keep.txt` is untouched. `git_rm` of `.` is refused.
- Long-horizon witnesses (scripted, `/tmp/gm-scratch/gm/longhorizon/drive.mjs`, run `run-1793560605024`, fresh directories). W1, recovery: a `git_push` to a bare origin whose pre-receive hook sleeps 15 s was killed with SIGKILL after 3 s. The restarted worker's next_context carries a recovery note at last seq 4 that lists `seq 3 git_push`, and the log has `restart` then `recovery` events. W2, repeated id: `read_file` with request id 7 ran, the worker was killed with SIGKILL, and a worker restarted on the same run answered id 7 with the original text. The log has one `duplicate` event and one action with rpcId 7. W3, job lifetime: a `sleep 10` job with `--job-lifetime-ms 2000` was killed at its lifetime and logged as `job-killed` with reason lifetime and lifetimeMs 2000. Its state is killed, and the next next_context names `slow`.
- Commit gate witness (the live session's run, started 19:09:21 UTC): the passing commit is `1e40fcb`, with its git_commit result at event 39, and all four checks pass. A refusal for a bad doc path is event 49: `DESIGN.md: src/no-such-module.mjs` is missing, the docs check fails, and the commit is refused. The probe line was then removed before the next commit. The gate costs about 0.4 s per commit on this tree: syntax 139 to 185 ms, ascii 6 to 7 ms, docs 6 ms, smoke 179 to 245 ms.
- Driver rule (gm agent decision, 2026-11-01): a driver never deletes its own evidence directory on start. Each start makes a fresh directory, stamped with the start time, and cleanup happens only after the witness is recorded and the path is not in KEEP. Witness: the `caps` driver started twice, giving `/tmp/gm-scratch/gm/gmnc/caps/work-1793559853214` and `work-1793559857423`. Both survive, each with a 38-event log, and both runs read 16 pages that concatenate to the file. The other drivers were patched the same way: `poll`, `restart`, `search`, `checks`, `kernel`, `supervisor-test`, `replay-test` and `concurrency`.
- query_log cap (gm agent decision, 2026-11-01): a reply holds at most 50 events and stays within 20000 characters once serialized, because the reply escapes the JSON it carries. When events remain, `next` is the seq of the last event returned, and the caller passes it back as `after`. Witness, run 2026-11-01-18-39-35-820e47: `kind` restart, page 1 has 50 events and 6872 characters, with next 469. Then `after` 469 returns the last 4 events, seqs 473 to 537, with no next. `kind` result, page 1 has 48 events and 19949 characters, with next 118. Then `after` 118 returns 29 events, seqs 121 to 188, and 19836 characters, with next 188.
- Debug verbs (my item 6): `query_log` takes `kind`, and `fromMono` and `toMono` for a time window in monotonic milliseconds, with `js` optional. Live witness in run 2026-11-01-18-39-35-820e47: `kind` restart returns only restart events, and `kind` tools with a window of 100000 to 1000000 returns the tools events at seqs 258, 267, 299, 313, 317, 333, 359, 363, 367, 371, 417, 421 and 425. A CLI replay, `node src/cli.mjs replay --run <id> [--workspace <dir>]`, reads the run's task.json and its recorded reply events, and runs them through the scripted model in a new run. Every event of the replay carries `replayOf`, so the log marks the replayed events. Witness: the default scripted run `2026-11-01-18-59-28-24c04d` replayed as `2026-11-01-18-59-28-6d23f3`, with 6 of 6 results equal (none differs) and 23 of 23 replayed events carrying replayOf. This is a harness test only. A replay reproduces the tools, not the model's choices.
- Concurrency on and off (my item 5, scripted, `/tmp/gm-scratch/gm/concurrency/drive.mjs`): four independent `fetch` calls go to a local server that answers after 500 ms, three trials per arm. On (`--max-inflight 8`): median wall 549 ms, maxInFlight 4, idleMs 5.7. Off (`--max-inflight 1`): median wall 2042 ms, maxInFlight 1, idleMs 5.8. Runs: `/tmp/gm-scratch/gm/concurrency/work/run-on-1` to `run-on-3` and `run-off-1` to `run-off-3`. Idle time barely moves, because the summary counts idle only while no call or model is in flight, and the calls overlap rather than wait. The on arm cut wall time by about 3.7 times on this task.

## gm serves gm from /workspace/gm (2026-11-03)

Finding: the user-level gm entry in /config/.claude.json runs tools/relay.mjs with no --workspace, and the relay defaults to the directory the host started it in (tools/relay.mjs line 23). A session started in /workspace/gm therefore served /workspace/gm: its git, row and unknown verbs acted there (gm.project = /workspace/gm), and gm.git_status ignored its cwd argument. Witness: run `2026-11-03-18-22-23-3fb0a8`, actionSeq 6 (git status) and actionSeq 32 (pathspec error).

Decision: the project entry projects["/workspace/gm"].mcpServers.gm in /config/.claude.json passes --workspace /workspace/gm. It is scoped to that folder because the user-level entry is shared by every session, and a global --workspace would retarget the others. Check: `claude mcp get gm` run from /workspace/gm reports Scope Local, Connected, and Args ending --workspace /workspace/gm. Witness: run `2026-11-03-18-36-23-a23c77`, actionSeq 48 (the write, which left every other key unchanged) and actionSeq 52 (the CLI). Backup: /config/.gm/claude.json.bak-2026-11-03. A session already running keeps its binding until it restarts.

## SOTA levers checked against gm (2026-11-03)

Decision: research/sota-improvements-2026-11-03.md records the deep-research levers checked against gm code. The search default is unchanged. Dependency closure stays a candidate until the natural-language witness (row unknown-dep-closure-natural) beats plain search at a matched file budget. The run said gm has vector RRF; that was wrong, since gm search is BM25 only. Witness: run 2026-11-03-19-38-52-ff0729, actionSeq 104 (research/dep-recall/measure.cjs: plain top-10 recall 0.15; closure 0.97 with the queried function as an anchor, 0.52 without).

## Owner answers on the open rows (2026-11-04)

- Browsers may close (row `unknown-mw29a63z2661`): owner decision. The agent may close browsers from the agent side, the default and the adopted ones included. The page rule still holds: a worker acts only on pages it opened. CLAUDE.md invariant 12 is the owner's file and is not edited here; it still says to leave the shared browser as found, so the owner reconciles the two.
- Events wait on a row add (row `unknown-mw29a6424ad2`): owner says yes if it helps. Decision: an added row (`prd_add` or `unknown_add`) wakes an open `events --wait`, because a new question or PRD is what the owner loop has to act on. The row stays open until the change lands.
- pw gate as the default (row `unknown-mw29a63ve31c`): owner decision. The pw gate is an MCP tool in gm's client, so codemode reaches it as `gm.playwriter_*`, the same verb names as today. It is set up as the default in `defaults/mcp.json`, pinned to `github:AnEntrypoint/pw#c318773`, the tip of origin/main and the commit this machine's checkout runs. The `v0.1.0` tag lacks four gate commits, so it is not the pin. oscraft is not switched by this change. The machine layer `/config/.gm/mcp.json` still points at `/workspace/pw` with `PLAYWRITER_NO_SANDBOX=1`; the sandbox setting is not a default and stays local. Not verified live: a run of the pinned package would start a second gate for this project.


## Dependency closure, natural-language witness (2026-11-03)

Decision: the search default is unchanged. On 15 functions, with descriptions written from their code, closure recalls 0.66 of the callee-defining files against 0.29 for plain search at the same file budget (research/dep-recall/natural.cjs, run 2026-11-03-19-38-52-ff0729, actionSeq 165). The sample is small and the queries are the author's own, so an opt-in closure waits for the broader witness in row unknown-dep-closure-natural. The name-query witness (research/dep-recall/measure.cjs) is not used for the decision, because the queried function is its own anchor.


## playwriter on each install (2026-11-03)

Question: is playwriter set up on every gm install the way it is on this machine? No. Three things differ.

- Each gm checkout runs the shipped default: `npx -y -p github:AnEntrypoint/pw#v0.1.0 playwriter-project` with telemetry off and no sandbox flag, from `defaults/mcp.json`. Setup registers only gm with the host (`setup.sh` printed add-mcp commands for gm alone until the 2026-11-09 cutover, which made it print the former install.sh), so the worker is the only thing that starts playwriter.
- This machine adds a layer through the `--mcp-config` file of its gm registration (`/config/.claude.json` points it at `/config/.gm/mcp.json`). That layer runs `/workspace/pw/bin/playwriter-project` with `PLAYWRITER_NO_SANDBOX=1`. The code matches the pinned tag: `git diff --stat v0.1.0 HEAD` in `/workspace/pw` lists only `docs/index.html`.
- The predecessor gm (`/workspace/gm`) installs no playwriter. Its install script and its gm-install.js (since removed from the tree) do not name it, and only `.gitignore` names `.playwriter/`.

Decision: the shipped default does not set `PLAYWRITER_NO_SANDBOX`. It turns off Chromium's sandbox on every platform, and pw documents it only for Linux containers. README.md shows the layer that sets it. The owner may reverse this.

Witnesses (run 2026-11-03-19-43-51-791ac8): actionSeq 6 and 8 (defaults/mcp.json; `/workspace/pw` HEAD caab629 equals origin main), actionSeq 15 (pw sandbox handling at README:17 and bin/playwriter-project:156-170), actionSeq 23 (tag v0.1.0 handles the flag; package.json identical to HEAD), actionSeq 35 (setup.sh registers gm only), actionSeq 41 (the --mcp-config layer; no `.gm/` directory in the workspace).

## gm.grep on a single file (2026-11-03)

Friction: `gm.grep({ pattern, root })` with `root` set to one file path returned `output: undefined` with no error, while a directory root works. An agent that reads that as "no matches" can conclude the text is absent. Seen in run 1709854-10504510 (actionSeq 172, reading uhh AGENTS.md; read_file worked).

Decision: no session named `gm` is in ListAgents, so the owner decides. The verb should search a single file, or fail with a clear error, and should not return undefined. The owner may reverse or refine this.

## Dependency closure, blind witness (2026-11-03)

Question: does one-hop dependency closure help natural-language search? The earlier witness (15 descriptions written by the author, research/dep-recall/natural.cjs) let the described function's own hit anchor the closure, so its callees were credited by construction. This witness uses descriptions the author did not write, and reports the closure both ways.

- Units: all 35 top-level functions of gm src/ that call a function in another file, and 60 units sampled evenly from the 283 such functions in gm-mcp/src/ (the predecessor's MCP server). A name defined twice is excluded, as in research/dep-recall/units.cjs.
- Descriptions: three child writers (general-purpose agents) each read a share of 95 snippets. A snippet is the first 50 lines of one function, with the function's name replaced by FN. Each writer wrote one description per snippet from the code alone. Checked in run 2026-11-03-20-14-53-70d7da, actionSeq 203: 0 missing, 0 non-ASCII, 0 names leaking. The writers could not read skill://gm/SKILL.md (no ReadMcpResourceTool in their sessions), so the gm rule for subagents was not met for them; their output is text only. The descriptions and the unit map are in research/dep-recall/blind/.
- Measure (research/dep-recall/blind-measure.cjs, actionSeq 101). Mean recall of the callee-defining files, at the file budget that the closure itself reaches:

| corpus | plain at budget | closure, unit excluded from anchors | closure, unit allowed as anchor |
| --- | --- | --- | --- |
| all 95 | 0.235 | 0.398 | 0.476 |
| gm (35) | 0.384 | 0.508 | 0.631 |
| gm-mcp (60) | 0.147 | 0.333 | 0.386 |

- Production (research/dep-recall/production-check.cjs, run through gm.run_shell, actionSeq 246): the shipped search with closure true over the same 95 descriptions gives plain at budget 0.236 and closure 0.471, with 2.07 files added on average (gm 0.388 against 0.617; gm-mcp 0.147 against 0.386). The shipped verb sees the described unit's own hit when it is among the top 10, so its figure sits near the all-anchors column, as designed.
- Reading: at a matched file budget, closure recalls more callee-defining files than plain search in both repositories and in every column. The excluded column is the lower bound with the unit's own hit removed. The production column is what a search returns.
- Shipped: search takes closure (default false). Its closure rows read `path:line closure text`, at most 20, one for each JavaScript file that defines a function called from a top-10 hit and is not itself a top-10 file. src/closure.mjs parses the tracked JavaScript with acorn, the one runtime dependency, and caches the definitions by file digest. The definitions come from every tracked JavaScript file of the searched root; the measurement used src/ and gm-mcp/src/ only, so the production corpus is wider.
- Live check (gm.search with closure true and root /workspace/gm, actionSeq 258): 11 lines, one closure row, src/log.mjs:227 closure export function readEvents(file). The gate passes after closure.mjs is listed in src/worker-modules.json, which the workers check requires for every module the graph reaches.
- Limits: 95 units from two repositories; the descriptions come from three writers, not from users; the corpus moves as src changes, so each number holds only for the corpus it was measured on. In this session the gm server serves /workspace/gm, so gm.search needs root to reach gm.

## MCP features against gm, after the 2026-07-28 research (2026-11-03)

Research: deep-research workflow wf_226cee04-a18 (MCP protocol features): 20 sources, 25 claims verified, 20 confirmed, 5 refuted. The refuted claims are not used. Caveats from the run: the 2026-07-28 revision was current on 2026-11-03, and the release-candidate dates conflict across sources.

What gm declares and does (src/connect.mjs CAPABILITIES; src/mcp.mjs):

- tools, prompts and resources each declare listChanged: true. No subscribe, tasks, logging or completions capability (as of this section; superseded by item H in "MCP protocol features A to I (2026-11-04)" below and by subscriptions/listen).
- It negotiates 2025-11-25 and accepts 2025-06-18. Any other asked version gets 2025-11-25 back (src/mcp.mjs, the initialize reply).
- It serves server instructions (src/connect.mjs), the prompts gm and gm-continue, the skill:// resources, and an empty resources/templates/list.
- It sends notifications/progress for long calls and handles notifications/cancelled.
- It uses none of: roots/list, sampling/createMessage, elicitation/create, completion/complete, logging/setLevel, resources/subscribe, tasks, InputRequiredResult (gm.grep of src, no match).
- It sends no list_changed notification. Its tool, prompt and resource lists are fixed at connect, so the declared flags do not claim a change that does not happen. If a list starts to change, the notification must be sent.

Client facts from https://code.claude.com/docs/en/mcp (fetched 2026-11-03; 100000 of 155688 characters read):

- Elicitation: elicitation/create is served only in interactive terminal sessions, and roots/list everywhere. A non-interactive session cancels a task that requests input.
- Tasks: supported in public beta from Claude Code v2.1.304.
- list_changed: an interactive session refreshes the lists from that server; with -p and in the Agent SDK only the tool list is refreshed.
- Streamable HTTP is supported. SSE is deprecated. Resource subscriptions, the Multi Round-Trip pattern by name, and server instructions are not stated.
- The v2 runtime is built on TypeScript SDK 2.0, which adds protocol revision 2026-07-28.

Decisions (owner decisions where marked):

1. No protocol upgrade now. gm negotiates 2025-11-25. The 2026-07-28 revision removes sessions, which bears on the run-per-connection model, and the research caveats need a fresh read of the spec before a change. OWNER DECISION. Risk not tested here: a v2 client may ask for 2026-07-28, and gm then answers 2025-11-25. No v2 client is installed to check the handshake. Superseded by Owner decisions on the five open questions, 2026-11-06.
2. No elicitation. A question mid-call would hold the run open on the user answer, and the run model records a question as a row instead. Interactive-only in Claude Code. OWNER DECISION if wanted.
3. No tasks. gm already runs long work as background runs (run_code past its budget, job_start), and the Claude Code task support is public beta. Revisit when it leaves beta.
4. Roots, sampling and logging: gm uses none, so the 2026-07-28 deprecations need no migration.

Witnesses (run 2026-11-03-20-34-41-82fd69): actionSeq 6 (capability and version grep of src), actionSeq 12 (client-feature grep of src, no match); the Claude Code docs read above.

## playwriter through gm, live test (2026-11-04)

Question: do gm's `gm.playwriter_*` verbs work on this machine, and does the shipped default start here without `PLAYWRITER_NO_SANDBOX`?

- Shipped default, from `defaults/mcp.json`, started with `PLAYWRITER_NO_SANDBOX` removed from the environment. It connected with two tools: `playwriter_execute` is listed, and `playwriter_reset` is skipped by the entry's `deny`. Witness: `/tmp/gm-scratch/deny-probe/default-probe.mjs`, run in this session, gave `{"problems":[],"has_execute":true,"has_reset":false}` with a `mcp-tool-skipped` log (reason `the server entry denies it`). The Ubuntu `/usr/bin/chromium` wrapper adds `--no-sandbox`, so the default starts here without the flag.
- Through gm (run `2026-11-03-22-40-50-654010`): an isolated context from `context.browser().newContext()` opened one data-URL page, read its title and heading, and closed the page and the context in a `finally`. It returned `{"title":"gm-pw-test","heading":"hello from gm","pagesInDefault":1}`. The default context listed only `about:blank` before and after.
- Defect fixed: the default exposed `playwriter_reset`, which recreates the CDP connection and resets the context that every worker shares. `defaults/mcp.json` now sets `"deny": ["reset"]` on the playwriter entry, and `startMcpClients` in `src/mcp-client.mjs` leaves a denied tool out before its verb is registered. Witnesses: the fake stdio server with deny gave `has_reset: false` and a skipped `reset`; without deny it gave `has_reset: true` (`/tmp/gm-scratch/deny-probe/test2.mjs`).
- This machine's user layer, `/config/.gm/mcp.json`, got the same `deny` entry. The previous file is kept at `/config/.gm/mcp.json.bak-2026-11-04`. A session already running keeps its tool list, so `playwriter_reset` disappears only after that session restarts.

## read_file cuts report themselves (2026-11-04)

Finding: `read_file` cut a file at 20000 bytes and returned `truncated: false`. Reading DESIGN.md (30495 bytes, run `2026-11-03-22-40-50-654010`) returned 19766 characters with no sign of the cut, so an agent could take the cut for the end of the file.

Decision: a cut page carries `truncated: true`, `totalBytes` (the file size) and a `hint` that names the `offset` and `limit` of the next page. `cutNotice` in `src/tools.mjs` sets them on every reply path: lines, chars, the long-line cut and the end of the file (commit `35f2729`). The `read_file` description in `src/mcp.mjs` names the three fields.

Witness, taken before this section was appended: a whole read of DESIGN.md gave `truncated: true`, `totalBytes: 32351`, `hint: "pass offset: 39 and limit: 88 to read the rest"`, and 19766 characters. The page at `offset: 39, limit: 88` gave `truncated: false`, `next: null` and 12585 characters. 19766 + 12585 = 32351, so the two pages cover the file.

## git verbs honor cwd (2026-11-04)

Finding: `gm.git_status({ cwd: "/workspace/gm" })` returned the status of `/workspace/gm`, the checkout this session is bound to. The git verbs ignored `cwd`.

Decision: every git verb takes `cwd`. A relative `cwd` resolves against the workspace root, and a `cwd` outside a git repository is refused. A call with no `cwd` behaves as before. The fix is commit `d8e838a` (`src/git.mjs`), and the `cwd` sentence is in each verb description (commit of this section).

Witness, run `2026-11-03-22-40-50-654010`: `gm.git_status({ cwd: "/workspace/gm" })` gave `## main...origin/main`, which matches `git status --porcelain=v1 --branch` in gm. `gm.git_status({ cwd: "/tmp" })` gave `{"ok":false,"error":"cwd /tmp is not inside a git repository"}`. `gm.git_log({ cwd: "/workspace/gm", count: 2 })` gave `d8e838a` and `cec628b`. `gm.git_status({})` still reports the `/workspace/gm` submodules, because the session binding is unchanged until the session restarts.

Not tested: `cwd` on the write and network verbs (add, rm, commit, push, fetch, pull, ci_status), and the commit gate in a repository other than gm.

## job_status returns plain fields (2026-11-04)

Friction, seen in deoxidene-06 (run 2026-11-04-06-33-34-2c4415): `job_status` returned the state and output as one JSON string in `output`, with the log path and a 2000-character tail inside it. Reading a finished job's full output took a second read of the log, and run_code encoded the string again.

Decision: `job_status` returns plain top-level fields: `state`, `exitCode`, `signal`, the job's own fields (`job`, `command`, `pid`, `startMono`, and `reason` when set), `output` (the last 20000 characters, or with `offset` the 20000 characters from it), `total`, `truncated`, `offset`, `next` and `logPath` (the job output file, null for a background run). The `offset` page had the same JSON-string shape and now has the same fields. Callers: grep of gm finds no code that parses the JSON string. src/bench.mjs only issues the call, and skills/gm/SKILL.md reads `.state`. Cost: the log records each call's output, so a polled job logs up to 20000 characters per poll.

Witness: scripted run 2026-11-04-06-45-51-e8951a (job `short`: state exited, exitCode 3, output "alpha\nbeta\n", total 11, next null, logPath set). Live run 2026-11-04-06-33-34-2c4415: job `shapecheck` in one job_status call, and job `bigcheck` (25000 characters): the tail is 20000 characters at offset 5000, and offsets 0 and 20000 give pages with next 20000 and null.

## CLI run log under --workspace (2026-11-04)

Friction, seen in scripted run 2026-11-04-06-45-51-e8951a: `gm run --workspace <dir>` wrote the run to `/workspace/gm/runs/`. The CLI set the run directory to gm's own `runs/` (`RUNS` in src/run.mjs), while the MCP server already writes `<workspace>/runs/<id>` (the default `--run-dir` in src/mcp.mjs). `--workspace` set only the tools' root. No decision records the CLI's choice, and the MCP server disagrees with it, so it is treated as a defect.

Decision: `run` and `replay` write the run to `<workspace>/runs/<id>` (src/cli.mjs). `query`, `events` and `replay` take `--dir <run dir>`, or `--run <id>` under gm's `runs/`. `bench` reads the runs it made in its own scratch workspace (src/bench.mjs). `doctor` still reports gm's own `runs/`. Cost: a run started with `--workspace` is found by `--dir`, not by `--run`; the run prints its `log:` path for that. Runs written before this change stay in gm's `runs/`.

Witness: scratch run 2026-11-04-06-50-52-2f35a2 with `--workspace /tmp/gm-scratch/friction1/ws` wrote `/tmp/gm-scratch/friction1/ws/runs/2026-11-04-06-50-52-2f35a2/log.jsonl`, and the entry count of gm's `runs/` stayed at 764 before and after. `query --dir` on it returned 14 events. `replay --dir` of it wrote `/tmp/gm-scratch/friction1/ws/runs/2026-11-04-06-52-21-e5dd56`, whose 14 events carry `replayOf`. `bench --task writes` finished 12 of 12 runs, and its scratch workspace was removed.

## job_status log bounded to a preview (2026-11-04)

Friction, seen in job `bigcheck` of run 2026-11-04-06-33-34-2c4415: every `job_status` reply was logged in full, so each poll of a job whose output is 20000 characters wrote about 20 KB into the event log, and the next_context feed repeated it.

Decision: the logged copy of a `job_status` reply keeps the first 1000 characters of `output` and `outputChars` for the full length (`loggedFor` in src/tools.mjs, applied where a call is logged in src/mcp.mjs and src/loop.mjs). The caller's return value does not change: a poll still returns the 20000-character page with `total`, `truncated`, `offset`, `next` and `logPath`. The full text stays in the job's output file. query_log uses the same helper, and its rule is unchanged. Trade-off: a reader of the log, or of a next_context feed, sees a preview of a poll, and the feed's `full.bytes` for that event is the logged size, not the job's size. The rest of a job is read from `logPath` or with `job_status` and `offset`. Not changed: run_shell and run_code replies are still logged in full (run_shell up to 200000 characters, src/exec.mjs OUTPUT_CAP). The same rule applies there; it is not part of this friction.

Witness, before (unchanged code): scripted run 2026-11-04-06-50-11-c77781, a job of 25000 characters with four job_status polls. The log is 85864 bytes, and each of the four job_status result events is 20434 to 20435 bytes with 20000 characters of output.

Witness, after: scratch run 2026-11-04-06-51-35-7757c7 with the same replies. The log is 9982 bytes, and each job_status result event is 1470 to 1471 bytes with 1000 characters of output and `outputChars` 20000. The job file `jobs/big.out` holds all 25000 bytes.

Witness, live: run 2026-11-04-06-33-34-2c4415. Its seq 206 and 207 logged 20000 characters, and seq 208 (a page at offset 20000) logged 5000, before the change was loaded. Seq 278 to 281, four polls of job `probe25k` after the change, logged 1000 characters each with `outputChars` 20000. The caller got 20000 characters, `total` 25000, `truncated` true, `offset` 5000, `next` null and exit code 0 in each poll.

## run_shell and run_code log a bounded preview (2026-11-04)

Friction: the event log kept the whole reply of `run_shell` (up to 200000 characters, `OUTPUT_CAP` in src/exec.mjs) and of `run_code` (up to 20000 characters, `OUTPUT_CAP` in src/runcode.mjs). A repeated shell output was written again on each query and repeated in the next_context feed. The job_status change above bounded the same kind of reply.

Decision: `run_shell` and `run_code` join `query_log` and `job_status` in `LOGGED_OUTPUT_TOOLS` (src/tools.mjs). The logged copy keeps the first 1000 characters of `output` and `outputChars` for the full length. The caller's return value does not change: `loggedFor` builds a new object for the log only, and `act` in src/mcp.mjs returns the original result. Every path passes the helper: a top-level run_shell through its handler, a run_code through its act call (src/mcp.mjs), a run_shell inside a body at its code-call (src/mcp.mjs), and the scripted loop through `runAction` (src/loop.mjs).

Witness check, before the change: nothing on the witness or finish path reads a logged reply. `finish` takes the witness from its own argument (src/mcp.mjs, src/tools.mjs). `resolveRow` in src/rows.mjs checks only that the event seq is in the run's log. `review_packet` reads the output of its own event (src/review-tools.mjs), and that verb is not in the set. Replay (`cli.mjs replay`) reads only the model's `reply` events and runs the tools again, so it does not read a logged shell reply.

Trade-off, not fixed here: the next_context feed reads the logged output. src/compact.mjs builds each result's `out` digest (lines, bytes, head, tail, errors, and every line of a failed call) and `full.bytes` from `event.output`. After this change they come from the 1000-character preview, so a failed run_shell whose error lines lie past the preview loses them from the feed, and `tail` is the end of the preview. The caller still received the full reply in its own tool result. A follow-up would compute the digest from the full text when the call is logged. The job-killed tail (`bodyText` in src/tools.mjs) also reads a body's code-call output, so it shows previews. run_shell has no job file, so its text beyond the preview is in no file after the reply.

Witness, before (run 2026-11-04-06-33-34-2c4415, unchanged code): run_shell code-calls seq 318 and seq 325, each of 25000 characters, with JSON event sizes 25311 and 25310 bytes, outputLen 25000 and outputChars null.

Witness, after (same run, change loaded): run_shell code-call seq 344 is 1331 bytes, with outputLen 1000 and outputChars 25000. The run_code action that made it returned callerOutputLen 25000 and exitCode 0. A run_code body that returned 3000 characters logged seq 347 at 1245 bytes, with outputLen 1000 and outputChars 3002 (the reply is JSON, so the quotes add two), and the caller got the whole reply. The byte sizes are Buffer.byteLength of each event's JSON, read by query_log.

Not run live: the scripted CLI path (`runAction` in src/loop.mjs) uses the same helper, and it was not run.

## child run example uses --dir (2026-11-04)

Friction: skills/gm/SKILL.md, in the child-session section, gave `node src/cli.mjs query --run ${childRun}`. `--run` reads only gm's own `runs/` (`runDirOf` in src/cli.mjs), but a child writes its run to `<its workspace>/runs/<id>` (the MCP server, and `run --workspace`), so a child in another workspace was not found.

Decision: the example passes the run directory with `--dir`, built from the child's workspace (named in its brief) and its run id: `query --dir "${childWorkspace}/runs/${childRun}"`. Limit: the example runs `node src/cli.mjs` from the parent's workspace root, so that root must be a gm checkout for the path to exist.

Witness: scratch child run 2026-11-04-06-59-29-be5e7b in /tmp/gm-scratch/childdir-1793775569/ws. `query --dir` on it returned its witness, exit 0. `query --run` on the same id printed `gm: no run 2026-11-04-06-59-29-be5e7b`, exit 1.

## Feed digest from the full output (2026-11-04)

Friction: the event log keeps a 1000-character preview of a `run_shell`, `run_code` or `job_status` reply, and the next_context feed digested that preview. An error line of a failed call past character 1000 did not reach the feed. The caller still got the whole reply.

Decision: `loggedFor` (src/tools.mjs) attaches `outputDigest` to every reply it cuts to the preview. It is the digest of the full output, built by `outputDigest` in src/compact.mjs. The feed reads it through `digestOf`, and `full.bytes` is the full output's size (`fullBytesOf`). An uncut reply is digested from its output, as before. The caller's return value does not change. The digest is bounded: the sizes, the first and last two lines, the first 10 lines that name an error (`moreErrors` counts the rest), and for a failed call the head up to 1000 characters (`more` counts the rest). The same rule covers run_shell, run_code and job_status, because all three pass through `loggedFor`. Trade-offs: a failed reply's logged event grows by its digest; only the first 10 error lines are kept, and the last two lines are always kept; a job_status digest covers the page the reply returned (up to 20000 characters from its offset), not the whole job.

Witness, before (unchanged code), scratch run 2026-11-04-07-03-56-572c09 (CLI with --workspace in /tmp/gm-scratch/digest-fix/ws, scripted run_shell that prints 3042 characters with `ERROR: disk quota exceeded` at about character 3000, exit 1). The logged result event is 1255 bytes with outputChars 3042 and 1000 characters of output. The feed record (feedOf over the log, seen form) has `out.bytes` 1000, a tail that ends in "or", `full.bytes` 1000, and no error line.

Witness, after, same script: run 2026-11-04-07-05-23-c9cef7. The logged event is 2564 bytes with outputChars 3042. The feed record has `out.lines` 127, `out.bytes` 3042, `out.errors` ["ERROR: disk quota exceeded"], a tail that ends in that line, and `full.bytes` 3042. The feed record is 1387 bytes, against 1314 before.

Witness, job_status: run 2026-11-04-07-07-10-3d7858, background job `emitjob` (run_shell with background true, exit 1, 3042 characters), then job_status with waitMs 5000. The logged reply is 2809 bytes with outputChars 3042. The feed record has the error line in `out.errors` and `full.bytes` 3042.

Witness, bound: `loggedFor` called directly in node on a 224000-character failing output of error lines. The logged event is 2764 bytes, 10 error lines are kept, and `moreErrors` is 6990.

Not run live: run_code (the same `loggedFor` call in src/mcp.mjs `act`) and the scripted loop's `runAction` (src/loop.mjs). The Rust port in rust/ (untracked, not touched here) has its own feed in `feed.rs`, and it needs the same rule before cutover. The two 2026-11-04 entries on the preview stay as written; this entry closes the trade-off they name.

## MCP protocol features A to I (2026-11-04)

The owner's request, in the session: "make sure we maximize our use and instructivity of the mcp protocols entire spread of features as effectively as possible in gm". It is taken as the owner's acceptance of the connect-time change in this section.

Decisions of "MCP features against gm, after the 2026-07-28 research (2026-11-03)" that this section changes:
- Decision 4 (roots, sampling and logging not used): logging is used now, through logging/setLevel and notifications/message. Roots and sampling are still not used. Reason: the owner's request, and a host can show a worker restart, a stuck job or an error without reading the log.
- "It uses none of ... completion/complete, logging/setLevel, resources/subscribe": completion/complete and logging/setLevel are served now. resources/subscribe was served then and is removed now: subscriptions/listen is the only subscription surface, and resources/subscribe answers -32601. Reason: the owner's request, and the 2026-07-28 changelog.
- "It sends no list_changed notification": notifications/resources/list_changed is sent when a run ends (its witness becomes a resource) and when a new run opens (its log becomes one). The tool and prompt lists stay fixed. Reason: the resource list changes, and the rule in that section says a changing list sends the notice.
- "resources/templates/list returns an empty list": it returns four templates.
- Decisions 1 to 3 (no protocol upgrade, no elicitation, no tasks) are unchanged. The protocol decision is superseded by Owner decisions on the five open questions, 2026-11-06.

What shipped, by item (src/mcp.mjs, src/connect.mjs, the new src/mcp-resources.mjs, and src/worker-modules.json, which lists the new module). tools/ and skills/ are not changed.
- A. Templates: skill://{name}/SKILL.md, skill://{name}/{path}, run://{run}/log and run://{run}/witness. resources/list gives every served skill file and the current run's log, and its witness once the run has ended. resources/read serves each of them. A run log is read in oldest-first pages of at most 50 events or 16 KB, each page cut at a line boundary, with `_meta` key com.anentrypoint.gmnew/log holding totalBytes, fromByte and truncated. Only the current run is listed; other runs under runs/ are reached through the template and through completion.
- B. Annotations: skill files carry audience assistant, priority 1 for SKILL.md and 0.5 for the rest, and lastModified from the file's mtime. Run resources carry priority 0.5 (log) and 0.8 (witness, audience user and assistant). A tools/call result's `_meta` carries com.anentrypoint.gmnew/run (as before) and com.anentrypoint.gmnew/seq, the seq of the call's action event, which query_log reads. A repeated request id answered from the log carries the same pair.
- C. Progress: run_code reports progress like run_shell, every 5 s, against the request's progressToken.
- D. Structured results: next_context, run_code and finish declare outputSchema, and return structuredContent equal to their text content, the whole reply. A first version carried only the small fields, and the live host then showed the model structuredContent in place of the text: next_context lost its rules and feed, and run_code lost its output. The reply at step 8 of run 2026-11-04-07-53-54-3c7bb2 had only ok, step, run, stepsLeft, maxSteps, total and prefixSha. The whole reply in structuredContent restores what the model saw, at the cost measured below.
- E. The gm prompt's task argument reads: "The task to run. The whole task text is this one argument. Some hosts pass only its first word." Observed 2026-11-04: a /mcp__gm__gm command with words after the first gave the gm prompt the task "make" only, which is the host passing the first word. Not worked around in the server beyond this text.
- F. Logging: capability logging {}, logging/setLevel, and notifications/message at the level of each event: notice for restart, reload, tools-changed and end; info for paused, cancel and job-unstuck; warning for recovery, job-stuck, job-killed and rules-notice; error for error. With no level set, events wait in a queue of 64 and are sent when a host sets a level. The event log stays the record.
- G. Completions: completion/complete suggests the skill name, and the skill file path given the name, for skill:// templates, and the run id for run:// templates. Run ids come from runs/, newest first, at most 100.
- H. Subscriptions: subscriptions/listen is the only subscription surface (native/components/mcp/server.cpp:2223). resources/subscribe and resources/unsubscribe, which this item first shipped, were removed and answered -32601 (native/components/mcp/tests/spec_test.cpp:235). Superseded 2026-11-09: both are served again on both engines and resources.subscribe is declared. The fs.watch and sha256 digest mechanism described for the removed methods is not confirmed for subscriptions/listen.
- I. The connect text gains a resources pointer (RESOURCES_POINTER, src/connect.mjs). serverInfo gains the title "gm run worker", and connectSha covers the title.

Reconnect and gate: CAPABILITIES, the instructions and the title changed. The host reads them once, at connect, so a host reconnects to see A to I. CONNECT_SHA is recorded as 9b707f4390fef8d4e21d4d661e636260ea830e228fddd8c26b5b34924914705f, the value connectSha returns for this checkout.

Measured for D, on the live server (reply bytes as sent):

| reply | text bytes | structuredContent bytes |
| --- | --- | --- |
| next_context | 2461 | 2461 |
| run_code | 68 | 68 |
| finish | 92 | 92 |

Witness run-w4 (wD.jsonl, after the change): each of the three structuredContent objects equals its text, and the seqs are on `_meta` (6, 8 and 11).

tools/list grew from 4756 to 5563 bytes (+807): the outputSchema of next_context is 323 bytes, of run_code 247 and of finish 189. A host reads that once per tools list. Each of these replies goes on the wire twice, as text and as structuredContent. The model's view is one copy, because the host showed structuredContent in place of the text (D above). The served tool list changed, so the tools event's sha changed, and a resumed run logs tools-changed with both hashes. prefixSha did not change: renderTools (src/prompt.mjs) renders each tool's name, inputSchema and description, so outputSchema is outside the prefix hash. The pre-change server and the changed copy both give prefixSha 02c66f270e7b6143590a397210158911ee055a2a689a833cd0f6ed6acb51e75a with no task.

Limits:
- Subscriptions, the log level and the queued notices live in the worker's memory. A worker restart clears them (a src change the relay applies, or an update that changes a worker module), so a host sends logging/setLevel and resources/subscribe again. This follows from where the state is held; it was not witnessed across a live swap. Replaying them from the relay would change tools/relay.mjs, which is frozen, so it is the owner's decision.
- Not witnessed live: job-stuck, job-unstuck, job-killed, recovery, rules-notice, reload, tools-changed and cancel. Their level mapping is in the code, and each needs a run that produces the event.

Witnesses (scratch under /tmp/gm-scratch/mcp-features; drive.mjs writes each request to node src/mcp.mjs on stdin in turn. Each run used a tar copy of this tree, so the shared checkout's workers were not restarted in the middle of a check):
- run-w1 (wA.jsonl): resources/templates/list returned the four templates. resources/list gave run://run-w1/log with priority 0.5. completion/complete for skill name "g" gave ["gm","gm-continue"], and for run id prefix "run-" gave ["run-w1"]. run_code 6 * 7 gave `_meta` com.anentrypoint.gmnew/seq 8 and structuredContent {"ok":true,"actionSeq":8,"truncated":false}. An unknown method logged an error event at seq 12 and a notifications/message at level error. Before logging/setLevel, an unknown tool at seq 11 was queued and sent at the level set. finish gave {"ok":true,"finished":true} at seq 13, then notifications/resources/list_changed, then notifications/message at level notice with kind end. resources/read of run://run-w1/witness returned the finish witness.
- run-w2 (wB.jsonl): prompts/list gave the new TASK_ARGUMENT text. resources/subscribe, then a change to the copy's skills/gm-continue/SKILL.md, gave notifications/resources/updated for skill://gm-continue/SKILL.md. After resources/unsubscribe, a second change gave no notification. run_code with progressToken "p1" and an 11 s body gave notifications/progress at 5 and 10 with messages "running 5 s" and "running 10 s".
- run-w3 (wF1, then wF2, both with --supervised yes): life 1 paused at seq 11 (supervisor ended stdin). Life 2 logged restart at seq 12, and logging/setLevel at notice sent it as notifications/message with kind restart. A repeated request id 5 for run_code was answered from the log ("first", not "second") with structuredContent and `_meta` seq 8.

Left out, and why:
- resources/list does not enumerate every run, because each run adds two entries. The template and completion reach the rest.
- No roots, sampling, elicitation or tasks: decisions 1 to 4 stand.
- No completion for prompt arguments: no argument there narrows a value.

Owner decision open: whether the relay should replay the host's initialize, logging/setLevel and subscriptions to a worker it starts after a swap.

## Structured content carries the whole reply (2026-11-04)

Cause: commit 84f508a (MCP features A to I, 10:11 +0200) returned structuredContent for next_context, run_code and finish with only the fields named in STRUCTURED_FIELDS. The host shows structuredContent in place of the text, so run_code lost `output` and next_context lost its rules, task and feed. The result event still logged the output, so the log and the reply disagreed. Run 2026-11-04-07-55-51-193104 ran the server before 84f508a (tools sha e3b27c9d, now cc60d9) and its run_code replies had output.

Not the trigger: a body that outlives its budget. Witness on a git archive of 84f508a (scratch, driver /tmp/gm-scratch/mcp-features/drive.mjs, input /tmp/gm-scratch/outfix/bg.jsonl): `return 'probe'` gave text output "probe" and structuredContent {"ok":true,"actionSeq":8,"truncated":false}. A body with timeoutMs 1000 that sleeps 3 s gave background body-11, state running. While it ran, `return 'during-bg'` gave text output "during-bg" and structuredContent without output, and after it ended `return 'after-bg'` did the same. Each result event logged its output (seqs 10, 15 and 18).

Fix: structuredContent is the whole reply, as in 9b7ba65 (section D above). Witness on a git archive of 9b7ba65 (scratch, /tmp/gm-scratch/outfix/after): `return 'probe'` gave structuredContent {"ok":true,"output":"\"probe\"","truncated":false,"loads":[],"actionSeq":8}, the background case gave the same as above with output in every run_code reply, and next_context's structuredContent carries rules and the feed. Live, after the update: `return 'live-probe-after-fix'` at actionSeq 39 returned output "\"live-probe-after-fix\"".

Trade-off: each reply is sent twice on the wire, as text and as structuredContent. The model sees one copy, because the host shows structuredContent. The logged preview (loggedFor) is unchanged. The CLI's scripted path builds no MCP reply, so `gm run` cannot show this; it was checked through the MCP driver only.

## Oscraft friction: empty run_code replies, a late next_context, and in-place reload (2026-11-04)

Friction, from run 2026-11-04-07-24-35-be3eb8 (workspace /workspace/oscraft): run_code returned no output for a stretch, trivial bodies included, and next_context was moved to a background task after 120 s on a plain step with no waitMs.

Cause of the run_code friction, from the run log. The server sent every output. Each run_code result logs its output, for example seq 2576 `"output":"\"hi\""` for action 2575 `return "hi";`. The stretch is seqs 2344 to 3092: restart "changed: mcp.mjs" at 08:12:02.897Z (seq 2344) to restart "changed: mcp.mjs" at 08:17:01.330Z (seq 3092). The worker that ran in it had 84f508a, whose structuredContent omits `output` (section above), and the host shows structuredContent. In that stretch the orchestrator probed the reply path: seq 2575 `return "hi";`, 2599 `return { a: 1 };`, 2841 `return "hello";`, and 2898 `throw new Error("probe-output-check")`. Fix 9b7ba65 was committed at 08:18:36Z. Inferred, not witnessed: the restarts at 08:17:01 (seq 3092 here, seq 355 in run 2026-11-04-07-53-54-3c7bb2) loaded the working tree with the fix, because this session's replies after seq 355 carry `loads` and `output`, which the 84f508a subset omits.

The window named in the friction, seqs 3600 to 3640, is not a stall in the log. The run_code results there (seqs 3622, 3629, 3633 and 3638) carry output, with durations of 0.4 to 3.2 s and inFlight 1 throughout.

Cause of the next_context friction: none found in gm. A plain next_context has waitMs 0, so untilPending returns at once (src/mcp.mjs `waitOf` and `untilPending`); its access is NO_PATHS, which is free (src/mcp.mjs); a call waits only while 8 are active (`drain`, maxInflight). The run log has 11 next_context results, the slowest 143.232 ms (seq 2359, action 2350, issued 0.8 s after the restart at seq 2344). No 120 s constant reaches next_context: the only 120000 in src is GIT_TIMEOUT_MS (src/git.mjs), and tools/relay.mjs and tools/core.mjs hold no call on a timer of that length. src/mcp.mjs (the comment at line 147) says a host cuts a call that runs too long, but no measured limit is recorded here. Whether the host backgrounds a call at about 120 s is not verified.

Swaps and the owner's in-place requirement. No swap falls in the friction window: the last restart in the run is at seq 3092. The swaps in the run are seq 2299 to 2300 (213 ms), 2343 to 2344 (175 ms) and 3091 to 3092 (319 ms), each with inFlight 0 at the pause, so no call was in flight. Their cost is elsewhere: each killed background work with reason restart (seq 2294 f2-serve, 2296 witness-tree-server, 2298 fd1-serve-before, 2340 body-2322, a background run with three logged shell calls). tools/core.mjs waits for in-flight calls before a restart (`waitForDrain`, "No timeout"), and it holds host lines in `heldLines` meanwhile. Those holds are not logged.

Leaf reload is in place: the six modules in src/hot-config.mjs (git, rows, fetch, code-ast, wiki-tools, review-tools) reload by a generation bump with no restart. Every other module under src/ still restarts the worker, so the owner's requirement is not met for them. Not built. Options for the owner: (1) keep bodies, jobs and the log in the core, so a worker swap kills nothing, and start the new worker before the old one leaves, routing new host lines to it while the old one finishes its in-flight calls; (2) move singleton state into modules that never reload, so src/mcp.mjs and src/tools.mjs reload by generation bump. Option 1 changes the core and the worker boundary; option 2 touches every singleton.

Witnesses, run 2026-11-04-07-53-54-3c7bb2 (this checkout, live):
- next_context: seq 416 action, seq 417 result, durMs 3.543 (step 10); seq 425 action, seq 426 result, durMs 1.328 (step 11); actionSeq 483, seq 484 result, durMs 3.559 (step 12).
- run_code `return 1;`: actionSeq 418, seq 420 output "1", durMs 80.206; actionSeq 421, seq 422 output "1", durMs 138.175; actionSeq 423, seq 424 output "1", durMs 119.405.
- Structured content for `return 'probe';`, driver /tmp/gm-witness-drv/drive.mjs run against a git archive of 84f508a (node_modules linked): structuredContent {"ok":true,"actionSeq":8,"truncated":false}, with text carrying "output":"\"probe\"". Against HEAD 584f50d: structuredContent {"ok":true,"output":"\"probe\"","truncated":false,"loads":[],"actionSeq":8}.
- In-place leaf reload: a marker IN-PLACE-PROBE-2026-11-04 was added to the review_join description in src/review-tools.mjs. seq 466 action and seq 467 result: the first 80 characters of the description, ending "...them: ea", before the edit. seq 468 `reload`, generation 1, modules include review-tools.mjs, at 08:43:30.188Z. seq 469 action, seq 470 `generation` 8 at 08:43:33.318Z, seq 473 result: the description ends "...its spec changed is unattributed. IN-PLACE-PROBE-2026-11-04." No restart after seq 355. Reverted: seq 478 action, seq 482 result: the description ends "...is unattributed.", and git status is "## main...origin/main".

Change: none to code. Friction 1 is fixed at 9b7ba65 and checked live above. Friction 2 is not reproduced, and no code path holds next_context without waitMs. The in-place reload for every module is recorded above as open.

## Native rewrite: friction and parity status (2026-11-04)

Friction, seen in run 2529320-17406516 (the native rewrite session, workspace /workspace/gmc):
- Shell search was used for two checks (a non-ASCII scan and a worker's search). The rule is INVARIANT 4: search with gm.grep or gm.search only. Both checks were rerun or are covered by the commit gate's ascii step.
- gm.grep refused an argument named `glob` ("unknown argument glob; grep takes pattern, path, mode, scope, ignoreCase, limit, offset, vendor, root"). Agents reach for `glob` by habit. The refusal names the valid arguments, so the call recovers, but the name is a common guess, and a file filter by glob is not offered.
- gm.grep with the default literal mode and `pattern` containing `|` answered "no literal match; matched as regex" and returned the matches. The hint is correct; the default mode is not what a literal search promises. Recorded, not changed.
- A shared /tmp output file was overwritten by another worker's run during this session. Harness output now goes to a path named for the run.

Parity status, native binary build/integ (harness run in this session): 34 of 38 scenarios match, 2 are cutover-expected, 2 differ. The two differences are the order of the job exit event against the run_code result (the Node reference logs the exit before the result in one run and after it in another, so the order is timing-dependent), and seq-only numbering after job_status. ctest of the native tree: 12 of 12 pass. Later in the same session the parity result moved to 36 of 38 match, 2 cutover-expected, 0 differ, with the job exit order matching the Node reference. Trade-off: a run_code body that started a job waits up to 100 ms for the job's exit before its result is logged, so the order is stable; a body that started no job is not delayed. Row removal: prd_delete asks the host for a delete if one exists, else runs git clean (an untracked row file) or git rm (a tracked one), then checks with stat_file. It works only inside a git repository; a host delete primitive would lift that limit. Comments in the native code are removed (INVARIANT 6); the facts that cannot be expressed in code are under "Native notes" in AGENTS.md. Open before cutover: the owner's question on keeping the native rewrite or staying Node-only (row unknown-mw29a63rd40c), and Windows and macOS verification (the CreateProcess branch and CI on those systems are not built or run here).

## Local cutover of the native gm (2026-11-04)

Owner choice: cut over on the local path only, not user-wide. The project entry projects["/workspace/gmc"].mcpServers.gm in /config/.claude.json runs build/integ/native/components/host/gm serve --workspace /workspace/gmc --mcp-config /config/.gm/mcp.json. The user-wide entry is unchanged. Backup: /config/.gm/claude.json.bak-2026-11-04-native-local. A running session keeps its binding until it restarts.

Native playwriter: native/components/playwriter is a stdio MCP client for the configured servers. It serves only the playwriter entry, with the entry's deny list honoured. Node serves every configured stdio server, so that difference stays until the native build needs another server.

Witnesses, through the native binary on scratch workspaces: initialize, tools/list (next_context, finish, run_code), run_code returning 2 and finish. run_code calling gm.playwriter_browsers with action list returned ok with the browsers listed, and no page was opened or closed. Harness 36 of 38, 0 real differences; ctest 13 of 13; leaf tests 15 of 15.

Not verified: Windows and macOS builds, and arm.

## Native gm friction after the restart (2026-11-04)

- read_file on skill:// paths failed in the native server. Fixed: read_file serves the skill text through the same path as resources/read, and gm.read_file({ path: 'skill://gm/SKILL.md' }) returns ok on the live server.
- The task recorded for run 2026-11-04-17-25-06-1edb1f was "we", for the prompt "we restarted, finish all remaining work". The server keeps the full argument when it is sent over JSON-RPC, so the cut happens before the server, in the host's slash-command path. Not verified in host code. Open. Workaround: start the run with a task file (the --task option) or send the task as the first message.
- search and grep without a root need a git repository. /workspace/gmc is not one, and the error reads "git ls-files failed", which does not name the cause. Open: the message should name the workspace and say that it is not a git repository.
- A read of a skill through the verb does not log the skill-loaded event or clear the gm rules, unlike the resources/read path. Open.

Witness: ctest 13 of 13; node --test 15 pass, 0 fail; harness 36 of 38 match, 2 cutover-expected, 0 differ.

## Native MCP client on cxxmcp v1.3.0 (2026-11-04)

Owner choice: the native client is built on an existing SDK, not hand-written. Candidates checked from GitHub on 2026-11-04: caomengxuan666/cxxmcp (MIT, pushed 2026-10-24, release v1.3.0 on 2026-09-15, protocol range 2024-11-05 to 2026-07-28, client conformance 501/501 and server conformance 272/272 against the official modelcontextprotocol/conformance runner, stdio transport), jesspig/modelcontextprotocol-cpp-sdk (MIT, 3 stars, internal conformance tests only), gopher-mcp (Apache-2.0, 153 stars, large), hkr04/cpp-mcp (MIT, protocol 2024-11-05 and 2025-03-26 only). cxxmcp was chosen for the official-runner evidence and the latest-spec range.

Decision: vendored at native/third_party/cxxmcp/ from tag v1.3.0 (commit 9ec050d3269da318380a264d8269f0d904f8aef8), with LICENSE and VERSION.txt holding the tag, the commit and a sha256 per file. Only the stdio path is built; the HTTP and WebSocket transports stay undefined, so cpp-httplib is not needed. Size: 41 files, 1.8 MB, of which nlohmann/json.hpp is 959 KB. This is a new dependency; the rule "no new library without a measured gain" is met by the conformance result and the cost above.

What we keep, because the Node contract needs it and the SDK does not provide it: the layered config reader, ${VAR} expansion, deny and ignore lists, gitignore events, startup and call timeouts, stderr capture, the depth guard, the Windows launch path, the gm.<server>_<tool> verb names, and the mcp-server events. What the SDK does: the handshake, version negotiation, JSON-RPC framing, tools/list and tools/call, and ping.

Witnesses, on build/integ: cmake build clean; ctest 13 of 13; gm_mcpclient_test 52 ok, 0 fail; node --test native/leaves/tests/*.test.mjs 15 pass, 0 fail; a live run_code with gm.playwriter_browsers({ action: list }) through the native binary returned ok with the browsers listed, and the mcp-server connected event carries protocolVersion 2025-11-25.

Parity: the job_start scenario of native/tests/parity/run.mjs now waits for the job to exit inside its body before it returns. Before this, Node logged the job exit either before or after the run_code result, depending on timing, so one run in two differed. The harness now gives 52 of 55 match, 3 cutover-expected, 0 differ on two runs in a row.

Gaps against Node, open:
- The SDK requires capabilities and serverInfo.version in the initialize result. Node has not been checked to accept a result without them.
- The SDK accepts five protocol versions (2025-11-25, 2025-06-18, 2025-03-26, 2024-11-05, 2024-10-07). Both servers echo any of them and both clients connect all five (tools/check-protocol-versions.mjs, 2026-11-09). The earlier "six" was cxxmcp's list, which includes 2026-07-28 and a draft, and is not the SDK's.
- A server killed by a signal reports 128 plus the signal number, not Node text. A spawn failure reports the OS text.
- Windows captures no server stderr. Windows is not built here.
- A server request other than ping gets the SDK method-not-found text.
- A stopped background body is killed in native: `stop_locked` calls `proc::kill_owned` on the body's owner, and the body thread holds a `proc::OwnerScope` (native/components/mcp/server.cpp).
- The default grep scope searches untracked files in native (commit 2706397), and Node searches tracked files only. This is a recorded decision that Node has not yet taken.

## Stopped background fetch: native-ahead row (2026-11-04)

The "log event kinds" row differed by one code-call, from the "run_code background" scenario, not from the lint scenario. The body runs `gm.read_file` and then `gm.fetch` to a server that never answers, and `finish` with stopBackground kills it. Native's fetch runs curl, which the body owns (`OwnerScope` in native/components/mcp/server.cpp and `proc::kill_owned` in `stop_locked`), so the stop kills curl, the fetch returns "curl exited 137", and its code-call is logged after the job-killed event. Node's fetch is in-process with only an `AbortSignal.timeout` (src/fetch.mjs), and `killBody` (src/exec.mjs) kills shells only, so the stop never reaches it and no code-call is logged before end. Node's run_shell in the same body is killed and logged in both trees.

Decision: native-ahead, recorded in native/tests/parity/run.mjs (`NATIVE_AHEAD`, the code-call count and the first-divergence index). Native's behaviour is the deliberate one: a stopped body leaves no network request running and its code-call carries the real outcome. Node leaves the request running until its 60 s timeout, and its code-call would then land after the run has ended. Node is not changed here (it is the reference). If the owner wants Node to match, the Node change is to abort fetch on a body stop, and the row is then removed.

Superseded 2026-11-09: Node aborts the body's fetch on a body stop (trackBodyAbort in src/exec.mjs, used by src/fetch.mjs), so the connection closes within milliseconds on both engines (tools/check-stop-fetch.mjs). The stopped-fetch count row is removed from native/tests/parity/run.mjs; the fetch code-call text still differs ("timed out after 60000 ms" on Node, "curl exited 137" on native). Recorded in docs/PENDING_VALIDATION.md.

## Session round: relay, search, jobs, MCP surface, parity (2026-11-04)

- Relay (40c94df): the relay restarts only when a runtime source changes (leaves dir, skills dir, worker binary), the binary must settle for 250 ms, in-flight calls drain for up to 30 s, and any still open get "the worker restarted before it answered this call; the call may be retried" (native/components/host/include/gm/host/relay.hpp:33-34, relay.cpp:22, 321-360). Before this, restarts dropped in-flight requests; the conformance agent counted 140 restarts in about 30 minutes (reported, not re-measured).
- Search and jobs (6d708a2): gm.grep takes a file root, and its pattern is capped at 200 characters and refused with "pattern must be at most 200 characters; got N", as the verb description states (search.cpp:34). job_start defaults to 300000 ms and caps at 600000 ms (verbs.cpp:33-34); job_status reports timeoutMs, and a timed-out job ends with reason timeout.
- MCP surface (superseded 2026-11-09, see "Restart keeps shell jobs (2026-11-09)" and the item 6 record in docs/PENDING_VALIDATION.md): resources/subscribe and resources/unsubscribe are served again on both engines, resources.subscribe is declared, and an unknown uri answers -32002. subscriptions/listen remains.
- Conformance runner: tools/mcp-conformance.mjs --stdio <program> [args...] runs under tools/check-build.mjs, which prints the count; the count is not kept in this file. Witness 2026-11-09, build/release: "conformance: 83 passed, 0 failed of 83 checks in 24 scenarios". It no longer takes --url, and the official conformance package fixtures are not used.
- Esm: run_code takes format esm or cjs. Left out, the format follows package.json type (type module is esm, anything else is cjs; server.cpp:103-106), so the default is not always cjs. Esm and cjs files load through the QuickJS module loader (quickjs/engine.cpp:144).
- Parity harness (native/tests/parity/run.mjs): the normaliser maps body-<N> (line 262). NATIVE_AHEAD (lines 336-348) accepts the stopped-fetch code-call (a count rule, narrowed in code at line 370 to a fetch to /hang), the instructions text, job_status timeoutMs, and a broad path-based sequence rule (when right === left + 1). Open: the broad sequence rule is weak evidence and can hide real drift; narrow it to the fields one dropped event moves.
- Invariant 4 violations this session, not to be repeated: the lead ran a grep in a shell, and the conformance agent ran find and grep in shells, to inspect leaves test output and list files (session record, not re-checked here).
- Benchmark (re-measured 2026-11-04 on 6d708a2 with a dirty tree, harness /tmp/bench-f8dc6d/bench.mjs; sampled /proc every 50 ms): native gm peak RSS 11.2 MiB per worker and 6.0 MiB for the relay, flat at N = 1, 4 and 8 parallel run_code bodies, against 88 to 99 MiB for the Node reference. CPU for 200 read_file calls (N = 8): 0.09 s native (worker plus relay) against 0.80 s Node. Native threads 3 and fds 5 per worker, against Node 14 and 31. Run-dir bytes about 60 KB per 200 calls on both sides. Open: the native handshake takes 4.3 to 6.3 s wall against 0.22 s for Node with little CPU, so it is a wait, not work. The earlier figures (0.83 s and 8.5 s CPU, 107 MiB, 0.19 MB against 1.0 MB) did not reproduce and are retired.
- Open owner items: grep default (native includes untracked files that git does not ignore; Node is tracked-only); Node tree direction (unknown-mw29a63rd40c); client roots and elicitation (not used). Four untracked owner-question rows in work/rows are left alone until the owner answers.

## Search falls back to a disk walk outside git (2026-11-04)

Friction: a codesearch with cwd /workspace/characters (not a git repository) was refused with error_code empty_universe and asked for refresh: true. That verb is served by the predecessor gm product (the gm-mcp package under /workspace/gm), not by this checkout, which has no codesearch, rg, codeinsight_index or code_index verb. The same refusal existed here for search (BM25) and wiki_search, with the text "search and grep need a git repository: git ls-files failed". grep already walked outside git.

Change: src/search.mjs listedFiles() walks the root (or root/wiki for wiki_search) when git ls-files fails, and refuses only when the walk lists zero files. native/components/search/search_impl.cpp load_tracked() does the same through walk_listing(), with the same skip rules as its grep walk. search and wiki_search descriptions name the fallback.

Witness: Node search, wiki_search and grep on a temp tree with no git repository found the files and skipped node_modules; gm_search_test passes with two new cases (a plain folder is searched; an empty folder is refused); node --test native/leaves/tests passes 15 of 15. The parity harness was not run. Owner item: the codesearch verb in the predecessor gm product still refuses non-git roots, so its fix belongs to the other session named gm (ListAgents was not checked in this run), or to the owner if no such session exists.

## Startup, MCP join and the logged table (2026-11-04)

Friction: the native MCP handshake took 4.9 s, because worker.cpp GatedVerbs::list() waited for the default playwriter MCP server (npx github:AnEntrypoint/pw, startupTimeoutMs 600000) before answering initialize. Fix: the served table no longer waits (initialize and tools/list answer at once; the handshake is 33 to 37 ms), and run_code waits for the MCP servers inside its run_body lambda, which uses the logged VerbTable that server.cpp passes in (worker.cpp). The first attempt skipped the logged table and lost the action and code-call events, and it was caught by the parity harness and fixed.

Trade-off, owner review: a tools/list answered before the MCP servers join omits their tools until tools/list_changed is pushed. State::start_list_watch (server.cpp) polls the tool set and pushes the change when the servers become ready, so the push is poll-based (50 ms doubling to 2 s), not event-driven. The boot tools event is written before the MCP verbs join, so the first run_code call sees the generation bumped once more. Parity excuses are narrow and tied to that boot order: they are native-ahead rows, with index-based event paths and exact seq counts for this run (BOOT_SURFACE_REASON, JOIN_SEQ_REASON, JOIN_GENERATION_REASON in native/tests/parity/run.mjs). They need updating if the boot order changes.

Also in this round: an open call left by a dead process was re-listed by every recovery event (server.cpp boot() and recovery_of). Fix: boot() writes one abandoned event per open call with the reason "abandoned: the worker restarted before it answered", and recovery_of treats it as ended (compact.cpp keeps it). gm_mcpclient_test had a dangling reference to a temporary event vector in test_startup_failure; the message was right, the test was fixed.

Witness: ctest --test-dir build/integ 20 of 20; node tools/mcp-conformance.mjs --stdio build/integ/native/components/host/gm serve --workspace <dir> 56 of 56 checks in 22 scenarios; node native/tests/parity/run.mjs 8 of 75 match, 47 native-ahead, 20 documented-gap, 0 differ. Benchmark on the same tree (see the round section above) is unchanged: 11.2 MiB per worker, flat with N; handshake now 37 ms.

## Auto-update (2026-11-05)

- Release contract: the manifest at the `latest` release of AnEntrypoint/gm, one archive per target, checked against its sha256 and size before anything is replaced. `gm update` runs one check and prints one JSON line. The build version is the CMake cache value GMNEW_VERSION (default `dev`), shown by `gm --version`. serverInfo.version keeps the MCP package version already set, so it is not changed. A dev build never updates by itself. `GMNEW_AUTO_UPDATE=0` turns the background check off; `GMNEW_UPDATE_URL` replaces the manifest URL (tests use file://).
- Swap: the archive unpacks into `.gmnew-staging` inside the install directory, and the replaced items move to `.gmnew-previous`. Every step is a rename that is recorded and undone in reverse when a later step fails, so a failed swap leaves the installed build as it was. On POSIX the executable and the leaves, skills and defaults directories are renamed in place. On Windows the running gm.exe is renamed to gm.exe.old, and gm.exe.old is deleted at the next start.
- Relay: a background thread checks at start and then every 6 hours, and never blocks a request. A staged build restarts the worker through the existing binary-change restart. On POSIX the relay then re-executes itself with the same argv and stdio once no request is in flight. The host connection survives the exec because the file descriptors are inherited. The initialize params travel as `--handshake`, and the run directory as `--run-dir`. Stdin is read with poll and read, and the exec waits for an empty input buffer, so no bytes are lost at the exec point.
- Windows trade-off: the relay process keeps the build it started with until the host restarts it, because a running image cannot be replaced over its live stdio connection. The worker runs the new gm.exe from its next start, and the leaves, skills and defaults directories are read by that worker too. The relay binary therefore changes only on a host restart, which is the rarely-changing relay the release contract asks for.
- Failure is silent and safe. No network, a bad sha256, a size mismatch or a failed unpack leaves the installed build untouched and writes one line to the relay log (stderr, which the host captures). It does not write to the run log, because the worker is that log's only writer and a second writer would break its sequence numbers.
- Install layout: a leaves, skills or defaults directory next to the executable takes precedence over the source tree. A dev build in build/ has none, so it keeps using the source tree.

## Spawn session friction: hung finish, waits that spend steps, late timeoutMs error (2026-11-05)

Reported by the spawn session (run 2026-11-05-06-58-25-6b9460), which runs this gmc build. Open items, not yet fixed:

- finish with a witness was moved to the background after 120 s and did not return. run_code calls hung even for `echo ok` when earlier background tasks had been stopped. Open: whether run_code and finish block while a background run is still open, or after stopped background tasks.
- next_context with waitMs 240000 to 300000 was moved to the background after 120 s. Each such call used a step and returned only "still running", so ten calls took 40 steps. Open: return a progress line, or keep the foreground hold under the host's 120 s limit, so a wait does not spend steps.
- run_code timeoutMs of 400000 was accepted by the call and rejected later as a background-task failure ("timeoutMs must be an integer from 1 to 300000"). Open: reject it in the call and name the maximum.
- Background run_code results return as task notifications after 10 minutes or more. Open: state the expected duration in the job event.
- Live join through the spawn client: a 240 s lease expired before exec ran, and a later 900 s join stalled. Spawn-side, not gm-side. The run_code wrapper gave no progress while it waited.

## Spawn friction fixes and diagnosis (2026-11-05)

- waitMs (fixed, f9cc7f7): kMaxWaitMs is 100000 (native/components/mcp/server.cpp). next_context takes its hold before a step is counted; a hold that passes with nothing pending returns `{"ok":true,"progress":...,"steps":N}` and uses no step (run_started must be true). Witness, gm from build/x64-linux-release on a scratch workspace: `next_context waitMs 2000` took 2001 ms and returned progress with steps 1; `waitMs 240000` took 100002 ms with steps still 1. ctest 21 of 21.
- run_code timeoutMs (already in source, witnessed, no code change): server.cpp rejects a timeoutMs above kMaxTimeoutMs (300000) in the call itself, with "timeoutMs must be an integer from 1 to 300000". Witness: timeoutMs 400000 returned that text at once (1 ms); timeoutMs 300000 ran and returned "ok".
- finish and run_code hang (diagnosed, not fixed in this pass). Reproduced on the release binary with a scratch driver (outside the repo): (a) a background run_code that is stopped with finish stopBackground: true, then a run_code echo, then finish: all returned in ms. (b) finish with a background run open is refused and names the body; stopBackground then kills its shell and finish ends. (c) A plain run_code in a fresh workspace took 10 to 13 s, because the body waits for the default playwriter MCP server to join (npx). Ruled out: stopped background bodies, finish after a stop, and the 'refused while background' path.
- Cause found (not fixed): native/components/mcp/server.cpp serve_stream calls accept() one line at a time, and accept runs the whole tools/call synchronously (handle_line -> route -> call_tool -> act). While a foreground run_code runs, the reader does not read. Witness: a run_code running `sleep 30` (budget 180 s), a notifications/cancelled sent for it right after, then a run_code echo: the cancel was logged as cancel-ignored at +30 s, after the body ended, and the echo started only then. Also, notifications/cancelled for a tools/call is not acted on (route only ends listen streams), so a host TaskStop on a foreground call does not stop it. A call stuck in the MCP join (startupTimeoutMs up to 600000) therefore blocks finish and every other call. Fix direction: read on one thread and dispatch tools/call to workers (max_inflight), and make cancel kill a foreground body through proc::kill_owned. That is a concurrency change in server.cpp and is left as the next item.
- Background results and the expected duration (open, unchanged): the job event does not state the body's expected duration; not changed here.

## Concurrent tools/call dispatch (2026-11-05)

- serve_stream (native/components/mcp/server.cpp) reads every line on one thread. Each line takes an ordered ticket; tools/call runs on a worker thread, other lines run inline. A foreground run_code releases its ticket while it waits for its body, so later calls and notifications/cancelled proceed. Duplicate tools/call ids wait for an in-flight original, then answer from its stored reply.
- notifications/cancelled for a foreground run_code kills its body through proc::kill_owned (cancel_foreground); the body returns "stopped before it returned".
- Witness, release build on a scratch workspace in /tmp: run_code `sleep 60` (id 4), notifications/cancelled for 4 at +3 s, run_code echo (id 5), finish (id 6) with a witness. Replies: id 5 returned "echo-ok" at once, id 6 finished, id 4 returned "the body stopped before it returned ... 0 verb calls completed". Scratch deleted.
- ctest 21 of 21 pass.
- Not covered: session fields rpc_id, trace and call_action_seq are shared, so actionSeq attribution can mix between calls that overlap; next_context waitMs holds do not release the ticket yet.
## Browser idle stop and the server/discover probe, 2026-11-05
- pw 30708f1 (AnEntrypoint/pw): the idle stop no longer stops a browser while an MCP session holds its lease. Before, a batch that waited more than PLAYWRITER_IDLE_MS (default 300000) between calls lost its browser and its tab cookies. test/lifecycle.cjs passes 12 of 12 checks. gm defaults/mcp.json pins it.
- gm connection drop at startup: the host sends server/discover after initialize. src/mcp.mjs answers -32601 (owner decision, not served), and the host drops the connection with "unknown message ID". native/components/mcp/server.cpp serves server/discover. FIXED (2026-11-05): Node answers server/discover the way native does (src/mcp.mjs discover; the reply is resultType complete, supportedVersions, capabilities, instructions and serverInfo). The -32601 reply was the cause of the drop. Protocol 2026-07-28 is still not negotiated (decision 1). Superseded by Owner decisions on the five open questions, 2026-11-06.

## Two binaries: a launcher that updates, and a worker it runs, 2026-11-05

- Decision (owner): the native gm ships as two executables. `gm` is the launcher: it holds the host stdio connection, runs the worker as a child, and does update checks, download, verify and swap for both. `gm-core` is the worker. The host connects once, so an update reloads the worker without a reconnect.
- Today (native/components/host): serve.cpp starts the relay and spawns `gm worker` from current_executable(). update.cpp already downloads and swaps the one binary. Change: worker_argv points at the installed `gm-core`, and update.cpp fetches and swaps both assets. Release and install.sh publish both.
- Node stays the reference tree and is not part of this change. The registration moves to the launcher alone, with no node relay.
- Built (2026-11-05): native/components/host/CMakeLists.txt builds `gm` and `gm-core` from the same sources; serve.cpp runs `gm-core worker` beside the launcher (the launcher itself when no core is installed); update.cpp swaps both (core_executable_name) and refuses a build that has no gm-core; gm-tool package packs both (formerly a Node script) from build/PRESET/native/components/host; scripts/install.sh checks and unpacks both. The asset file names gmnew-<target>.tar.gz and the ~/.gmnew install root are unchanged. Witness: ctest 21 of 21 passed; the packed archive lists gm and gm-core; parity 0 differ (8/75 match, 47 native-ahead, 20 documented-gap).
- Install root and asset names (decision, 2026-11-05): ~/.gmnew and the gmnew-<target>.tar.gz asset names stay. A rename orphans the installed registration at ~/.gmnew/current and the published manifest that running updaters read. The executables inside the archive are gm and gm-core.
- Release publish (2026-11-05): release.yml build jobs had cancel-in-progress true, so each later push on main cancelled the earlier build, and publish (which needs the build jobs and publishes only main's head) never ran for three pushes in a row (runs 42025901271, 42026473986, 42026506719). Build groups now set cancel-in-progress false. Publish no longer stops unless its commit is main's head: with pushes every few minutes the head check skipped every build (run 42027032776 built d534a3e and reported "superseded"). Publish stays serialized by its concurrency group (publish-latest, cancel-in-progress false), so the last queued build publishes last; the tag can move back only if a build finishes out of order.

- playwriter_execute was capped at 60 s: the playwriter entry in defaults/mcp.json had no timeoutMs, so the server default (60000, src/mcp-client.mjs CALL_MS and native mcpclient config.cpp CALL_MS) applied to every call. Set to 300000. A per-call timeout argument is not read by gm; the entry sets the limit.

- playwriter_execute still capped at 60 s after the reconnect (2026-11-05). The running server is the installed native binary, /config/.gmnew/current/gm, and it reads defaults/mcp.json from its install directory, which is the 09:51 release (pin c318773, no timeoutMs). The checkout change in 6130f62 never reaches it. The browser execute also has its own 10 s default (playwriter PLAYWRITER_EXEC_TIMEOUT, or its timeout argument). Workaround for this project: .gm/mcp.json, a per-machine layer restating the entry with timeoutMs 300000 (git-ignored). OPEN: the installed defaults need a release or update that carries the new defaults.

- run_code past its budget names the job in the reply (2026-11-05, spawn-f8 friction). Decision: a body moved to background returns `job` (the id for job_status) and a `hint` in the same reply, in both trees (src/runcode.mjs, native/components/mcp/server.cpp). The result is not in that reply: the budget is lost before the body ends, so the value arrives through job_status (waitMs). Witness, Node (stdio driver, timeoutMs 500, body 1.5 s): `{"ok":true,"background":"body-9","job":"body-9","state":"running","hint":"job_status({ job: \"body-9\", waitMs }) returns its state and, once it ends, its value","logged":[],"loads":[],"actionSeq":8}`, then job_status waitMs 5000: `"state":"exited","value":"\"slow-body-value\""`. Witness, native (same driver, busy-wait body): reply `"job":"body-5"` with the same hint, job_status `"state":"exited","value":"\"slow-body-value\""`. ctest -R mcp: 9 of 9 pass. node --test native/leaves/tests: 14 pass, 1 fail (codeast-wiki-review expects the log date 2026-11-04; the run date is 2026-11-05, not related to this change). doctor exits 1 on the user-level entry (`runs serve`, which does not exist), not on this change.

- Install is a subcommand of the binary (2026-11-05, owner decision: direct write with temp file and rename, re-read before rename). `gm install [--mcp-config <file>]` (native/components/host/install.cpp) writes `mcpServers.gm` into `$HOME/.claude.json` (USERPROFILE on Windows) with the entry add-mcp 2.6.1 writes: `{"command": "<exe>", "args": ["serve"]}`, args extended by `--mcp-config <file>` when given. Other keys are kept. scripts/install.sh and install.ps1 no longer use npx or add-mcp; they download, verify, unpack, then run `<exe> install`. Witness (built binary, temp HOME, then deleted): run 1 printed `registered gm MCP server (user scope) at /workspace/gm/build/release/native/components/host/gm in /tmp/gm-witness-W5o2/.claude.json` and exit 0; the file became `{"numStartups":3,"mcpServers":{"playwriter":{"command":"npx"},"gm":{"command":"/workspace/gm/build/release/native/components/host/gm","args":["serve","--mcp-config","/tmp/x.json"]}}}`; run 2 without the flag replaced the args with `["serve"]` and kept playwriter. ctest: 22 of 22 passed, including gm_install_test (14 checks, temp HOME). The real ~/.claude.json was not touched.

- Setup and troubleshooting facts (2026-11-05). A fresh checkout runs the Node CLI only after `npm install`: acorn 8.18.0 is the one dependency, and without it `node src/cli.mjs` fails with ERR_MODULE_NOT_FOUND (node_modules is git-ignored). The native build needs Ninja: the presets use the Ninja generator, and without it cmake stops with "unable to find a build program corresponding to Ninja". pip is blocked by PEP 668 on this host, so Ninja was taken from a venv. Witness: `npm install` added 1 package; cmake --preset release then cmake --build build/release gave BUILD_EXIT=0; scripted run on 666b253 finished after 6 steps with out.txt holding "gm scripted witness" and the outside read refused.

## PRD status aliases (2026-11-05)

The row store (work/rows/<id>.yml, src/rows.mjs and the rows leaf) writes only open and resolved. prd_list accepts pending as open and completed as resolved, so a row written with those names is listed. Reproduced in a scratch workspace: before the fix prd_list {status:"open"} returned (none) for a row with status pending; after it returns "prd-aaa1 pending pending one". A spoint .gm/prd.yml is not read by gm; gm reads work/rows only.

## run_shell uses bash when present (2026-11-05)

run_shell and job_start ran /bin/sh, so `${PIPESTATUS[0]}` failed with "Bad substitution" (exit 2). Node (src/exec.mjs spawnGroup) and native (proc::shell in native/components/proc/proc.cpp, job.cpp) now run the command through /bin/bash when it exists, else /bin/sh. Witness, Node runCommand with shell true: `echo EXIT=${PIPESTATUS[0]}` before: "/bin/sh: 2: Bad substitution" exit 2; after: "EXIT=" exit 0 (no pipeline, so the value is empty in bash). `false | true; echo EXIT=${PIPESTATUS[0]}` after: "EXIT=1" exit 0. node --test native/leaves/tests: 15 pass; ctest -R gm_proc and -R verbs: pass.

## job_start timeoutMs up to 3600000 (2026-11-05)

A job ended "killed, reason timeout" at the deadline, and the deadline could not be raised past 600000 ms (native) or 600000 (Node, shared with run_shell); the job lifetime (1800000 ms) also capped it, with reason lifetime. job_start now takes timeoutMs up to 3600000 in both trees, the job lifetime default is 3600000, and job_status reports the job's timeoutMs (Node adds it to the status). The default is unchanged: 300000 ms native, 60000 ms Node (the trees still differ there). run_shell keeps its 600000 cap. The "about 236 s" in the report was not found as a literal in src or native; the defaults here are 60000 and 300000.
Witness (live gm server, job witness-400s): job_start timeoutMs 400000 running `sleep 300; echo DONE`; job_status showed timeoutMs 400000 while running, then state exited, exitCode 0, output "DONE\n". ctest -R verbs: pass (cap test now expects 3600000). node --test native/leaves/tests: 15 pass.

## grep hint field and fetch status (2026-11-05)

grep's zero-match and fallback hints were printed as `hint: ...` lines at the top of output. They are now only the `hint` field of the reply (joined with " | "), in both trees: src/search.mjs and native/components/search/search_impl.cpp. The output text is the rows and the footer. The native test checks the field.
fetch returned `ok: true` for every HTTP answer, so a 401 looked like a success. The reply now sets `ok` from the status (2xx), and keeps `status` and the body text unchanged, in src/fetch.mjs and the fetch leaf. Retries read `status` instead of `ok`, so a 408, 429 or 5xx is still retried.
Witness, grep (Node, scratch git workspace /tmp/gm-witness/ws, pattern "plan.aves" against "function planWaves() {}"): output "notes.txt:1 function planWaves() {}\n(1 matches; showing 0 to 1; no more)", hint "no literal match; matched as regex", no line starts with "hint:". Witness, fetch (Node, a local HTTP server returning 401 on 127.0.0.1, scratch server stopped by its PID): status 401, ok false, output "401 12 bytes http://127.0.0.1:<port>/\nunauthorized". ctest -R gm_search_test: pass after build. node --test native/leaves/tests: fetch passes; rows.test.mjs fails from an uncommitted change to the rows leaf by another worker (verbs length 9, expected 7), not from this change.

## Parity: job_status timeoutMs native-ahead accepted (2026-11-05)

The parity harness reported one differ: job_status .result.content[0].text.output.timeoutMs, Node 60000 and native 300000 (the job_start defaults above). The owner accepted it as native-ahead and kept Node's default. The NATIVE_AHEAD entry in native/tests/parity/run.mjs matches only that pair of values. Summary before: "8/75 scenarios match, 0 cutover-expected, 46 native-ahead, 20 documented-gap, 1 differ". Summary after: "8/75 scenarios match, 0 cutover-expected, 47 native-ahead, 20 documented-gap, 0 differ". The five documented-gap rows named by the owner (tools/list, next_context, next_context after finish, mcp tools/list, mcp next_context) stay documented gaps; they were never counted as differ.

## Parked PRD rows (2026-11-05)

A PRD row can be parked: `prd_park({ id, reason })` moves an open row to `parked` and stores `parkReason`; `prd_reopen({ id })` moves it back to `open`. A parked row is not open, so `prd_list` open and the open-row refusal of finish do not count it. Finish is allowed when only parked rows remain open, and its witness must contain each parked id and its reason; otherwise it is refused with the parked rows named. `prd_list` lists a parked row as `id parked title (parked: reason)`, which the native finish gate parses. Both trees: src/rows.mjs, src/mcp.mjs, src/tools.mjs and the rows leaf, native/components/mcp/server.cpp.

Witness, Node MCP server (scratch workspace under /tmp, two rows prd-aaa111 and prd-bbb222 written as yml, git repo with one commit; driven over stdio by a scratch script): park prd-bbb222 returned "prd-bbb222 parked: waiting on owner"; prd_list open returned "prd-aaa111 open First work item"; prd_resolve of prd-aaa111 returned "prd-aaa111 resolved by event 1 at commit 15c0313"; finish with witness "two rows; one parked" was refused with "parked row(s) need their id and reason in the witness: prd-bbb222 (waiting on owner)"; finish with witness "prd-bbb222 parked with reason waiting on owner; prd-aaa111 resolved" returned finished true. Second scratch workspace with both rows open: park, then prd_reopen returned "prd-bbb222 reopened", and prd_list open returned "prd-aaa111 open First work item\nprd-bbb222 open Second work item". The native binary did not link in this checkout (remove_retired_executable is undefined in host, from an uncommitted change to native/components/host/update.cpp by another worker), so the native gate is compiled-checked only in mcp server.cpp by its object file, not run.

## Native parked rows verified and next_context remaining (2026-11-05)

Parked rows, native (commit 6698507 built from git archive HEAD into /tmp, release preset, driven over stdio with `gm serve` in a scratch git workspace): two PRD rows added; prd-mw3joy9jb58a parked with reason "waiting on owner"; prd_list open showed only the other row; prd_list parked showed the parked row with its reason; finish naming the parked id and reason was refused while the other row was open, then allowed after prd_delete of that row; prd_reopen moved the row back and prd_list open showed it again.

`next_context` now carries `remaining: { open: [ids], parked: [ids], jobs: [names] }` in both trees (src/mcp.mjs context(), native/components/mcp/server.cpp context() through remaining_now()). Other replies do not carry it. Witness: a scratch Node and native next_context after one parked and one open row returned `remaining` with open and parked ids, and empty arrays on a fresh run. `node --test native/leaves/tests/*.test.mjs`: 15 pass, 0 fail.

## Resumed connections do not replay rpc ids (2026-11-05)

A resumed run used to seed its reply cache from the log, so a client that reused an id from the earlier connection (2 and 3) got the old reply for id 3 (a run_code output) and its new finish was never run. The log showed the replay as duplicate events at the seqs of the replayed calls. The cache is now per connection: src/mcp.mjs and native/components/mcp/server.cpp no longer seed it, so a repeated id is replayed only while the same connection holds it (in flight, or answered in this process). An action left open by an earlier connection is run again when its id comes back, and the recovery note still names it. Witness, Node, before: resumed id 3 finish returned the cached output FIRST-RUN-CODE and the log had duplicate finish rpcId=3 at seq 11. After: resumed id 3 finish returned finished true, and the log has action finish rpcId=3 at seq 12 and no duplicate. Native after the same driver: action finish rpcId=3 at seq 13, finished true.

## Row verbs accept any existing id (2026-11-05)

prd_park, prd_reopen, prd_delete and prd_resolve accept any id of a file in work/rows that matches a safe filename (letters, digits, dot, underscore, hyphen). The kind of the stored row is checked instead: a park, reopen or delete needs a prd row, and a resolve needs a row of the kind it was called for. prd_add still makes ids that start prd-. Both trees (src/rows.mjs, the rows leaf). Witness, scratch workspace in /tmp, the row module driven with rows DBC-x-1 and ORCH-y-2. Before (HEAD): prd_park DBC-x-1 returned {"ok":false,"error":"id must name a prd row, with an id that starts prd-"}, and prd_resolve ORCH-y-2 returned the same. After: prd_park DBC-x-1 returned {"ok":true,"output":"DBC-x-1 parked: parked for the witness"}, prd_resolve ORCH-y-2 returned {"ok":true,"output":"ORCH-y-2 resolved by event 1 at commit 29ce471"}, prd_list open returned "(none)", prd_list parked returned "DBC-x-1 parked dbc row (parked: parked for the witness)", prd_list resolved returned "ORCH-y-2 resolved orch row". prd_add returned prd-mw3kmz024a3e. prd_add takes no id argument, so it cannot be given a non-prd id. `node --test native/leaves/tests/*.test.mjs`: 15 pass, 0 fail.

## gm update no longer stops at a stale update state (2026-11-08)

Symptom: an installed 6a23dc7-162 answered `gm update` with {"ok":true,"updated":false,"to":"41d1d82-216","status":"installed by another process"} while the release manifest offered de46d25-259, and the relay start check never installed it. Root cause: update_once returned on superseded(state, current_version) (update.cpp, before the manifest fetch). superseded() trusted .gmnew-update.json, which held version 41d1d82-216 (checked_ms 1793973830391, Nov 6 14:03:50Z), newer than the running build. That return wrote nothing, so the state never changed, and every later check (`gm update`, the relay loop, a restart) gave the same answer. The lock and the pid check were not the cause: a held lock returns "another update is running", and no code checks whether gm serve is alive.

Fix: the superseded short-circuit and superseded() are removed (update.cpp). The manifest decides now, through is_newer and the asset digest. checked_recently and the lock are unchanged.

Witness, on copies of the install under /tmp (the real install was not changed):
- Before, installed 6a23dc7-162 with the stale state, `gm update` against a file:// copy of the release manifest: {"ok":true,"updated":false,"from":"6a23dc7-162","to":"41d1d82-216","commit":"","target":"arm64-linux","status":"installed by another process"}. The state file was unchanged.
- Before, relay path (`gm serve` for 75 s, same copy): no update or re-exec line on stderr; version and state unchanged.
- After, `gm update` with this change, built as 2afbbe5-100 on top of 7f15b8e: {"ok":true,"updated":true,"from":"2afbbe5-100","to":"de46d25-259","commit":"de46d258b9725bafb204ad7e5f0eb10c375dd862","target":"arm64-linux","status":"updated"}. The state reads version de46d25-259 and `gm --version` reports de46d25-259.
- After, relay path, build stamped 2afbbe5-100 (auto-update on): stderr "gm relay: updated 2afbbe5-100 -> de46d25-259", then "gm relay: re-executing the relay on the new build"; the re-executed relay reports de46d25-259.
- Without the fix: with .gmnew-update.json moved aside, the 6a23dc7-162 binary `gm update` installs de46d25-259.
- check-build.mjs build/release: "conformance: 83 passed, 0 failed of 83 checks in 24 scenarios", "check-build: gm stamp 2afbbe5-100 (2afbbe5)", exit 0. Parity (npm ci --ignore-scripts, then native/tests/parity/run.mjs): "23/93 scenarios match, 0 cutover-expected, 47 native-ahead, 23 documented-gap, 0 differ", exit 0. ctest prints "No tests were found!!!": GMNEW_BUILD_TESTS is not wired in this checkout (cmake warns it was not used), so ctest is not a witness here.
- Upstream before this change (7f15b8e) still had superseded() at update.cpp:157 and its short-circuit at update.cpp:447.
- Not covered: a state that names a version the disk does not hold, once the manifest etag or the asset digest matches it, still reports "already current" until the manifest changes. Deleting .gmnew-update.json clears it.

## Update check waits for the stored check time, and re-execs the installed launcher (2026-11-05)

Why the install stayed at 0fd533d-16: the relay's update loop (native/components/host/relay.cpp update_loop) waited a fixed policy.interval (6 h) after each relay start. update_now returns "already current" while the state's checked_ms is less than 6 h old (update.cpp checked_recently), and the wait did not account for that check. The state at /config/.gmnew/current/.gmnew-update.json had checked_ms 09:14:25Z, before the a7e79db-60 release (built 12:51Z), so a relay started at 13:30Z skipped its start check and would next look at 19:30Z. The release a7e79db-60 (tag latest) lists gm-core in each archive (gmnew-a7e79db-60-x64-linux.tar.gz holds gm, gm-core, defaults, leaves, skills), so the package is not the cause. Also, a re-exec used current_executable(), which stays the legacy gmnew file, so a swap would not have started the new launcher.

Fix: next_check_delay (update.cpp) gives the time until checked_ms + interval; update_loop waits that long, with a 10 min floor on a failed or superseded check. The re-exec uses install_dir/gm when that file exists. A swap already installs gm-core, and serve.cpp prefers install_dir/gm-core for the worker.

Witness (scratch /tmp, not the real install): build/release gm copied to a temp install dir with a state of 7 h ago and version empty, GMNEW_UPDATE_URL=file:// to a local manifest for ffff111-99 with an x64-linux archive. Output: {"ok":true,"updated":true,"from":"dev","to":"ffff111-99","commit":"ffff111aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","target":"x64-linux","status":"updated"}. After: install holds defaults, gm, gm-core, leaves, skills, and the state reads {"checked_ms":1793885658820,"etag":"","version":"ffff111-99"}. ctest: 22 of 22 pass.

Not witnessed: the 6 h wait itself (no run waited out the interval), and the install of this machine still has the legacy gmnew name and no gm-core, so it takes a new release or a manual install to apply a7e79db-60 here.

## CI Ninja and the Windows gate (2026-11-05)

- Run 42046550706 (70e4349) failed three of six release build jobs and asan-arm in run 42046550488 at the `seanmiddleditch/gha-setup-ninja@master` step, with `Error: Invalid or unsupported zip format. No END header found` while downloading a Ninja zip from a GitHub release. publish was skipped, so 70e4349 had no release. The action has no retry and pins a mutable branch.
- The GitHub Ubuntu 24.04, macOS 15 and Windows 2025 runner images list Ninja 1.13.2. Both workflows now use `./.github/actions/ninja`, which uses the image Ninja and installs it from the platform package manager only when it is missing.
- build-windows no longer uses continue-on-error. Run 42039533532 (409087f) passed Windows x64 and Windows arm64 build and test jobs, so a Windows failure is now a real workflow failure rather than a hidden one.
- Run 42039533532 (409087f) also passed all four Linux and macOS build jobs and publish, and run 42039533525 passed asan-arm and gdb-arm. Those close the arm64 stack-use-after-scope and monitor-shutdown crashes and the Windows relay fixes.
- pw on Windows is verified in the pw repo: windows-scan run 42044840454 at 54466df passed on windows-latest; pw DESIGN.md records the browser scan (12 of 12 lifecycle checks and a status --json browser scan) and the Windows fixes it needed.
- The 383 MB /workspace/gm/core.60199 was an untracked Chromium core dump (file(1) reported chromium.real), not a gm worker core; it was removed so the shared checkout is clean for updates.


## pw pin follows the Windows-verified build (2026-11-05)

- gm's shipped default had drifted to github:AnEntrypoint/pw#8a59ed7, which predates every Windows fix in pw. pw main at 54466df has the Windows browser scan verified (windows-scan run 42044840454 on windows-latest; run 42044467037 at 47317fa also passed).
- defaults/mcp.json, .gm-new/mcp.json, tools/prefetch.mjs, README.md and AGENTS.md now pin and name 54466df. Older pins in dated DESIGN.md sections are historical evidence and stay as written.
- The pw tag v0.1.0 still points to 8d44415, so pinning the sha rather than moving the tag keeps gm on the verified build without rewriting a published tag.

## Search worker SIGSEGV and .env masking (2026-11-05)

- Symptom: a peer in /workspace/oscraft saw run_code bodies fail with "the worker exited unexpectedly (code 139)". Run 2026-11-05-15-26-19-11e9dd logged recoveries at seq 173, 207, 245, 288 and 678, with up to 19 run_code bodies in flight, each doing several gm.search and gm.grep calls in one Promise.all. The 383 MB core.60199 is a Chromium core (file(1) says chromium.real), not a gm worker core; no gm worker core exists here (apport core_pattern, /var/crash absent). It is still present, untracked, and was not deleted by this change.
- Root cause 1 (concurrency): serve_stream dispatches each tools/call on its own thread and run_code runs its body on another, so one SearchVerbs instance is called from many threads. SearchVerbs::call did its map lookup, insert and erase(searchers_.begin()) at MAX_SEARCH_ROOTS=4 with no lock, and Searcher::search/grep/load_tracked/list mutated files_, tracked_, index_, listing_key_ and listing_ with no lock. A second thread could hold a raw Searcher pointer while the first erased it. Reproduced with the release binary: 16 concurrent run_code bodies on /workspace/oscraft exited on SIGSEGV, with no reply from any body.
- Root cause 2 (cache-hit pointer lifetime): load_tracked built a new std::map named next and assigned files_ = std::move(next) on every call, freeing the old map nodes. build_index stores const FileEntry* and const std::string* into those nodes. When all files were older than STAMP_SETTLE_MS and the key was unchanged, build_index was skipped, so search() dereferenced freed nodes at doc.file->lines[doc.line - 1] and *doc.path. Reproduced with one body doing two identical searches on a small, unchanged git tree: SIGSEGV, no reply.
- Fix: SearchVerbs::call takes std::lock_guard<std::mutex> for the whole call, including the searcher map and the search/grep run, so eviction cannot destroy a Searcher another thread uses. load_tracked now updates files_ in place with insert_or_assign and erases only paths that disappeared, so std::map nodes and the index pointers stay valid on the cache-hit path. No tokenized-text cache was added; the per-entry line cache is unchanged.
- Redaction: gm.search and gm.grep printed whole .env and .env.* lines, including an API key. Both trees now replace the value after the first '=' with <redacted> in every emitted row, keeping path:line and score. A line with no '=' becomes <redacted>. Filenames are compared case-insensitively after splitting on '/' or backslash, so .ENV and Windows paths match. Matching and ranking still use the original text, which is never emitted. Applied in native/components/search/search_impl.cpp and src/search.mjs.
- Tests: native/components/search/tests/search_test.cpp adds a settled-tree repeated search, 8 threads of 8 rounds of concurrent search/grep over 6 roots, and dummy .env/.env.local masking checks. native/tests/parity/run.mjs adds dotenvPass, which asserts masking on both the Node reference and the native worker and prints the masked row. Dummy values only, never a real key.
- Witness: cmake --preset release -DGMNEW_BUILD_TESTS=ON, cmake --build build/release, ctest --test-dir build/release --output-on-failure: "100% tests passed, 0 tests failed out of 22". gm_search_test prints "search tests passed". ASan gm_search_test (env -u LD_PRELOAD) prints "search tests passed" with no report; ASan worker: sequential 1/1 and 6/6 bodies ok on the small tree. Release worker before the fix: 16 bodies exited SIGSEGV; after: 16/16 ok, replies 18, wall 32.5 s. Sequential after: 1/1 ok.
- Node masking witness (working tree src/search.mjs, dummy .env): "node grep: .env:1 TOGETHERAI=<redacted>", "node local: .env.local:1 LOCAL_ALIAS=<redacted>", "node search: .env:1 0.444 TOGETHERAI=<redacted>", "node masked=true".
- Native masking witness (built worker, same dummy tree): ".env:1 TOGETHERAI=<redacted>", ".env.local:1 LOCAL_ALIAS=<redacted>", "notes.txt:1 0.613 plain notes togetherai", ".env:1 0.444 TOGETHERAI=<redacted>".
- Tradeoff: search and grep now serialize per worker. 16 bodies on oscraft took 32.5 s wall; the old behaviour was unsafe, not faster under a crash. Not verified: Windows/macOS/arm, a TSan race report, the original worker's core, and grep with a file root outside the workspace.




## Update witness against the published release (2026-11-05)

- Release `latest 661f70b-80` was witnessed end to end in a scratch install. The archive `gmnew-661f70b-80-x64-linux.tar.gz` (4,111,858 bytes, sha256 dea7309f36c9044ccc5a067f14455da962a918da0152a803329dfbc8b3d2f380) unpacks to `gmnew-x64-linux/` with `defaults,gm,gm-core,leaves,skills` and 32 entries.
- The published `gm` was copied into a temp install dir with stale state, offered a local file:// manifest advertising `ffff111-81` that kept the published asset file, size and sha256, and run with GMNEW_UPDATE_URL. Output: `{"ok":true,"updated":true,"from":"661f70b-80","to":"ffff111-81","commit":"ffff111aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","target":"x64-linux","status":"updated"}`. gm and gm-core inodes changed, the retired `.gmnew-previous` hashes matched, `defaults,gm,gm-core,leaves,skills` were present, and the state read `{"checked_ms":1793894213456,"etag":"","version":"ffff111-81"}`.
- The same offer to a scratch copy of the published `409087f-77` build failed: `{"ok":false,"updated":false,"from":"409087f-77","to":"ffff111-81","commit":"ffff111aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","target":"x64-linux","error":"the build has no gm"}`. That build looks for `gm-<target>` in the unpacked archive; 70e4349 changed the updater to `gmnew-<target>`. Installs from 409087f-77 or earlier need one manual the former install.sh run before self-update works again.
- The scratch dir /tmp/gm-update-witness-KfK5MX was deleted; the real install, ~/.claude.json and the running MCP server were not touched.

## Bounded next_context events under large child outputs (2026-11-05)

Root cause: feedOf in src/compact.mjs and feed_of in native/components/mcp/compact.cpp measured only the whole 20,000-character feed window. A fresh full event was inserted as the raw log event, so one 16,694-byte read_file code-call or 18,766-byte run_code result could use the whole window and push the parent's real events into compact form. The seven rules, query_log, the row verbs, finish and the run state are unchanged.

Fix: both trees bound every event and compact record shown by next_context to 2,000 serialized characters. boundedItem and bounded_item keep a short head and tail, outputChars, a compact outputDigest and a feedCut marker naming the original size and saying query_log reads the whole event. Long arguments, text fields and digests are clipped too. The log is not modified; query_log still reaches every event in full. The whole window cap stays 20,000 characters. The native test in native/components/mcp/tests/mcp_test.cpp drives a real next_context reply after a large read_file code-call and reads the same event back through query_log.

Witness, ctest -R gm_mcp_test -V: "9: bounded event: seq=7 next_contextChars=925 outputChars=8000 feedCut={\"seq\":7,\"chars\":8203,\"reach\":\"query_log reads any event (after: seq - 1 returns it first)\"} query_logFullChars=8000" and "9: ok   one large event is bounded in next_context and query_log still reaches it"; "100% tests passed, 0 tests failed out of 1". Node feedOf with one 8,000-character output: "{\"eventChars\":855,\"feedChars\":858,\"outputChars\":8000,\"hasDigest\":true,\"hasFeedCut\":true,\"marker\":true,\"logChars\":8000,\"fullEvents\":1}". node --test native/leaves/tests/*.test.mjs: 15 pass, 0 fail. Full ctest in build/compact-check: 21 of 22 pass; gm_runcode_test fails in verbs filter checks from other agents' uncommitted changes to native/components/quickjs/runcode.cpp and native/components/quickjs/tests/runcode_test.cpp, not from this cap.

## gm-continue works on installed-only hosts (2026-11-05)

- Problem: step 1 required `gm-tool continue-setup`, but an installed-only host has no `tools/` directory. The peer install at /config/.gmnew/current has defaults/, gm, gm-core, leaves/ and skills/ only; /workspace/tern has no tools/. The script was not changed and stays read-only. No tools/ directory was added to the install archive, and the Node packager was not changed.
- Fix: step 1 of `skills/gm-continue/SKILL.md` now checks for the script with `gm.stat_file({ path: 'native/components/tool/continue_setup.cpp' })`. It runs that read-only script where present. Where absent it plans from `gm.prd_list({ status: 'open' })`, `gm.unknown_list({ status: 'open' })`, `gm.prd_list({ status: 'all' })` and `gm.unknown_list({ status: 'all' })`, prints the batch count and one `  plan <id>: <title>` line per open row, and reports any other status as a defect. Steps 2-6, the INVARIANT and the seven gm skill rules are unchanged.
- Witness, run 2026-11-05-15-30-50-484992: the installed `gm` served the edited `skills/` from /workspace/gm with `--skills`, a fresh /tmp scratch workspace with no `tools/` directory, and a separate run-dir. `gm.stat_file` reported no setup script and `toolsDir: false`. One dummy PRD was added with `gm.prd_add`; the row-verb plan printed `Batch plan: 1 open row(s), planned before any work starts.` and `  plan prd-mw3r8gmk3fa9: installed-only gm-continue witness`; the status defect list was empty. `gm.prd_delete` returned `prd-mw3r8gmk3fa9 deleted`; `gm.prd_list({ status: 'all' })` and `gm.unknown_list({ status: 'all' })` both returned `(none)`, the row file was absent, and the scratch was removed. No other session's rows were touched.
- The first scratch run was not a git repository and `the rows leaf` removeFile could not remove the untracked row file; the witness scratch was initialized with `git init -q`, after which `gm.prd_delete` succeeded. `skillCheck` passed: `3 skill(s) name only served tools; gm, gm-continue parse as served skills`.
- Not witnessed: a live host still serving the old /config/.gmnew/current/skills/gm-continue/SKILL.md, and Windows/macOS/arm. The validation pointed the installed binary at the edited checkout skills directory; an installed host picks up the served text at its next update/reconnect.

## gm.verbs() filter (2026-11-05)

- Friction: a child agent calling gm.verbs() inside run_code received every verb's full schema; run_code caps output at 20,000 characters, so the result was truncated. One verb or just the names had no cheap form.
- Shape: gm.verbs() is unchanged and still returns every {name, description, inputSchema}. gm.verbs({ name: 'read_file' }) returns only that verb's schema, gm.verbs({ names: true }) returns an array of verb names, an unknown name throws "unknown verb: <name>", and any other argument shape throws a TypeError naming the two forms.
- Both trees: src/body-worker.mjs and native/components/quickjs/runcode.cpp run the same filter. The run_code description in src/runcode.mjs and native/components/mcp/server.cpp names both forms; tools/list served the same 2,777-character description from both trees, with hasFilter=true and hasNameFilter=true. The MCP protocol shape, the seven rules, finish, rows and the compaction window are unchanged.
- Tests: native/components/quickjs/tests/runcode_test.cpp adds test_verbs_filter; tools/mcp-conformance.mjs adds four checks to the run_code scenario (unfiltered, one name, names only, unknown name). Note the conformance suite is now 60 checks in 22 scenarios against the native server; AGENTS.md still says 56.
- Witness, Node server and built native binary, same compact result: {"allCount":42,"allHaveSchema":true,"one":{"name":"read_file","hasDescription":true,"schemaKeys":["type","properties","required"]},"namesCount":42,"namesFirst":["read_file","write_file","edit_file"],"unknown":"unknown verb: no_such_verb"}. allCount and allHaveSchema prove the unfiltered call still returns every schema.
- Validation: node --test native/leaves/tests/*.test.mjs 15 pass, 0 fail; cmake --preset release -B build/verbs-check -DGMNEW_BUILD_TESTS=ON, cmake --build build/verbs-check, ctest --test-dir build/verbs-check --output-on-failure: "100% tests passed, 0 tests failed out of 22". The earlier 95% result came from another agent's half-written compaction change and is superseded. Native conformance: "60 passed, 0 failed of 60 checks in 22 scenarios". Node conformance's four new checks passed: "ok   gm.verbs() still returns every schema", "ok   gm.verbs({ name }) returns one schema", "ok   gm.verbs({ names: true }) returns just the names"; its other 15 failures are the documented native-ahead protocol gaps (resources/subscribe and subscriptions/listen).
- Not verified: Windows, macOS and arm; the tools surface was not run against the filter.

## prd_delete outside a git repository (2026-11-05)

- Root cause: the rows leaf removeFile had no host.delete_file, so it tried `git clean -f -q -- <absolute row path>` and then `git rm -f -q -- <absolute row path>`. /workspace/tern is not a git repository (`git -C /workspace/tern status`: "fatal: not a git repository"), so neither command removed the row. deleteRow ignored the command replies, host.stat_file still saw the file, and returned "row <id> could not be removed". Parked rows hit the same path; only resolved rows are refused before removal. Node src/rows.mjs was already correct: deleteRow calls fs.rm on the confined row path. No Node row test file exists, so no Node test was added.
- Fix: removeFile now tries host.delete_file when it exists, then `rm -f -- <path>` and `cmd.exe /d /c del /f /q <windows path>`, returning as soon as host.stat_file says the file is gone. This removes open and parked row files in git and non-git workspaces without staging a git deletion, matching Node. prd_resolve, prd_park, prd_reopen and unknown_* are unchanged. Deleting a resolved PRD stays refused as history; deleting an unknown row stays refused because an open question is resolved, never deleted.
- Tests: native/leaves/tests/rows.test.mjs adds "delete open and parked PRD rows outside a git repository" over a scratch workspace with no .git, covering open deletion, parked deletion, park/reopen, unknown deletion refusal, and a final prd_list of "(none)".
- Witness before, built native worker on a non-git scratch: "scratchIsGit=false", "openDelete={"ok":false,"error":"row prd-mw3r6dd5f493 could not be removed"}", "parkedDelete={"ok":false,"error":"row prd-mw3r6ddb37ca could not be removed"}", "prdList={"ok":true,"output":"prd-mw3r6dd5f493 open delete while open\nprd-mw3r6ddb37ca parked delete while parked (parked: dummy park)"}". Peer run 2026-11-05-15-50-20-5315f2 seq 378 and 437 show the same refusal for prd-mw3qd61403b2 while open and parked.
- Witness after, same worker and dummy rows: "openDelete={"ok":true,"output":"prd-mw3rclmg64be deleted"}", "parkedDelete={"ok":true,"output":"prd-mw3rclmk3077 deleted"}", "prdList={"ok":true,"output":"(none)"}". The scratch was deleted and the worker closed by its own PID.
- Validation: node --test native/leaves/tests/*.test.mjs printed "delete open and parked PRD rows outside a git repository (11.385359ms)", "tests 16", "pass 16", "fail 0". ctest --test-dir build/release --output-on-failure printed "ctest: 22/22 passed (25.66 sec)". No C++ rebuild was needed for the leaf change.
- Not verified: Windows and macOS command fallbacks, arm, and a live host serving an older leaves directory.

## gm.fetch bounded output (2026-11-05)

- Friction: a peer session's child called gm.fetch on a docs page and logged a 193,184-byte reply (their run seq 203). Both trees now let the caller bound the reply without changing the default.
- API: gm.fetch({ url, timeoutMs?, maxBytes?, match? }). maxBytes is an integer 0..16777216; it caps the returned body text at that many UTF-8 bytes, keeps the leading status bytes URL line, and appends "[gm-fetch: body truncated to N bytes of M bytes]" when it truncates. match is a regular expression string: only body lines that match are kept, and the status line is kept. match runs first, then maxBytes caps the kept lines. A body that fits is returned byte for byte as before. Bad values fail before any request: negative, non-integer or over-cap maxBytes; a non-string, overlong or invalid-regex match. Retry classification, bytes, status, finalUrl, source and the status line shape are unchanged.
- Both trees: src/fetch.mjs (built-in Node fetch) and the fetch leaf (curl). The verb description and inputSchema are extended in both, and the two schemas are equal under JSON.stringify. src/fetch.mjs prose comments were swept; neither file has comments now. native/leaves/tests/fetch.test.mjs adds a plain-text /long endpoint and asserts the cap, the line filter, both together, five bad values, and that uncapped output is unchanged.
- Node witness (scratch dir under /tmp, deleted; no listener): data:text/plain,alpha-beta-gamma-delta with maxBytes 12 gave CAPPED="200 22 bytes data:text/plain,alpha-beta-gamma-delta\nalpha-beta-g\n[gm-fetch: body truncated to 12 bytes of 22 bytes]"; the uncapped call gave UNCAPPED="200 22 bytes data:text/plain,alpha-beta-gamma-delta\nalpha-beta-gamma-delta"; STATUS_SAME=true; maxBytes -1 returned "maxBytes must be an integer from 0 to 16777216".
- Native leaf witness (real curl, https://example.com/, no listener): maxBytes 40 gave CAPPED="200 577 bytes https://example.com/\nExample Domain\nThis domain is for use in\n[gm-fetch: body truncated to 40 bytes of 171 bytes]"; the uncapped call returned the whole body (UNCAPPED_LEN=206) with the same status line; STATUS_SAME=true.
- Tests: "node --test native/leaves/tests/*.test.mjs" -> tests 16, pass 16, fail 0. node --check passes on all three files; SCHEMA_EQUAL=true; no doubled backslash-n in either leaf; both implementation files have zero comment lines.
- Tree difference: Node's built-in fetch serves data: URLs; the native leaf runs system curl with --proto =http,https, so data: and file: URLs both fail there with "request failed: fetch failed". That is why the Node witness used a data: URL and the native witness used https. The installed native MCP server loads leaves from /config/.gmnew/current/leaves, not from the workspace, so its live run_code gm.fetch exposes the cap only after a release update.
- Not verified: the cap on the installed native build, Windows/macOS/arm curl behaviour, and a multi-byte UTF-8 code point split exactly at the cap boundary (takeUtf8Bytes stops before a code point that would exceed the cap).


## Release builds no longer share a concurrency group (2026-11-05)

- Eleven commits landed in about thirty minutes. Every build job in release.yml shared one concurrency group per target (`build-${{ github.ref }}-${{ matrix.target }}`) with cancel-in-progress false. GitHub keeps only one pending job per group, so older pending runs were cancelled; the tip run 42065947157 lost `build (macos-latest, arm64-macos-release, arm64-macos, true)` to a cancellation and publish was skipped, leaving latest at 661f70b-80.
- The two build jobs have no concurrency block now. Each commit builds all six targets independently and publish stays serialized by the publish-latest group. The compare-API ordering check still lets only a build ahead of latest publish, so rapid pushes cannot publish an older build after a newer one.
- This reverses the earlier cancel-in-progress false decision (DESIGN.md, release publish concurrency): with many parallel agents that setting cancels the very build that publish needs.


## Rules-notice reconnect check (2026-11-05)

- The reported rule 2 notice was not produced by run 2026-11-05-16-05-09-737327. Its log has start at seq 1, task at seq 2, tools at seq 3, next_context at seq 4 and run_code at seq 6, with no rules-notice or rules-cleared event. The only rule 2 notices in /workspace/spawn/runs are in 2026-11-05-14-22-29-0298e7 and 2026-11-05-14-31-36-7e3ce4, both at step 0 with the early-run_code evidence. An early call on another connection or run, or a host-cached reply, explains the peer report; neither tree's successor state was stale. No rules-notice behaviour changed.
- Both trees were driven over stdio in scratch workspaces through a first run with a deliberately open rule 2 notice, finish, a server restart on the closed run directory, next_context and run_code. The native witness was "native firstEarlyNotice=rule 2 reconnect successorRun=2026-11-05-17-10-47-68627b step=1 successorRunCodeNotice=(none)" and the Node witness was "node firstEarlyNotice=rule 2 reconnect successorRun=2026-11-05-17-10-47-8f91ba step=1 successorRunCodeNotice=(none)". A fresh run with run_code first still answered "earlyRunCodeNotice=The rules check found: rule 2 (call next_context at the start of every step): run_code was called before the first next_context of the run."
- tools/mcp-conformance.mjs gained one scenario with a private run directory. Its checks are "ok   run_code before the first next_context carries rule 2", "ok   next_context after finish opens a fresh run" and "ok   the successor run does not inherit the rule 2 notice". Native answered "conformance: 63 passed, 0 failed of 63 checks in 23 scenarios"; Node answered "conformance: 46 passed, 15 failed of 61 checks in 23 scenarios", against a HEAD baseline of "conformance: 43 passed, 15 failed of 58 checks in 22 scenarios", so the 15 Node failures predate this check.
- Validation: "100% tests passed, 0 tests failed out of 22" from ctest --test-dir build/rules-check --output-on-failure, and "pass 16" with "fail 0" from node --test native/leaves/tests/*.test.mjs.
- Not verified: the peer host's own transcript and the installed native binary under /config/.gmnew/current. The binary witness used build/rules-check.


## Opt-in compact child-event feed (2026-11-05)

- A 9-agent Workflow fan-out logged 654 events; next_context returned 17 full events plus a compact range of 449 child code-call/run_code events. Commit 3dcba6c bounds each event's text, but the number of child events still dominated the parent's feed. next_context({ compactChildren: true }) is opt-in: src/compact.mjs feedOf and native/components/mcp/compact.cpp feed_of collapse consecutive child generations into one child-range item with a seq range, counts by kind/tool, query.after and a gm.query_log note. Pending kinds, parent actions, job/row/recovery events, the seven rules, the run log, query_log, the 20000-character window cap and the 2000-character event cap are unchanged; the option is off by default.
- src/mcp.mjs and native/components/mcp/server.cpp pass the flag through context and document it in the next_context description and inputSchema. The child read next_context({ child: true, run }) is unchanged.
- Regression tests: native/leaves/tests/compact.test.mjs compares a child-heavy synthetic feed with and without the option and checks a full pending row; native/components/mcp/tests/mcp_test.cpp item 7 does the same against feed_of. Native test line: "compact children: plain records=202 chars=19945 compact records=22 chars=3052 summaries=6 pendingFull=1".
- Witness on the built binary: two stdio runs each logged 504 events (497 child events) through eight run_code bodies, then one next_context reply. "PLAIN ... records=94 chars=19862 ... summaries=0 ... pending=[\"rules-notice\"] pendingFull=true"; "COMPACT ... records=5 chars=874 summaries=1 summarized=497 seqs=[[4,500]] pending=[\"rules-notice\"] pendingFull=true"; "SMALLER true", "PENDING_SURVIVED true", "CHILD_COUNTS_EQUAL true", "QUERY_NOTE true", "SCRATCH_DELETED true". The scratch workspace was deleted.
- Validation: "ctest: 22/22 passed (25.72 sec)" and "100% tests passed, 0 tests failed out of 1" from ctest -R gm_mcp_test -V; "tests 17 ... pass 17 ... fail 0" from node --test native/leaves/tests/*.test.mjs.
- Not verified: cross-tree parity of the new description text (the existing waitMs wording gap remains), Windows/macOS/arm builds, and the installed native binary under /config/.gmnew/current.


## grep: bounded lines and a bounded scan (2026-11-05)

- Friction: peer run 2026-11-05-16-46-46-0c62d1 in /workspace/spawn logged seq 22 restart, seq 23 recovery and seq 24 abandoned; their last action (seq 21) held gm.grep with the exact alternation pattern, and the host reported "the worker exited unexpectedly (code 139)". The peer measured 96,922 ms for the literal grep on root=/workspace. /workspace is a 140 GB non-git tree with 88 top-level projects, cargo-target-* build trees, node_modules and minified bundles.
- Root cause: native/components/search/search_impl.cpp called std::regex_search(text, regex_) on each whole line (pre-fix Matcher::operator() line 253, reached from scan() line 575) with MAX_FILE_BYTES = 1000000 (line 28). libstdc++ ECMAScript regex recurses once per character under .*, and split_lines() keeps minified assets and logs as one line. scan() (pre-fix lines 563-588) and the non-git walk (pre-fix lines 496-521) had no global work cap. src/search.mjs had the same unbounded scan (pre-fix line 192 matchesLine(text)) and readLines() returned whole lines; V8 throws or stalls rather than segfaulting, but the work was unbounded there too.
- Evidence: a standalone std::regex probe with the exact pattern "npm i|bun i|install.*gm|gmnew install|install --" on "install" + 'a' * n printed "n=16384 hit=0 ms=5" and then "Segmentation fault" with exit=139 at n=65536, 200000 and 999000. A harness calling gm::SearchVerbs::call("grep") against build/grep-check before the fix on root=/workspace gave exit=139 for that pattern, and "ms=75244", "files=walk", "output=(0 matches; showing 0 to 0; no more)" for 'engine-deep/ENGINE.md'.
- Fix, both trees: MAX_MATCH_CHARS = 1024. match_prefix() in native and matchPrefix() in Node truncate each line on a UTF-8 byte boundary or a UTF-16 code point boundary before any matcher runs, and the truncated text is also what shown_text()/shownText() displays, so the 300-character snippet and .env redaction are unchanged. MAX_SCAN_FILES = 4096, MAX_SCAN_BYTES = 32 MiB and SCAN_DEADLINE_MS = 10000 bound the non-git walk and both scan passes together; the deadline is checked per file and every 256 lines. A hit appends "scan budget hit: stopped after N files and M bytes; narrow the root or pass a path" to the hint field. Default scope, skip rules, existing hints, footer, files field and paging are unchanged; Node readLines() now returns { bytes, lines } so the byte cap can count it. search(), wiki_search(), load_tracked() and the cached index are untouched, so the 5d9e835 mutex and pointer-lifetime fix is not disturbed.
- Regression tests: native/components/search/tests/search_test.cpp writes a 999000-character single line "install" + 'a' * 999000 beside a short "npm i" hit, runs the exact alternation pattern, and checks ok, the short hit, the fallback hint and a reply under 300 characters; a second case writes 40 files of 999000 bytes and checks the budget hint and the "(0 matches" footer.
- Witness after, same harness on root=/workspace with timeout 60: 'engine-deep/ENGINE.md' limit 5 -> "ms=1281", "ok=1", "files=walk", "output=(0 matches; showing 0 to 0; no more)", hint "9 directories skipped ... | no match as literal or regex | scan budget hit: stopped after 4057 files and 33729411 bytes; narrow the root or pass a path", exit=0. 'npm i|bun i|install.*gm|gmnew install|install --' limit 6 -> "ms=315", "ok=1", "output=/workspace/gm/native/components/search/tests/search_test.cpp:198 ... (1 matches; showing 0 to 1; no more)", exit=0. Neither call crashed.
- Validation: cmake --preset release -B build/grep-check -DGMNEW_BUILD_TESTS=ON, cmake --build build/grep-check, ctest --test-dir build/grep-check --output-on-failure -> "100% tests passed, 0 tests failed out of 22" (gm_search_test 3.66 sec). node --check src/search.mjs ok; node --test native/leaves/tests/*.test.mjs -> tests 17, pass 17, fail 0. Node one-off witness on the same two grep shapes: long-line ms=11 with "no literal match; matched as regex"; budget ms=49 with "scan budget hit: stopped after 34 files and 33966000 bytes".
- Not verified: Windows, macOS and arm builds (CI covers them); the installed binary under /config/.gmnew/current; search() and wiki_search() on a broad root still walk without a global budget; one deliberately catastrophic pattern such as (a+)+ on a capped line can still be slow inside a single regex_search call.

## Native command-output condensation (2026-11-05)

- Decision: token optimization for codemode is implemented natively in gm. The host-level rtk 1.1.0 hook (`rtk hook claude` in /config/.claude/settings.json) condenses host Bash output; gm's own `run_shell` output goes into gm's run log and run_code replies and never passes through that hook. The two layers are complementary. gm ships no Rust binary, invokes no rtk process, and needs no host hook or Node runtime.
- `gm.run_shell({ command, timeoutMs, raw })`: output longer than 200 lines or 16384 characters is condensed by default. ANSI escapes and blank lines are dropped, consecutive repeated lines collapse into one line plus a repeat count, the first 20 and last 20 distinct lines are kept, every line in between that names an error, failure, warning, pass, assertion, panic, exception or exit code is kept (up to 40), and the text is capped at 8000 characters. A final marker names the original size, the dropped line count and the two recovery paths. `raw: true` returns the unchanged text. Small outputs are byte-identical to before.
- When condensation happens the reply gains `compressed`, `originalChars`, `keptChars` and `droppedLines`. exitCode, signal, ok, timedOut and error are unchanged. Both trees use the same rules: src/condense.mjs plus src/tools.mjs, and native/components/verbs/condense.cpp/.hpp plus verbs.cpp. The verb description and inputSchema name `raw` in src/mcp.mjs, src/prompt.mjs and native/components/verbs/verbs.cpp. src/worker-modules.json lists condense.mjs so hot reload reaches it.
- Scope: job_status output is not condensed; background job files remain the lossless path. The log's outputChars/outputDigest describe the returned (condensed) text when condensation happens, which is the text that actually reached the body.


## Body reads and run_shell cuts (2026-12-19)

- read_file no longer answers an identical repeat read with a `<<<gm-pointer>>>` line. body_call emitted it when the same call repeated on an unchanged file while no shell job was open, and a body that used the reply as file text got the marker instead of the content. Body reads keep returning the content; the pointer is back only in the model-facing run_code reply (the next section).
- run_shell replies are no longer cut at 12000 characters by the server (kBoundedVerbs is read_file only). `raw: true` and `full: true` both return the whole text inline up to 1048576 characters; a longer text is cut there with a cut line, and outputPath holds all of it. Before this, full: true was ignored by the verb: it condensed and cut at 20000 characters anyway, while the cut line promised full=true.
- The default still condenses output over 200 lines or 16384 characters, and its outputPath holds the whole text (read_file pages it with unit chars). Captured output stops at 16777216 characters; a stopped reply sets truncated true and complete false.
- Witness: gm-tool check <binary> check-run-shell-cut-first-line check-cut-marker check-read-after-write parity-contract.

## Model-facing read pointer (2026-12-19)

- A run_code reply may show <<<gm-pointer step=N fresh=true>>> in place of a string value that is exactly the content of a read_file which an earlier run_code reply on the same connection already showed at step N. Bodies never see the pointer: every body read returns the content.
- Marks are keyed by read_file name and args and hold the file size and mtime at the read. A pointer is used only while the size and mtime still match, and no shell job is open at the read or at the reply. A mark is recorded only when the content reaches a reply; fresh: true always shows the content in its reply.
- Server::State::model_reply (server.cpp) rewrites the value of a foreground run_code reply; background run values are not rewritten. marker::has_pointer refuses write_file and edit_file text that is a pointer.
- Witness: gm-tool check <binary> check-read-pointer-reply check-read-after-write check-cut-marker.

## Redact every *.env name (2026-11-05)

- A witness grep on /tmp/gm-witness.env printed its TOGETHERAI value unmasked: is_dotenv/shownText only recognised basenames equal to `.env` or starting with `.env.`. Files named `prod.env` or `prod.env.local` are common and can hold the same keys.
- Both trees now also match a basename ending in `.env` or containing `.env.`. native/components/search/tests/search_test.cpp adds a prod.env fixture and asserts the value is masked. The .env and .env.local cases, snippets, ranking and the 5d9e835 mutex are unchanged.


## Slash-command task truncation is a host cut, with a codemode correction (2026-11-05)

- Witness: run 2026-11-05-18-30-14-26528a in /workspace/gmp logged `task` seq 6 with text `we` for the slash args "we want to replace js with embedded python with the richest possible coding toolset for codemode, while keeping the distribution as light as possible and not adding files". This run 2026-11-05-15-30-50-484992 has the same shape: the slash args were "rebooted, keep going" and the task is `rebooted,`.
- DESIGN.md "spawn-20 friction, 2026-11-04" already established that the server keeps the whole argument (native/components/mcp/tests/mcp_test.cpp asserts prompts/get keeps the whole task; the Node gate checks the same). The layer that drops the words is the host that turns slash-command text into the MCP prompt argument: it assigns the first whitespace-delimited word to the single declared `task` argument. gm cannot recover text it never received, so the server argument handling was NOT changed.
- Fix: `next_context` gains a `task` argument in both trees. When it is set and differs from the run task, the run replaces its task, appends a `task` event with `from: next_context`, and reports the whole task from then on; successor runs inherit it. The next_context description and inputSchema name it in src/mcp.mjs and native/components/mcp/server.cpp.
- The served gm prompt now detects a one-word task and appends an instruction to call `next_context({ task: ... })` in the first step, in both trees. skills/gm/SKILL.md has a "Task text" section with the same rule, so a host that shows the prompt text or the skill tells the model what to do. A multi-word task is unchanged.
- This closes AGENTS.md open friction 9 for the task-truncation part. The other two items in that friction (search and grep without a root on a non-git workspace, and a skill read through the verb not logging skill-loaded) are separate.


## ship.sh names the missing dependency (2026-11-05)

- Friction: in a checkout without node_modules, tools/ship.sh ran the gate through a dynamic import of src/gate.mjs, and the static import of src/closure.mjs failed with a raw ERR_MODULE_NOT_FOUND stack trace naming acorn before any gate check ran. ship.sh then printed NOT COMMITTED with no hint. AGENTS.md documented the npm install prerequisite but the script did not.
- Fix: ship.sh now runs a require.resolve(acorn) probe after staging and before the gate. When acorn is missing it unstages the named paths, prints a one-line npm install hint naming the checkout root, and exits 1. No gate check runs and no stack trace reaches the user. require.resolve also honours NODE_PATH and npm workspaces.
- Witness: with node_modules/acorn absent, ship.sh returns the hint and leaves the paths unstaged; with acorn present the gate runs normally.

## Spawn run friction: restart replay of next_context, discover, refusal (2026-11-05)

- Friction 1, `error: method not found: server/discover` in run 2703944-18033865 (2026-11-04 16:21). Already fixed before this round: Node answers server/discover (src/mcp.mjs, 2026-11-05 entry above) and native/components/mcp/server.cpp discover() answers it; gm_mcp_spec_discover passes. No change.
- Friction 2, `abandoned: the worker restarted before it answered` in runs 2026-11-05-14-22-29-0298e7 and 2026-11-05-16-46-46-0c62d1: both were run_code calls open when relay restart() drained and stopped the worker. Fix in native/components/host/relay.cpp: an in-flight next_context tools/call (no side effects beyond a step) is sent again to the new worker after the handshake instead of an error reply. run_code is not replayed: its body may already have written files or pushed, so it still gets "the worker restarted before it answered this call; the call may be retried" and the recovery note asks the agent to check outside effects first. Node is unchanged (the relay is native). The worker still logs the old action as abandoned at boot; the replayed call is a new action. Witness: gm_relay_test cases "a next_context call in flight at a restart is sent again to the new worker" and "gets no error reply"; ctest 23 of 23 passed.
- Friction 3, `refused: run <id> has ended; call next_context to open a new run` (3 runs, run_code after finish). The text already names next_context and the first next_context after a finish opens a fresh run (gm_mcp_test "next_context after finish opens a fresh run"). No change.


- Spoint coder friction, 2026-11-05: an installed gm reported version 0fd533d-16 and `gm update` answered "already current" while its leaves/rows.mjs lacked prd_park/prd_reopen. Root cause: update_once short-circuited on !is_newer(...) before resolving the target asset or comparing any digest, and checked_recently blocked immediate manual repair. Fix 086bb47: UpdateState persists assetSha (a legacy state with no field is stale), the target asset lookup happens before the fast path, and `gm update` sets a force flag that bypasses checked_recently while keeping the relay's 6-hour pacing and ETag/304 behaviour. Witness on the built binary: same version with a changed archive hash returns {"ok":true,"updated":true,"status":"updated"} with runtime dirs refreshed; a repeat with the recorded hash returns "already current"; ctest 23 of 23 passed.

## Architecture review and improvement plan (2026-11-05)

- Method: a five-lens read-only Workflow review (native C++ component boundaries, Node reference/parity/gate, CI/release/update/install, docs/skills, tests/observability), two adversarial refuters per finding, then an architect synthesis. Tool result: `lenses=5 rawFindings=25 uniqueFindings=25 verified=16 survivors=10`, 38 agents, 0 errors. The verification cap was 16 of 25; 9 lower-severity findings were not refuted and are not reported as findings.
- Ranked plan, by value per unit of risk: (1) harden the shared commit gate - `src/git.mjs` repoAt() returns a subdirectory, so `git_commit({cwd})` skips all nine own gate checks; also bound `src/gate.mjs` syntaxCheck fan-out at 8 and state honestly that the gate does not read CI results; (2) bound run-log reads with the existing 16-byte `log.index` instead of `read_all()` on every `query_log` and `job_start`; (3) give QuickJS bodies a pure-JS deadline and a cancellable stop, so a spinning body can be stopped without killing legitimate background bodies that await long verbs; (4) assert the two-binary update actually swaps gm-core in `update_test.cpp`; (5) make the Node `job_start` description tell the truth about its 60000 ms default, which is a recorded native-ahead difference and an open owner decision.
- Kept as is, deliberately not churned: QuickJS-NG JavaScript codemode, with no embedded Python or second language runtime (the owner confirmed this direction explicitly); the two-binary gm / gm-core split; the Node reference as the parity oracle; the append-only run log; this dated DESIGN.md evidence log; the native-ahead stopped-fetch parity row.
- Housekeeping in the same pass: 14 obsolete local build directories were removed (about 10 GB), leaving `build/release` as the canonical local build, rebuilt at the tip with ctest 23/23. Scratch build dirs were deleted by their owners.
- Direction from this session owner: no Python change, that was a different experiment, keep the QuickJS setup as it was before it started. Verified: `git diff --stat 1592376..HEAD` has `engine_changed=0`, the vendored quickjs-ng tree still holds 21 files, `runcode.cpp` still evaluates bodies with JS_Eval, and zero libpython/Python.h/Py_Initialize/PyObject references exist anywhere in gm.


## Follow-up tool-surface findings, recorded for the next pass (2026-11-06)

Source: a peer 10-angle read-only survey in /workspace/oscraft (7 findings with live witnesses). These are recorded as a plan, not implemented in this run. Each is a concrete verb defect, not a style opinion.

1. read_file serves binary files as text: stat_file on the installed gm binary reports 4,517,440 bytes, but read_file with limit 1 returns ok:true, an ELF header, totalBytes 7,830,990 (UTF-8 decoding inflates it) and a bogus "pass offset 1 and limit 9258 to read the rest" hint. Fix both trees: refuse a first page containing NUL or invalid UTF-8 with a binary marker, and take totalBytes from stat, not from the decoded string. Add a NUL fixture test.
2. query_log with an unknown kind (code_call instead of code-call) returns an empty result and still advances the paging cursor. Fix: validate kind against the logged event kinds and refuse unknown values with the allowed list, or attach knownKinds to empty replies and leave next unset.
3. A scan-budget-truncated grep still answers ok:true with a "no more" footer; only the hint prose names the truncation. Fix: add machine-readable scanTruncated, scannedFiles and scannedBytes to the reply and make the footer say the scan is incomplete. Keep ok:true.
4. One mutex covers the whole search scan, so a fan-out of bodies serialise; the four-root Searcher cache evicts by path order rather than recency. Fix carefully: hold a lock only for the searchers map lookup/insert, give each Searcher its own scan mutex, and use a recency-tracked LRU. This must NOT reintroduce the use-after-free fixed in 5d9e835, so it needs its own regression pass. The parallel-load witness for 5d9e835 (16 bodies, okCount 16/16) is the baseline.
5. list_dir has no filter or paging, so a growing .gm state directory dumps every entry in one string. Fix: optional prefix, limit, offset plus total and next, in both trees and both schemas.
6. Peer-side, not gm source: three tracked .gm runtime receipts in /workspace/oscraft are rewritten on every dispatch. The peer owns that hygiene item.

Disposition: items 1, 2, 3 and 5 are small and low risk; item 4 needs a dedicated concurrency pass. The grep-alternation defect, the gm.verbs synchronous throw, the child task/prefix overwrite and the macOS arm64 relay flake were fixed in this run by separate commits rather than deferred.


## Architecture review pass: what landed (2026-11-06)

The five-lens review in the section above produced a ranked plan. These commits implement it, all authored lanmower with no trailers, all pushed to origin main, all with a gate of {"gate":true,"failed":[]}:

- 54243df - release publish fails closed when the latest-tag read errors; the tag moves only after the manifest upload; Windows x64 and arm64 .zip assets are packaged and published; install.sh and install.ps1 check gm/gm-core and retry downloads; arm-diagnose cancels superseded runs. Witness: a stubbed gh harness passed 9 scenarios, manifest assets=6, and a scratch install printed "installed gmnew v1".
- f1a670a - gm-continue no longer tells agents to call the removed stopRows; docs/index.html and README use gm install, the six published targets and the two workflows; AGENTS.md records 63 conformance checks in 23 scenarios and drops settled open items. Witness: conformance 63/63 against native, AGENTS.md 19145 bytes, ASCII true.
- 086bb47 - update_once refreshes a same-version release by assetSha, so stale leaves/skills/defaults are repaired; gm update forces a check without changing relay pacing. Witness: same version with a changed archive hash returns updated=true, a repeat returns already current, ctest 23/23.
- 7c58b13 - the Windows relay advances its in-memory policy.current_version after a successful update, so it keeps checking. Witness: ctest 23/23, gm update returned already current on the rebuilt binary.
- 6bd4b19 - git_commit resolves the repo top level so a cwd in a subdirectory still runs all nine own gate checks; syntaxCheck uses a pool of 8; notCovered names the two workflows. Witness: ownChecks=ascii, docs, sources, wiki, skills, connect, workers, prompt, smoke; parity 0 differ.
- c74e3a8 - query_log and job_start seek with log.index instead of read_all. Witness: 6/6 query_log replies match a HEAD-built baseline on identical 2205-event logs; ctest 23/23; parity 0 differ.
- 706b9da - QuickJS bodies get a 60 s JS-active budget and a cancellable stop; a spinning body stops and its thread joins before the job settles, while a body awaiting a long verb still finishes. Witness: CPU while spinning deltaTicks=40, CPU after stop deltaTicks=0; long verb reply ok; ctest 23/23; parity 0 differ.
- 5036e26 - the restart replay no longer calls map::at on an entry the reader can erase. Repro: std::out_of_range at run 20/40; after the fix gm_relay_test passes 10/10 repeats and 30/30 direct runs.
- eaa35a5 - the literal-to-regex grep retry gets its own scan budget. Witness: turn_rates|ability_fx hits 0 before and 2 after in both trees; ctest 23/23; parity 24/83 match, 0 differ.
- caaef35 - bad gm.verbs arguments return {ok:false,error} as data instead of throwing out of a batched body. Witness: native conformance 65/65, ctest 23/23, parity 0 differ.
- 2d41445 - a child context cannot write the parent run's task or prefixSha, wait replies no longer count as steps, and a child next_context takes no step. Witness: ok the parent's task, prefixSha and step count are unchanged by child contexts; ok a restart counts real steps only: 5; ctest 23/23; parity 0 differ.

Validation at 5036e26: ctest 100% tests passed, 0 tests failed out of 23; node --test native/leaves/tests/*.test.mjs 19 pass / 0 fail; parity 24/83 scenarios match, 0 differ. CI release jobs for 6bd4b19, 706b9da, c74e3a8, caaef35, 5036e26 and 2d41445 all completed success. Published latest 2d41445-119; the local install was brought to that version. The gm-continue setup reports "0 open row(s)" and a clean working tree. The 7 peer survey findings that were not implemented are recorded in the follow-up section above with dispositions.

This run hit the 50-step limit because of the step-counting defect fixed in 2d41445: boot() counted wait replies that explicitly say "no step was used". A restart of the MCP server opens a fresh run that counts steps correctly.

## Maximize gm instructivity for better workflows (2026-11-06)

- Request: maximize what gm instructs agents to do so their workflows improve. Approach: a six-lens read-only Workflow (instruction audit, graph encoding, step limit, codemode, token economy, risk) with two adversarial refuters per finding and a synthesis, then implement only what survives a real-code witness. The refuters killed the tempting but unsafe edits: splitting the 17 KB gm skill (a tool result is summarised, so the always-attached skill must keep the rules), stripping the verb list from run_code's description (native mcp_test.cpp:336 pins it), changing connect-time instructions (CONNECT_SHA in src/connect.mjs pins them and a change forces a host reconnect), and removing the step-limit reopen guard (below). Net served change: rules.md is byte-identical, connect-time text is byte-identical, and the workflow discipline is served on demand. A completeness critic then found three remaining gaps: the always-attached skill still taught the rigid five-phase shape, the on-demand file promised `require()` that the shipping native engine lacks, and the new served resource had no persisted witness. All three are fixed below.
- New served file skills/gm/WORKFLOWS.md, read with gm.read_file({ path: 'skill://gm/WORKFLOWS.md' }). It holds the owner work order (code insight and search, just-in-time execution that settles each unknown by running code, elimination waves once unknowns are known, validation by running code), the host Workflow tool API (meta, phase, agent, pipeline over barrier, schema, log, budget, resumeFromRunId, journal.jsonl), the graph shapes (hybrid scout then fan-out, structured results, gm.try isolation, three perspective-diverse refuters with an explicit two-of-three kill rule, judge panel, loop until dry with a seen set, completeness critic, no silent caps, budget guard, one workflow per phase), the map to gm verbs (children with child:true, jobs, query_log, compactChildren, condensed run_shell), row-queue draining with the real gm.prd_resolve({ id, event, commit }) signature, and the witness counts. Verified prose details: a CommonJS body cannot use a static import, so the file names format esm; a row resolves only after its work is implemented; a self-improvement edit to a live worker module restarts workers.
- skills/gm/SKILL.md gains a compact pointer to that file, an explicit after-compaction re-read rule (a tool result is summarised, a skill is not), the stepsLeft 0 hand-off, and a sentence that frames its five-phase research shape as the worked case whose stages need all prior results. skills/gm-continue/SKILL.md names the many-workers PRD creation/draining loop. AGENTS.md, README.md and docs/index.html describe the served file and the stepsLeft hand-off. Both trees enumerate every file under a served skill directory, so no server code, CONNECT_SHA or worker-modules.json change was needed.
- Witness, both trees over stdio with the same skills directory: resources/list serves 4 resources including skill://gm/WORKFLOWS.md; resources/read returns the file with the Workflow graph, the host Workflow tool section and the stepsLeft hand-off; skills/get returns the gm skill entry whose resources array names both gm files; prompts/get gm carries the pointer and the compaction re-read rule. Node and native answered identically: served=true, resources=4, readChars=9614, skillResources=2, promptPoints=true, promptReRead=true. The file grew to 10420 bytes after the critic fixes (explicit Workflow-tool opt-in, the native engine has no `require()`, a multi-modal sweep, and `dropped` in a structured result rather than `log()` as evidence). Gate: ok true, failed empty, with the new path staged.
- Completeness critic and synthesis (2026-11-06): the six-lens Workflow ended with lenses=6, findings=18, survivors=0, criticGaps=3, agents=44, agents_error=0. Every proposed finding was refuted by two adversarial refuters, so the synthesis ranked only the three critic gaps. (1) The always-attached skill still taught a rigid five-phase shape and lacked the stepsLeft hand-off. Fixed by replacing that 2592-byte section with a 1176-byte pointer to the on-demand file (preserving the scope guard, three-checker two-of-three vote rule, fetched-page evidence, child restart, infra/research split and witness counts), and adding exactly one hand-off sentence to the always-attached skill: skills/gm/SKILL.md is 16507 bytes, down 1105 from 17612, with "The shape has five phases" absent and one `stepsLeft` 0 sentence. (2) The on-demand file promised `require()` that the shipping native engine lacks, omitted explicit Workflow-tool opt-in and a multi-modal sweep, and treated `log()` progress as witness evidence. Fixed: literal static import with `format` `esm`, "The shipping native engine has no `require()` and no `node:` builtins", explicit opt-in, Multi-modal sweep, and `dropped` in a structured result quoted in the witness; the bare `search` in "code search" became `gm.search`. (3) The served resource had no persisted witness. Fixed in src/skills.mjs: skillCheck now walks every file under each served skill directory, checks bare verb names in all of them, asserts skills/gm/WORKFLOWS.md exists, and reports "3 skill(s) and 1 served skill file(s)". A negative-control witness in a scratch copy planted `plain grep here` in WORKFLOWS.md and the gate returned {"ok":false,"detail":"skills/gm/WORKFLOWS.md names grep without gm."}. Fixed in tools/mcp-conformance.mjs: WORKFLOW_URI plus three checks (lists the workflow graph, the workflow graph is served with its work order and step budget, the gm prompt names the workflow graph and its compaction re-read). Conformance grew to 69 static checks in 24 scenarios, 71 executed against native: "conformance: 71 passed, 0 failed of 71 checks in 24 scenarios". The reconciliation commit below pins the 5-call sequence and raises it again to 72 static checks, 74 executed. Parity scenarios were deliberately not added: both trees read the same skills directory from HEAD's git archive, and two refuters showed that a resources/list success row would need placeholders for run-specific metadata and ttlMs/cacheScope. FINAL VALIDATION at this commit: gate ok true failed empty; ctest 100% tests passed, 0 tests failed out of 23; node --test native/leaves/tests/*.test.mjs pass 21 fail 0; parity 24/83 scenarios match, 0 cutover-expected, 42 native-ahead, 17 documented-gap, 0 differ; conformance 71/71.
- Flaky native ctest assertion (2026-11-06): CI run 42136017179 at ab88b97c failed only on build-windows (windows-11-arm, arm64-windows-release), "19/22 Test #10: gm_mcp_test ***Failed 3.65 sec", with "FAIL jobsRunning carries the prd summary"; the next run 42136161119 at 9d3c3f1 passed all six builds plus publish, so the fixed 300 ms sleep at native/components/mcp/tests/mcp_test.cpp:637 could expire before the monitor's 150 ms job-running reminder was logged on a loaded arm64 Windows runner. Commit 9644b036e04aa66c9c542e8f2df6f921be11f013 replaces it with a bounded 3 s poll of log_of(h.server->run_dir()) every 20 ms until that body's job-running event appears, reports the observed log event kinds on timeout, keeps exactly one next_context call and every assertion unchanged, and leaves options.notice_ms, stuck_ms, monitor_ms and server.cpp untouched. Witness: ctest 23/23 passed (28.88 sec); "ok   jobsRunning carries the prd summary"; ctest --repeat until-fail:10 -> 1/1 passed (27.37 sec); node leaves 21/21; parity 24/83 match, 0 differ; gate {"gate":true,"failed":[]}.
- Pre-existing doc mismatch fixed: AGENTS.md claimed grep's root could be one file and that path cannot be combined with it. Witness with gm's own grep verb: {root:'src',path:'prompt.mjs'} returns 1 match; {root:'src/prompt.mjs'} is refused with "root is not a directory: src/prompt.mjs" even with scope all. AGENTS.md now says root, projectPath and cwd must name a directory, path narrows the scan within that root, and a file outside the tracked set needs scope all. A final read-only consistency review also corrected six claims in this section: skills/get returns metadata rather than file text, only DESIGN.md names the four resources, mcp_test.cpp:443 pins the logged duplicate event rather than the count, the 300-character excerpt is clamped for early hits, Node word mode still uses a one-character boundary regex, and the conformance count is recorded per commit.
- Step budget handoff: at stepsLeft 0, `finish` with a witness succeeds and the next `next_context` opens a successor run. Witness against the Node reference at --max-steps 2 over stdio: two next_context calls reach stepsLeft 0, finish with a handoff witness returns ok true finished true, and the following next_context opens a different run at step 1. A `next_context` at the limit ends the run with status max_steps and no witness; prefer finishing first. A concurrent peer commit 5e835bb then removed the `!stepLimited` / `!s().step_limited` reopen exclusion, so a later `next_context` opens a successor run without a server restart. That change preserves the owner's "keep the MCP server connected" goal; the refuters' three objections (an unbounded chain of fresh 50-step runs, the duplicate-request-id contract, and step_limited being in-memory only) were recorded as risks for the reconciliation that follows. The native binary has no --max-steps flag, so a 2-step conformance probe cannot witness its path; commit 93d3562 aligns the two trees and pins the 5-call sequence.
- Step-limit successor reconciliation (2026-11-06): a peer commit 5e835bb opened a successor run at the step limit. Its native `process()` guard fired before `handle_line`, so native skipped the refusal and opened the successor on call 3 while Node refused call 3 and reopened on call 4; and both trees re-executed a repeated over-limit request id in the fresh session instead of returning the stored refusal. Commit 93d3562 changes native's guard to `s().ended && is_next_context_call(line) && !has_stored_next_context_reply(line)`, adds `hasReply` to the Node session and guards `acceptLine` with it, and makes both refusal strings byte-identical: "step limit N reached; call finish with your witness to close this run, then call next_context to open a successor run; a run ended here has no witness". Witness: a native ctest item 9 pins the 5-call sequence (refusal at call 3, different run at call 4) and item 10 pins that a repeated over-limit id returns the identical stored refusal with exactly two replies; conformance scenario step budget handoff drives 50 calls to the limit against native and pins the 51st refusal, the repeated id, and the successor run. Both trees now answer the same 5-call sequence. Validation: ctest 100% tests passed, 0 tests failed out of 23; conformance 74 passed, 0 failed of 74 checks in 24 scenarios (72 static checks); node leaves 21/21; parity 24/83 match, 0 differ; gate ok true failed empty. That parity held for awaited lines only, until a54effc.
- Pipelined step-limit parity (2026-11-06): a third refuter sent five next_context requests in one stdio write and witnessed Node refusing calls 4 and 5 because acceptLine checked session.ended() before the prior call had settled, while native's ticket-serialized process() refused call 3, opened the successor at call 4 step 1 and continued at call 5 step 2. Commit a54effc makes session.accept() return the call's turn promise and chains only next_context lines on nextContextTail, so each reopen decision observes the previous call's ended state; other calls stay concurrent and the stored-reply guard still answers a repeated id from the ended session. Native ctest item 11 pins the five pipelined replies. Direct stdio and ctest witnesses show Node and native matching across sequential, duplicate-id and pipelined five-call sequences. Final validation after a54effc: node --check src/mcp.mjs ok; build ok; ctest 23/23; node leaves pass 21 fail 0; conformance 74/74; parity at HEAD a54effc 24/83 match, 0 cutover-expected, 42 native-ahead, 17 documented-gap, 0 differ; gate ok true failed empty. Author lanmower, no trailers.
- Commit 54cdc5c adds witness-only coverage for the handoff that already works: conformance scenario step budget handoff drives 50 next_context calls to stepsLeft 0, finishes and reopens against the native binary (conformance: 68 passed, 0 failed of 68 checks in 24 scenarios), and a native ctest case with max_steps = 2 pins the differing successor id and exactly one end event. No behaviour change: src/mcp.mjs and native/components/mcp/server.cpp were restored to HEAD. At that commit AGENTS.md recorded 66 static checks in 24 scenarios (68 executed); the critic-fix commit raised it to 69 static checks (71 executed). A rule 3 notice ("finish was called with no call in its step") still accompanies a finish at stepsLeft 0 in both trees; it does not block the handoff and was left unchanged.
- Friction found by a workflow refuter and fixed in both trees: matchPrefix()/match_prefix() cut every line to MAX_MATCH_CHARS = 1024 before the matcher ran, so a literal, word or regex hit past character 1024 returned 0 matches with no hint. A peer witnessed gm.grep for "ten most-used" over /workspace/gm/src returning (0 matches; showing 0 to 0; no more) although src/runcode.mjs:177 holds the phrase past byte 1024. Commit 13133f2 keeps the 1024 cap (std::regex_search on a 999000-character line with install.*gm segfaults with exit 139): literal and word now scan the full line with indexOf/find and no whole-line regex call (Node word mode still tests one-character boundaries with a regex), regex matches bounded overlapping 1024-character windows stepped 512 with a deadline check per window, any line over the cap adds the hint "long lines were matched in bounded windows; displayed text is an excerpt around the hit", and a hit shows up to 300 characters of excerpt starting 60 characters before the match, clamped to the start of the line for early hits. Short lines, .env redaction, OUTPUT_PAGE, the footer, MAX_SCAN_FILES 4096, MAX_SCAN_BYTES 32 MiB, SCAN_DEADLINE_MS 10000 and the 5d9e835 mutex are unchanged. Witness: gm grep on a 3100-character scratch line found LONG_MARK_9f3a in literal (12 ms), word (8 ms) and regex (5 ms), install.*gm returned 0 matches in 6 ms without crashing; ctest 100% tests passed, 0 tests failed out of 23; node --test native/leaves/tests/*.test.mjs tests 21 pass 21; parity 24/83 match, 0 differ; conformance 65 passed, 0 failed of 65 checks in 23 scenarios.
- Commits: 13133f2 (grep long-line fix), 54cdc5c (step-budget handoff witnesses), ab88b97 (skills/gm/WORKFLOWS.md, the two SKILL.md pointers, AGENTS.md, README.md and docs/index.html), 9d3c3f1 (design), 9644b03 (flaky ctest), 5e835bb/b96c086/df8a90b (peer step-limit successor and row fixes), 73e5dfb (critic fixes), d5ecaf5 (doc reconciliation), 93d3562 (step-limit parity and duplicate replies), a54effc (pipelined step-limit parity), fecc04b (design witness), 7cef513 (pipelined parity and install witness). Author lanmower, no trailers.
- Validation at both commits: cmake --build build/release -j 6 ok; ctest --test-dir build/release --output-on-failure 100% tests passed, 0 tests failed out of 23; node --test native/leaves/tests/*.test.mjs pass 21 fail 0; parity 24/83 scenarios match, 0 cutover-expected, 42 native-ahead, 17 documented-gap, 0 differ; gate ok true, failed empty. Not verified: Windows, macOS and arm builds (CI covers them; release runs for 5e835bb, df8a90b, 93d3562 and fecc04b completed success). Install witness: `GMNEW_SKIP_REGISTER=1 bash scripts/install.sh` printed "installed gmnew a54effc-133 (x64-linux)" after an earlier install of 93d3562-131; both /config/.gmnew/current/gm and gm-core --version report a54effc-133; the installed skills/gm/ holds SKILL.md and WORKFLOWS.md; a stdio probe of the installed binary returned workflowServed=true, chars=10420, workOrder=true, stepsLeft=true, promptPointer=true, promptReRead=true; conformance against the installed release printed "74 passed, 0 failed of 74 checks in 24 scenarios". Registration was skipped so the shared MCP config was untouched. The gm MCP server was disconnected by the previous run's step-limit restart; reconnecting it is a host /mcp action, and the installed release now serves the new skills when it reconnects.

## run_code description names gm.try in both trees (2026-11-06)

- Friction from characters' audit: the run_code description did not name `gm.try`, though skills/gm/SKILL.md:41,75,79 tells agents to use it. Part of the report was stale: `gm.verbs()` and its `{ name }` and `{ names: true }` forms were already in the description in both trees (src/runcode.mjs:177, native/components/mcp/server.cpp:118-120). Both engines implement the helper (src/body-worker.mjs:49, native/components/quickjs/runcode.cpp:138). Only `gm.try` was missing. Added one byte-identical sentence to each tree: "Wrap a call that may throw in gm.try(fn), which returns its value or { ok: false, error } as data, so one failure does not hide the rest of a batch." The served descriptions differ only in the interpolated verb list, which native/tests/parity/run.mjs:374 already counts as a documented gap.
- Witness: a stdio probe of tools/list against the Node reference and the rebuilt native binary returned descLen 2967 and 2926, both with hasTry=true and the identical sentence, followed by "A failed call returns". A `node /tmp/gm-scratch/gm/desc-check.mjs` comparison printed identical=true for the two sentences. tools/mcp-conformance.mjs gains one check, "run_code names gm.verbs and gm.try", in the tools/list scenario; conformance grew to 73 static checks in 24 scenarios, 75 executed against native. README.md and docs/index.html name both helpers.
- Validation: node --check src/runcode.mjs ok; cmake --build build/release -j 6 ok; ctest --test-dir build/release --output-on-failure 100% tests passed, 0 tests failed out of 23; conformance 75 passed, 0 failed of 75 checks in 24 scenarios; gate ok true failed empty. Parity after the commit: 24/83 scenarios match, 0 cutover-expected, 42 native-ahead, 17 documented-gap, 0 differ. Author lanmower, no trailers.

## Instruction economy and AGENTS.md spillover (2026-11-06)

- Owner instruction: continual updating of AGENTS.md must handle the 30 KB spillover by making text as instructive with minimum verbosity, then removing the least important memories, starting with the most obvious and menial ones to make space as scope increases, keeping only what takes a long time to figure out and is not obvious from reading the code. Tooling must take every strategy to relay only what is relevant to the agent to do the rest of the work, to save tokens.
- Change: skills/gm/SKILL.md gains "## Keeping notes and replies short" with the ordered spillover rule, minimum verbosity, compact replies, on-demand detail, `compactChildren: true` for child-heavy feeds, and durable workflow phase results. AGENTS.md "Keeping this file" and skills/dev/SKILL.md "Edits and collisions" carry the same compact rule. The wording is truthful: `compactChildren` stays opt-in (src/mcp.mjs:665, native server.cpp:1747); the skill names it rather than claiming a default that the code does not set. A peer had added two gm skill paragraphs naming bare verbs, which failed the gate's skills check ("gm names write_file without gm." etc.); both paragraphs now write each verb as `gm.<verb>`. The second paragraph also says `gm.grep` narrows by `path` with `scope: 'all'`, which matches the verified verb behavior.
- Witness: gate {"ok":true,"failed":[]} with skills detail "3 skill(s) and 1 served skill file(s) name only served tools; gm, gm-continue parse as served skills"; `node --check src/runcode.mjs` ok; ctest 23/23; conformance 75/75 in 24 scenarios; parity 0 differ. AGENTS.md stays under 30 KB.

## Owner decisions on the five open questions (2026-11-06)

- The orchestrator relayed the owner's decisions on the five AGENTS.md owner questions, after the item-8 recommendation list. Decisions: native ships and Node stays the parity reference; roots and elicitation stay unused; protocol 2026-07-28 is negotiated behind a capability flag that is off by default, with a witness test, and does not become the default until a client test exists; a body's console output is drained and logged, capped; the project does not close until the minimal tool set is run and G3 (cache effect, measured from host transcripts) is recorded. The first three are reversible; the last two are implemented and recorded (DESIGN.md, Body console drained and logged, capped; Item 5: minimal tool set and G3 cache effect, from host transcripts). Earlier dated protocol entries are superseded by this decision.
- AGENTS.md now holds the decisions under "## Decisions (owner), with current state" and records the console implementation and the G3 measurements. AGENTS.md stays under the 30 KB rebuild limit.
- Peer friction (hy3d) reported next_context feeds above 20,000 characters with many compact child events and a Workflow journal with only launched or started entries after a long run. The instruction-economy commit (876e892) puts durable phase results into the gm skill; making `compactChildren` the default is a separate behavior change with parity and conformance consequences, tracked below.
- Witness: gate {"ok":true,"failed":[]}; conformance 75 passed, 0 failed of 75 checks in 24 scenarios; ctest 23/23; parity 24/83 match, 42 native-ahead, 17 documented-gap, 0 differ. Author lanmower, no trailers.

## Item 2: no-repository search refusal names the root and the cause (2026-11-06)

- Friction (DESIGN.md:441): search and grep without a root in /workspace/gmc returned "search and grep need a git repository: git ls-files failed". That text names neither the workspace nor the true cause. Since the disk-walk fallback (DESIGN.md, Search falls back to a disk walk outside git, 2026-11-04), a git repository is not required: both trees refuse only when `git ls-files` fails AND a directory walk lists zero files. The old text was wrong twice.
- Live witness before the change, stdio run_code against both servers on two scratch roots (empty non-git and non-git with a note and wiki/page.md): `searchEmpty`, `wikiEmpty` = "search and grep need a git repository: git ls-files failed" on both trees; `nonGitOk` true; `grepEmpty` null. A second witness exposed a separate parity gap: Node `wiki_search` on the non-git root with wiki/page.md returned `/tmp/gm-no-root-wiki-.../wiki/page.md:1 0.288 needle page`, while native returned the stale refusal. Cause: native serves wiki_search from the wiki leaf, whose wikiEntries() failed at `git ls-files` with no disk walk, unlike Node's listedFiles(WIKI).
- Change: one truthful, byte-identical message in src/search.mjs (noFilesError), native/components/search/search_impl.cpp (load_tracked) and the wiki leaf (noFilesError): `search and grep found no files in <root>: git ls-files failed (not a git repository or git unavailable) and a directory walk found no files`. the wiki leaf gains wikiWalk(), which walks `<root>/wiki` with host.list_dir when git fails, using Node's skip rules (dot directories and state/vendor/node_modules directories skipped, paths prefixed with wiki/, sorted). Node and native now both walk outside git, so the refusal is emitted only when the walk is empty.
- Regression: native/components/search/tests/search_test.cpp asserts the refusal names the root, `git ls-files failed` and `directory walk found no files`; native/leaves/tests/codeast-wiki-review.test.mjs adds a non-git wiki/ case that finds a page and an empty case whose refusal names the root.
- Witness after the change (stdio against both servers, same probes): node and native both returned the new message verbatim for searchEmpty and wikiEmpty, and both returned `/tmp/gm-no-root-wiki-.../wiki/page.md:1 0.288 needle page` for nonGitWiki. Validation: gate {"ok":true,"failed":[]}; conformance 75 passed, 0 failed of 75 checks in 24 scenarios; ctest 23/23; node --test native/leaves/tests 24/24 and codeast-wiki-review 11/11; parity 24/83 match, 0 cutover-expected, 42 native-ahead, 17 documented-gap, 0 differ. Author lanmower, no trailers.

## Item 3: skill reads through the verb log skill-loaded and clear the rules notice (2026-11-06)

- Friction (orchestrate item 3): a skill:// read through gm.read_file did not log skill-loaded and did not clear the rules notice in the native tree. Node logged and cleared through serveSkillFile (src/mcp.mjs).
- Live witness before the change (stdio, one run: bad body, next_context, read_file skill://gm/SKILL.md, next_context): node: skill-loaded via read_file, cleared [2], rules-cleared, and the next next_context had no rulesPending; native: no skill-loaded, no rules-cleared, and the next next_context still carried rulesPending.
- Cause: native worker.cpp handed CoreVerbs a serve_skill that read the skill from disk (mcp::served_skill_text), which bypasses the server State that owns the rules and the log append.
- Change: ServerOptions gains serve_skill_hook (a shared function holder). State installs it at construction and clears it in ~State; State::read_skill_for_verb takes the recursive mutex, returns nothing without an open session, and reuses serve_skill_file(uri, "read_file"), so the verb path and the resource path share one logging and clearing rule. worker.cpp routes CoreVerbs serve_skill through the holder and falls back to served_skill_text when no server is open.
- Witness after the change: both trees logged the same skill-loaded (via read_file, skill gm, cleared [2]) and rules-cleared [2], and both next_context replies had no rulesPending. Validation: ctest 23/23; conformance 75 passed, 0 failed of 75 checks in 24 scenarios; parity 24/83 match, 42 native-ahead, 17 documented-gap, 0 differ; gate {"ok":true,"failed":[]}. Author lanmower, no trailers.

## Item 4a: read_file refuses a binary file and reports its on-disk size (2026-11-06)

- Finding (DESIGN.md:788): read_file served a binary file as text, with totalBytes taken from the decoded text (UTF-8 replacement inflates it) and a bogus continuation hint.
- Witness before the change (stdio on the installed binary): stat_file reported 4,517,440 bytes for the ELF; read_file returned ok:true with an ELF header and totalBytes 7,830,990.
- Change: both trees probe the first 8000 bytes for NUL (the same probe search uses) and refuse with `refused: binary file; read_file serves text only` before paging; totalBytes is the on-disk size in both trees (src/tools.mjs readText callers use statSync; native/components/verbs/verbs.cpp is_binary and file_size_of). Native checks the binary probe before argument validation, as Node does.
- Scope kept: a file with invalid UTF-8 but no NUL is still served, decoded with replacement characters. The finding asked for invalid UTF-8 to refuse too; not done here, recorded as an open choice because some text files carry stray bytes.
- Witness after the change (stdio, both trees, identical): bin.dat (ELF with NUL) refused with the same error; utf8.txt ok with totalBytes 10 (the byte count); bad.txt (NUL and an invalid byte) refused.
- Also: the duplicate noFilesError helper from item 2 is not folded. A QuickJS leaf in native/leaves cannot import src/search.mjs, and src importing native/leaves is cross-tree, so both copies stay with the same message text, pinned by search_test.cpp and codeast-wiki-review.test.mjs.
- Skill text: skills/gm/SKILL.md line 42 named `job_status` without gm. (committed by e69c152); prefixed to gm.job_status so the skills gate passes.
- Validation: ctest 23/23; leaves 33/33; conformance 75 passed, 0 failed of 75 checks in 24 scenarios; parity 24/83 match, 42 native-ahead, 17 documented-gap, 0 differ; gate {"ok":true,"failed":[]}. Author lanmower, no trailers.

## Item 4b: query_log refuses a kind that no event in the run has (2026-11-06)

- Finding (DESIGN.md:789): query_log with an unknown kind (code_call instead of code-call) returned an empty reply and still advanced the paging cursor.
- Witness before the change: not repeated live; the finding was witnessed in the 2026-11-06 survey.
- Change: the paging path (no last, no js) refuses when the page is empty and no event in the whole run has the requested kind; the refusal lists the kinds the run has. The check runs only on an empty page, so a kind that exists later in the log still pages on through next. Node: src/tools.mjs query_log, reading log.events(); native: native/components/verbs/verbs.cpp query_log, reading log.read_all(). Node's isBinary (item 4a) stats the file first, so a missing file keeps its stat message (parity row read_file missing).
- Witness after the change (stdio, both trees, identical): a run with one code-call; query_log kind code_call -> refused: no event has kind code_call; kinds in this run: action, code-call, generation, mcp-server, mcp-tool-skipped, rules-notice, start, tools. kind code-call -> one event, next null.
- Validation: ctest 23/23; leaves 33/33; conformance 75 passed, 0 failed of 75 checks in 24 scenarios; gate ok. Parity is run after the commit, because it archives HEAD for its Node reference. Author lanmower, no trailers.

## Item 4c: a budget-truncated grep says so in machine-readable fields (2026-11-06)

- Finding (DESIGN.md:790): a scan-budget-truncated grep answered ok:true with a "no more" footer; only the hint prose named the truncation.
- Change: grep replies in both trees carry scanTruncated (true when the walk or the scan budget stopped), scannedFiles and scannedBytes (the counts of the last scan pass, which resets per pass), and the footer gains "; scan incomplete" when scanTruncated is true. ok stays true. Node: src/search.mjs grep reply; native: native/components/search/search_impl.cpp Searcher::grep reply.
- Witness (stdio, both trees, identical): a scratch git repository with 4200 tracked files, grep needle, limit 5. Both returned scanTruncated true, scannedFiles 4096, tail "(4096 matches; showing 0 to 5; next offset 5; scan incomplete)", hint "scan budget hit: stopped after 4096 files and 28672 bytes; narrow the root or pass a path". The untruncated path is covered by the parity grep scenarios, which pass with 0 differ.
- Validation: ctest 23/23; leaves 33/33; conformance 75 passed, 0 failed of 75 checks in 24 scenarios; gate ok. Parity run after the commit. Author lanmower, no trailers.

## Item 4c follow-up: parity row for grep scan counts (2026-11-06)

- After c10d17d (pushed) the parity run showed 3 differences: grep literal, regex and word, on .result...output.scannedFiles. Cause: the parity scratch workspace holds each tree's own run-state files, so the two file totals differ by those files, while the scanned tree and the scanTruncated flag match (a live probe on a clean repository gave 325 files and 4511960 bytes in both trees).
- Change: native/tests/parity/run.mjs gains one NATIVE_AHEAD rule for scannedFiles and scannedBytes (any integer on both sides), recorded with its reason. scanTruncated stays compared exactly.
- Validation: parity 24/83 match, 42 native-ahead, 17 documented-gap, 0 differ. Author lanmower, no trailers.

## Item 4d: list_dir pages with prefix, offset and limit (2026-11-06)

- Finding (DESIGN.md:792): list_dir had no filter or paging, so a growing .gm state directory dumped every entry in one string.
- Change: list_dir takes prefix (names that start with it), offset and limit (1 to 500, default 500), and replies with output (the page), total (the filtered count) and next (the offset of the next page, null at the end). Node: src/tools.mjs list_dir and the schema in src/mcp.mjs; native: native/components/verbs/verbs.cpp list_dir, its schema, and list_page 500. Both trees reject a bad prefix, offset or limit with the same text.
- Witness (stdio, both trees, identical): a directory with 1200 f-prefixed files plus sub/ and other.md. Paged with prefix f and limit 500: 500 entries, total 1200, next 500; offset 500: next 1000; offset 1000: 200 entries, next null. Unfiltered: total 1202, next 500. limit 0: "limit must be a whole number from 1 to 500" in both trees.
- Default page: a directory of more than 500 entries is read in pages by default now, so a reply that once listed everything lists the first 500 and names next. Callers that read the whole directory must page.
- Validation: ctest 23/23; leaves 33/33; conformance 75 passed, 0 failed of 75 checks in 24 scenarios; gate ok. Parity is run after the commit, since it archives HEAD. Author lanmower, no trailers.

## Item 4e: search lock and LRU cache (2026-11-06)

- Finding (DESIGN.md:795): SearchVerbs::call held one mutex across the whole call, so every search and grep ran one at a time, and the cache evicted an arbitrary entry (begin()) when it reached MAX_SEARCH_ROOTS.
- Change: the cache maps each root to a shared Root holding its own scan mutex, its Searcher and a last-used stamp. The verb table's mutex covers lookup, insert and LRU eviction only; the scan runs under the root's mutex. An evicted root stays alive for a call still using it, because the call holds its shared_ptr. Native only (native/components/search/search.cpp, search.hpp); the Node search is not changed.
- Witness: search_test.cpp concurrency case, 8 threads times 8 rounds of grep and search over 6 roots (more than MAX_SEARCH_ROOTS, so eviction runs), each reply must be ok and name its own doc.txt:1 hit: 0 failures in ctest run 2026-11-06. The test asserts results, not the eviction order; LRU order itself is not observed.
- Validation: ctest 23/23; leaves 33/33 (node --test). Conformance, gate and parity run next; parity is run after the commit, since it archives HEAD. Author lanmower, no trailers.

## Item 5: minimal tool set and G3 cache effect, from host transcripts (2026-11-06)

- Method: read-only scan of /config/.claude/projects/*/*.jsonl (no writes to transcripts). A session counts as gm when it holds at least one tool_use named mcp__gm__*. Usage is summed from assistant messages (input, cache_creation_input_tokens, cache_read_input_tokens, output). Cache-read share = cache_read / (cache_creation + cache_read). Scan scripts: /tmp/gm-measure/measure.mjs and the one-off tally; summary in /tmp/gm-measure/summary.json (scratch, not committed).
- Minimal tool set: 181 gm sessions, 14632 gm calls. Served names: mcp__gm__gm_codemode 8140, mcp__gm__run_code 5188, mcp__gm__next_context 1074, mcp__gm__finish 228, plus 2 stray matches. The three code-surface tools (next_context, run_code, finish) carry 14630 of 14632 calls. gm_codemode is the earlier name of the code-surface body tool; its calls predate the rename. Minimal set: next_context, run_code, finish.
- G3 cache effect (median cache-read share per session): gm host sessions 0.9655 (159 sessions, 50.9e9 cache-read tokens); gm live test runs 0.8305 (22 sessions); non-gm sessions 0.8645 (193 sessions, p10 0.6407). gm host sessions read the cache more than non-gm sessions (+0.10 median), so the gm skill and rules re-attach from cache rather than being re-sent. Live test runs sit below the baseline; they are short runs, so their cache is not warm.
- Caveats: totals are dominated by a few very large sessions, so the medians are the comparison. Host sessions may be counted under more than one project directory when a session was resumed. The measure is of this checkout's machine only.
- Project claim: both measurements are now recorded, so the claim may be closed by the owner. Validation: read-only scan; no code changed in this section. Author lanmower, no trailers.

## Log redaction single pass (2026-11-06)

- Finding (oscraft review of eb0ff3d, valid on origin/main): redact_assignments rebuilt the lowercase copy of the whole text for every key match, and redact_bearer recursed once per replaced token. Both cost CPU on every run-log event.
- Change: native/components/log/log.cpp keeps one lowercase copy per pass and updates it with each replacement (kRedacted is lowercase, so the two copies stay equal); redact_bearer continues its scan instead of recursing.
- Witness: log_test adds an event with three bearer tokens and four assignments; redacted output is checked exactly and keep-me is untouched. ctest 23/23 on the rebuilt release tree. Author lanmower, no trailers.

## CI path for the unit-test removal (2026-11-06)

- Commit a73f023 replaced each ctest step with `node tools/check-build.mjs build/<preset>`, which runs tools/mcp-conformance.mjs against the built gm (gm.exe on Windows) on a scratch workspace and exits with its status.
- Verified on this Linux host: release preset, `node tools/check-build.mjs build/release` exit 0, conformance 75 of 75; asan preset built and run five times over the same path, one run shown here, exit 0, 75 of 75. An asan run needs LD_PRELOAD unset: this container preloads three interposer libraries, and ASan then refuses to start (`ASan runtime does not come first`). CI runners do not preload them.
- Not verified here: Windows (gm.exe path resolution, and the release.yml Test step under the bash shell on Windows and macOS runners), and the arm64 gdb job in .github/workflows/arm-diagnose.yml. That job now runs the conformance check under gdb with `set follow-fork-mode child`, so a signal in a spawned gm is caught; no arm64 host was available, so the step is unverified until CI runs it.
- arm-diagnose runs 42286279871 and 42288122113 (2026-11-06): gdb-arm succeeded in both; asan-arm failed in both with check-build: spawnSync /usr/local/bin/node ETIMEDOUT in the ping scenario. The asan step ran 20:25:43 to 20:35:43, exactly the 600000 ms check-build.mjs spawnSync timeout, so five ASAN runs cannot fit a 40-minute job.
- Fix: tools/check-build.mjs spawnSync timeout becomes 1200000 and .github/workflows/arm-diagnose.yml runs one asan conformance pass instead of five.
- Author lanmower, no trailers.

## Spawn friction: live reproduction on the native release build (2026-11-06)

- Method: a stdio driver (kept outside the repo, scratch only) ran `gm serve --workspace <scratch>` from build/release (05ce150 tree) and timed each call. Steps: next_context; run_code with `sleep 300` and timeoutMs 3000 (went to background at 3.0 s, job body-8); finish with a witness while body-8 runs; finish with stopBackground true; run_code on the ended run; next_context; run_code `echo ok`; run_code plain.
- Result: finish with the background open was refused at 1 ms ("background run body-8 is still running ... finish with stopBackground: true kills it"), not held for 120 s. finish with stopBackground returned at 8 ms. run_code on the ended run was refused at 1 ms ("run ... has ended; call next_context"). After next_context, run_code `echo ok` returned at 5 ms and a plain run_code at 3 ms. No hang.
- So the 120 s finish hold and the run_code hang after stopped backgrounds are not reproduced here. The spawn session ran a different build (gmc); its build id is not in its report, so this is not an identical repro. Items stay open until the spawn session gives its build id and a timed log.
- Not covered by this run: next_context waitMs, the timeoutMs 400000 rejection, background duration in the job event, the spawn client lease.

## Windows shell switch, babbb28 (2026-11-06, oscraft review)

- Behaviour change, stated here because the commit message does not: on Windows, run_shell now runs commands through Git for Windows bash when it is installed (proc.cpp git_bash() checks ProgramFiles, ProgramW6432 and ProgramFiles(x86) for Git\bin\bash.exe) and through cmd otherwise. A machine with Git for Windows now runs cmd-only commands (dir, del, set, backslash paths) under bash, where they fail.
- Path change, same on all platforms: verb replies print relative paths with forward slashes.
- Witnessed by release run 42286279980 (2026-11-06): the build-windows step in .github/workflows/release.yml drives gm.run_shell with dir /b after a control echo gm-windows-cmd-witness-ok. On Windows x64 and arm64 the control is ok:true exit 0 output gm-windows-cmd-witness-ok and cmdOnly is ok:false exit 2 output dir: cannot access /b: No such file or directory, confirming the babbb28 cmd-only failure under Git bash; Windows and macOS check-build runs passed. Windows arm64 logged ENOTEMPTY from gm-stdio.mjs close after the witness output; continue-on-error kept the job green. Owner decision: keep cmd for cmd-only syntax. native/components/proc/proc.cpp routes dir, del, set and backslash paths through cmd.exe even when Git bash is installed; other commands keep Git bash. tools/witness-windows-cmd.mjs asserts the cmdOnly reply is ok:true.

## G3 figures are re-runnable from the repo (2026-11-06, oscraft review)

- The scan is committed as tools/transcript-usage.mjs (node, read-only over /config/.claude/projects or the directory given as its argument). It prints gm sessions (a session with at least one mcp__gm__* tool call), gm calls by name, and the median cache-read share for gm host sessions, gm live test runs, and non-gm sessions.
- Figures drift as transcripts grow. The 2026-11-06 run of the committed script: 182 gm sessions, 14842 gm calls (gm_codemode 8140, run_code 5378, next_context 1089, finish 233); gm host median 0.9685 over 160 sessions; live 0.8305 over 22; non-gm 0.885 over 310. The figures in the item 5 section above came from /tmp scripts with a text-match filter and a 193-session baseline, so they are not exact re-runs; the method and the ordering (gm host above baseline, live below) hold.
- Author lanmower, no trailers.

## Revert of restored test files (2026-11-06)

- fb7753c and 64cd9e7 (another lane) restored four test files (native/leaves/tests/job-status-cap.test.mjs, native/leaves/tests/write-file-shrink.test.mjs, native/components/mcp/tests/mcp_test.cpp, native/components/verbs/tests/verbs_test.cpp) and added .github/workflows/node-pins.yml, which runs `node --test native/leaves/tests/*.test.mjs`. They cited an owner ruling that conflicts with the permanent no-unit-tests policy (orchestrate, 2026-11-06, after a73f023).
- Decision: this commit deletes the four files and node-pins.yml as a forward commit; history is not rewritten. The policy stands: no unit tests, checks run on the real tree through tools/check-build.mjs, the gate and parity.
- Author lanmower, no trailers.

## Debt review: witnesses, snapshot and blocked items (2026-11-06)

- Item 8, redaction through the run log: tools/witness-redaction.mjs drives build/release gm over stdio. A run_shell with eight secret shapes (Bearer x4, access_token, refresh_token, api_key, password) and a non-secret word. Positive control: the run_shell action reached the log. Result: passed, 11 of 11 (no raw secret; keep-me kept; [redacted] present). Before this, the redaction loops were checked only by log_test and oscraft's read.
- Item 9, G3 drift: research/g3-snapshot-2026-11-06.json pins the output of tools/transcript-usage.mjs at 2026-11-06 (182 gm sessions, 14861 gm calls; gm host median 0.9685 over 160; live 0.8305 over 22; non-gm 0.885 over 310). npm run check verifies the snapshot's fields. Live transcripts still grow, so the pinned file, not a re-run, is the reference.
- Item 6, parity review of the 22 documented-gap rows at 41d1d82: none is unreachable. Sixteen rows map to a category below; the other six are in the next section. Each is a behaviour a body or MCP client can hit: require and import of node builtins (5 rows: BUILTIN_IMPORT_ROWS), static import and non-literal require in a CommonJS body (3 claimed; two rows identified: cjs static import, cjs non-literal require), project module write and load (3 claimed; two rows identified: write project module, esm project import), bad format and package-type default (3), next_context prefixSha after finish, refusal and code-load events, tools/list description, mcp next_context. No row is marked unreachable. The 42 native-ahead rows are reasons-tagged in run.mjs; the broad path-based sequence rule (DESIGN.md:480) is still weak evidence and stays open.
- Item 7, LRU eviction order: blocked. A probe (warm root r0, add an untracked file, search again) found the new file at once, so cached listings are not served stale and the protocol shows no cache state. Eviction order can only be asserted with a hook (for example a cached field in the search reply). That is a code change to the reply contract: owner decision.
- Item 12, CASCADE_ROWS handshake: open. The parity CASCADE_ROWS rule is a sequence rule over rows after resources/subscribe. The handshake wait is the separate 4.3 to 6.3 s native handshake (DESIGN.md:482), not measured live here. No live host session is available from this tool set.
- Scan for unit tests: tools/scan-unit-tests.mjs reads git ls-files and exits nonzero on a Rust test attribute line or a `*.test.*` file name. The tree reports no hits; a planted probe reports two. Wired into tools/check.mjs (npm run check) by owner delegation, 2026-11-06.
- npm run check (tools/check.mjs): runs the commit gate, the G3 snapshot check and the redaction witness against build/release. It needs the release build present, and fails loudly without it.
- Witnessed by release run 42286279980 (2026-11-06): babbb28 cmd-only commands under Git bash (item 2), Windows and macOS check-build (item 4), and item 9 (cmd-only witness on Windows). arm-diagnose runs 42286279871 and 42288122113: gdb-arm succeeded (item 3); asan-arm failed twice with check-build: spawnSync /usr/local/bin/node ETIMEDOUT at the 600000 ms timeout. tools/check-build.mjs now uses 1200000 and the asan-arm job runs one conformance pass. Owner decision: keep cmd for cmd-only syntax, implemented by routing dir, del, set and backslash paths to cmd.exe.
- Held for the owner: item 1 (spawn friction) needs the spawn session's gmc build id and a timed log. Items 10 (duplicate noFilesError, kept by decision) and 11 (item 7 MCP reconnect, host-side) stay open.
- Author lanmower, no trailers.

## Documented gap: LRU eviction order is not checked (2026-11-06)

- Gap: the search root cache (native/components/search/search.cpp, MAX_SEARCH_ROOTS 4) evicts the least recently used root, but no check asserts the order. The protocol shows no cache state: a probe that warmed a root, added an untracked file and searched again found the new file at once, so a stale listing cannot be observed.
- Decision (orchestrator, under owner delegation, 2026-11-06): no reply hook. The gap is recorded here and stays open.
- Witness that is still possible: the eviction code and the per-root mutex are read in search.cpp; concurrency is covered by the native witness in 4e (fb3f3db), and results are not checked for order.
- Closed as item 4 (orchestrator, under owner delegation, 2026-11-06): no reply hook. Code witness, read: search.cpp:24-27 evicts the root with the lowest `used` stamp, and search.cpp:92 stamps `used = ++clock_` on each use, so the order is least recently used. The order stays unasserted; asserting it needs a hook in the reply contract, which is an owner decision.

## stop-run: close a run whose owning connection is gone (2026-11-06, owner approval)

- Verb: `gm stop-run --dir <run dir> [--idle-ms N]` (native/components/host/cli.cpp stop_command; main.cpp dispatch; cli.hpp). It opens exactly the named run's log.jsonl, appends one `end` event with status `stopped`, witness null, the count of next_context actions as steps, and a reason, then removes the run's code directory, as the worker's end_run does. It never finishes a run as passed and writes no other run's log.
- Guards: refuses a run that already has an `end` event; refuses a run written within N ms (default 600000), so a live connection is not closed under its feet.
- Witness (scratch run on build/release, stdio driver /tmp/gm-repro/stop-witness.mjs, not committed): the server is killed after one run_code with no finish. `stop-run` with the default guard: exit 1, "the run was written 503 ms ago; stop-run needs 600000 ms without a write". With `--idle-ms 0`: exit 0, "closed as stopped at seq 15". Second stop: exit 1, "the run already ended; nothing to stop". The log then holds one end event (status stopped, witness null, steps 1, seq 15) and no finish event.
- Node tree: no stop-run; the native binary is the shipped one, so parity is not extended for this verb.
- Author lanmower, no trailers.

## Duplicate noFilesError: closed as kept (2026-11-06)

- Decision (orchestrator, under owner delegation, 2026-11-06): keep the three copies of the no-files message, as DESIGN.md:973 already records. The copies are src/search.mjs (noFilesError), the wiki leaf (noFilesError) and native/components/search/search_impl.cpp (load_tracked). The two JS copies are byte-identical, and DESIGN.md:877 gives the reason they stay apart: a QuickJS leaf cannot import src/search.mjs, and src importing native/leaves is cross-tree.
- No code change. A shared mechanism across the Node tree, the QuickJS leaves and the native C++ is a design change, and nothing in the tree pins the text any more (search_test.cpp and codeast-wiki-review.test.mjs are absent).

## Rationale by module group (2026-11-06)

Rules the comment sweep removed from the code (7985788, 08f328b, 373e8af). Each line was checked against the code by spawn before it was restored here.

### tools/core.mjs

- A worker's work is not interrupted: a tool call in flight is work, and so is a body or job that the current run still has running or queued, as its status files say.
- The new core answers on fd 3: ready when its worker runs, or failed with the reason. A new core that exits first has failed.
- Replace returns { ok: false, reason } when the new code did not take over; this core then goes on.
- The handover is acknowledged on fd 3 once the new worker runs and can read the host's input.
- Changes under src/ are gathered for one debounce window, and only a module the worker loads counts; a module it does not load restarts nothing.

### gm-tool continue-setup

- A row status other than open or resolved is a defect: a row is open until it is implemented or deleted, so every open row is planned.
- Every actionable row must be attempted in the last pass, and must end resolved. Code: native/components/tool/continue_setup.cpp.

### tools/supervise.mjs

- inflight holds the request ids sent to the worker and not yet answered; held holds the host lines held while the worker restarts.

### tools/update.mjs

- The timers do not keep the process alive, and the function returned stops them.
- The worker's module list is null when it cannot be read.
- With no readable list, every name counts as loaded by the worker, so no change is missed.
- The clone is removed with its worker when the check ends (the finally block).

### src/code-ast.mjs

- The cache is brought up to date with the disk: a file is parsed again only when its mtime or size changed, and a file that left the repository is dropped.
- The fallback scan skips a line that starts with a comment marker, and a definition on a line is not a call of its own name.
- A keyword followed by a parenthesis is not a call.

### src/log.mjs

- Events are written in batches, and at every flush point (flushAllLogs); a batch is one append, not one per event.
- The offset of each event's line, the file size and the last events are read from the file in chunks.
- The scan of events after a seq stops after limit matches, or once it has read budget bytes and one event.

### src/mcp.mjs

- A trace context carried in a tools/call request's _meta is copied into that call's action event. Code: src/mcp.mjs:1010 (traceOf), 783 and 802 (action events).
- The files under a directory are listed relative to it, with / separators on every platform, and sorted.
- A protocol error's data member, when given, names what was not found (resources/read names the uri).
- A foreground shell whose request names a progress token reports its elapsed seconds every PROGRESS_MS, and the timer stops when the call ends.
- A call cancelled while it waited for a slot never starts. Code: src/runcode.mjs:59-60 (cancelSlot), src/mcp.mjs:600 (refusal).
- A background run's notices: started, still running once per 3 minutes, and ended; a kill is named once, by job-killed.
- A background run's result comes from its status file: its value, or its error when it failed; the job event carries the state only.
- readOnlyHint is READ_ONLY_TOOLS, except next_context, which writes a step event.
- destructiveHint is true for a tool that is not read-only and does not only record the run.

### src/pending.mjs

- The event kinds an agent must act on: a job's start and end, a job killed, a stuck or unstuck job, a rules notice, a recovery, a host-idle notice and a row added.
- takePending returns null when the queue file is absent, and that is not an error.
- Removing a file that is already gone is not an error.
- Removing the copies that takePending read: a copy that is already gone is not an error.

### src/review.mjs

- A record is refused when the packet is not in this log, when the packet already has a record, when the verdict is not one of VERDICTS, when there is no reviewer, or when the spec's sha has changed since the packet. Code: src/review.mjs:52-59 (reviewRecord refusals).
- The verdict must be one of VERDICTS.
- A refusal is logged as review-refused, and nothing else is written.
- The spec's sha at a commit is the sha in that commit's tree, or null when the commit or the path is not there. Code: src/review.mjs:104-108 (specShaAt).

### src/runcode.mjs

- The foreground budget of a body: past it, the body keeps running as a background job, and the call returns at once with its id.

### src/tools.mjs

- A running job with no progress for the stuck threshold is stuck, and the agent is told once; the check runs every monitorMs. Code: src/tools.mjs:509-520 (checkStuck), 531 (monitorMs interval).
- ctx carries the abort signal of a cancelled request, which only run_shell reads.
- The wall time of the newest verb call a body made comes from the log, or 0 when it made none; the walk stops at the first call it finds. Code: src/tools.mjs:709 (lastCallWall).

### caller log (src/mcp.mjs, native/components/mcp/server.cpp)

Each action event carries caller: connection is the pid of the process that logged it, and parent is its parent pid. The parent is the serve process, not the host session, so the host session is not recorded.

## Rationale by module group, batch 2 (2026-11-06)

Rules that the comment sweep held in the source (batch 2: skills, connect, wiki, rows, sources, exec, review-tools, freshness). Each line is one comment's rule; the source comment was removed after its text was written here.

### src/skills.mjs

- The skills under skills/ are served over SEP-2640, each by its directory name; skills/dev is a process skill for the checkout and is not served.
- A served skill's frontmatter name is its directory name, which is the final segment of its skill:// URI.
- A served SKILL.md's frontmatter is read as a JSON object of key: value lines between the two --- lines, as plain YAML scalars only.
- A line that is not key: value, or a value that quotes or holds ': ' or ' #', is refused, so a partial object is never returned.
- name and description are required, and name must equal the directory.
- The default surface serves next_context, run_code and finish; every other verb is a function on gm inside run_code.
- A skill that names a verb or tool without the gm. prefix names a tool the default does not serve, so the gate refuses it.
- The names are read when the check runs, because git.mjs imports the gate.
- Each skill's SKILL.md is checked: a bare name of an unserved tool that is not written as gm.<name> is a finding.
- The check reads the skill without its gm. prefix, so a verb may be written as gm.query_log.

### src/connect.mjs

- The host reads once, at connect: the server name and title, the capabilities and instructions in the initialize reply, and the relay file the host runs.
- The host does not read them again on reload, so a change to any of them needs a reconnect.
- connectCheck compares them with CONNECT_SHA, and a change fails the gate until its new value is recorded.
- Recording the new value is the owner's acceptance of that reconnect (DESIGN.md, Reconnect).
- The rules of a run and the routes for pending events are in the gm skill, which next_context names each step.
- They are not repeated in connect.mjs, so a change to the rules or the routes is a change to the skill and needs no reconnect.
- The connect-time text is recorded when the owner accepts it as it is now; it is the value connectSha returns for this checkout.

### src/wiki.mjs

- The wiki is pages written from quoted sources, an index and a log; these are plain functions served by wiki_write, and the wiki is searched through retrieve.mjs.
- wikiWrite refuses a claim whose quote is not in its named source; the gate and finish run lintWiki.

### src/rows.mjs

- The open rows of a kind, for the reminder of a long body: how many rows there are and how many are open, and the first limit open rows in list order, which is the next rows to do.
- A row file that cannot be read makes the read throw, and the caller says so.
- The open rows of every kind are listed in list order; a finish is refused while any is open, and names them.
- Creation order, then id, so the list order is the same for every reader.
- Each value is written as JSON, which is also a valid YAML scalar, so a row file is readable YAML.
- Code-point order, so the list order does not depend on the host's locale.

### src/sources.mjs

- A fetched body is saved in full as ASCII text: every non-ASCII UTF-16 code unit is written as a \uXXXX escape, so the repo's ASCII rule holds and the text can be recovered.
- A source file is named by the first 12 hex digits of the sha256 of its bytes.
- A source file is written once: an existing file is never overwritten.
- sources/index.jsonl is the append-only registry of fetches: one line per fetch, with its url, source id and time.
- The gate's check: every file in sources/ is the registry, which must hold one JSON object per line, or a source whose sha256 prefix is its name.
- An edited source no longer matches its name, so the commit is refused.

### src/exec.mjs

- The body a call runs for, when a background run's body runs it.
- A shell a body starts is recorded with that body, so a stop of the body kills its own shells and no other run's.
- runCommand runs one command in its own process group and waits for it; with shell true, file is a shell command line.
- The group is killed when the command returns, so no child outlives the call.
- An abort signal (a cancel from the host) kills the group the same way, and the call settles as cancelled; the caller decides whether anyone is told.

### src/review-tools.mjs

- The review tools: a packet of a spec and its references, a reviewer's record on it, and the join of records with the commits and the ends after them.
- The reviewer is spawned by the host, which passes its reply in; gm records the isolation as host-attested and does not verify it.
- The functions are in review.mjs.
- The review tools keep their witness in both horizons: review_packet keeps the packet hash that a record names.
- review_join lists the records, so the second horizon cuts it.

### src/freshness.mjs

- A resolve hook for run_code.
- Every project file a body loads gets a query that holds the current generation, a counter run_code bumps when a project file changed.
- Node caches ES modules by URL, so without this a later call would reuse the modules of an earlier one, including a file that imports an edited file.
- With a new generation after each edit, every project file loads as it is on disk; files under node_modules are left alone.
- The hook runs on Node's loader thread; its root and the shared counter come from the data passed to module.register in runcode.mjs.

## Knowledge overflow from src/ (2026-11-06)

Rationale the comment sweep moved out of src/ (one section per module group). Rules that AGENTS.md already states were deleted from the source without a copy here.

### src/hot-config.mjs, src/hot-hook.mjs, src/hot.mjs (hot reload)

- A reload replaces the tool definitions, compaction tables and verb handlers of the modules under src/ that a running worker reloads in place; tools.mjs builds the handlers from the modules the worker passes.
- code-ast.mjs keeps one value at module level, its acorn parser (acornParse, loaded on the first parse); its file index is held by the verb set that built it, so a reload that replaces the set builds it again.
- Every other module under src/ that the worker imports is a singleton, and a change to it restarts the worker, because it holds state a reload would lose (the log, the jobs, the paging of search results) or it is on the path of every call. A src module outside the import graph (src/cli.mjs) restarts nothing; src/worker-modules.json lists the worker's import graph; a change reloads in place when every changed file is RELOADABLE (src/hot-config.mjs), and restarts the worker otherwise (tools/core.mjs:704).
- The loader hook runs on the loader's own thread. A reloadable module is loaded at the current generation through a ?gen=N query, so a bump makes the next import of each reloadable module, and every module that imports it at that generation, a fresh instance.
- A singleton keeps its one instance, because its URL never changes.
- src/hot.mjs registers the loader hook (src/hot-hook.mjs) and owns the generation counter it reads. The worker imports it at boot, so the hook is in place before the first reload.
- Until a bump, every module loads at its plain URL, exactly as without the hook.
- Starting a new generation returns its number; the next import of each reloadable module, from any module under src/, is a fresh instance.

### src/models.mjs

- A simulated HTTP failure, so the retry policy can be witnessed offline; it never leaves the process.

### src/prompt.mjs

- The rules of an MCP run are written to the run's rules.md and passed to the run as MCP_RULES; the gm skill holds them word for word, and the gate checks the skill against this text (src/skills.mjs). The server's instructions (src/connect.mjs) do not carry the rules: they carry the surface's description and the pointer to the skill.

### src/run.mjs

- A resumed run takes the rules the server holds now: each step reads rules.md, so an edit to the rules reaches a run in progress at its next step, with no reconnect.
- On a resume the log records the change as rules-updated, with a short hash of the text before and after it (src/run.mjs:51-56); a new run logs no such entry, and a step logs none.

### src/wiki-tools.mjs

- The wiki's write tool; wiki_search is in search.mjs beside search. wikiWrite refuses a claim whose quote is not in its named source, and writes nothing when it refuses.
- wiki_write keeps the page and its number of claims in the second horizon: the page is in the wiki, and its line is in the log.
- wiki.mjs loads on the first write.

### src/retry.mjs

- The error codes a retry can fix: fetch reports the code of a failed call (err.cause.code), and that code decides the class; a message never does, so a host name in one cannot decide it.

### src/code-ast.mjs

- callers and impact read the tracked and untracked JavaScript sources, parsed with acorn; each file is parsed once and cached by its mtime and size.
- The cache keeps a file's definitions, its calls by name (with the line, and whether it is a member call), its import specifiers and its lines, so a query reads the cache and resolves import edges inside the repository.
- A file acorn cannot parse (TypeScript, or a syntax error) is scanned by lines instead, and its answers are marked approximate.
- acorn loads on the first parse, not when the worker starts; createRequire reads the package's CommonJS build, so the parse stays synchronous.

### src/log.mjs

- The log lives in its file, and its index lives beside it: one fixed record for each event, holding the event's byte offset and length in the log.
- The worker keeps the last WINDOW events in memory and reads any other event by seeking to its record, so memory does not grow with the length of the run.
- Events wait in memory only until the next flush point: before any reply is written, before a body, a shell command or a job starts, before the file is read, and at process exit; so nothing is replied before its events are in the file.
- Each index record is written after its line, so the index never names bytes the log lacks.
- The log holds an event before the pending queue names it, so the queue never names an event the log lacks.
- The first matching events after seq, in order, end after limit matches or once budget bytes of lines have been read; last is the seq of the last event read, so a caller that continues from last misses no event.
- A window costs the lines it reads, not the whole log; after is a whole number of events.
- The newest matching events walk back from the newest event, so a tail of recent events costs little whatever the length of the log.
- The whole history is read from the file, and only callers that need every event use it.
- Every open log's events are written to its file before a reply, and at process exit.
- The last line has no newline only at the end of the file, so an open line is read only once the file is read to its end.

### src/pending.mjs

- The pending queue of a run holds the events an agent must act on, apart from the log, which stays the whole record.
- A record is appended only after the log holds its event, and it carries the event's seq as its id.
- A reader claims the queue by renaming pending.jsonl to a copy of its own, and removes the copy (clearPending) after the records are written out.
- The queue lock is held by an append and by a claim, so a claim never renames the queue while an append writes to it.
- A copy is named with its reader's pid, and another reader claims a copy only when that pid is gone, so two live readers never deliver one record.
- A crash between the write and the removal delivers those records once more, and never loses them, so the same id can reach a consumer twice.
- A holder keeps the lock for one append or one rename, so a lock older than LOCK_STALE_MS was left by a holder that died; a waiter that waits LOCK_WAIT_MS without a stale lock gives up.
- A copy is named pending.<ms>-<hex>-<pid>.reading; a copy with no pid is from an earlier version and is treated as abandoned.
- A listener is called with each record after it is in the file; next_context uses one to hold a call until an event lands.
- The file is opened for each append, not kept open: a claim renames it, and a descriptor held open would write into the copy being read.
- The write is made under the queue lock, so no claim renames the queue between the open and the write of an append.
- The records not yet delivered are returned in the order they were written; copies of readers that are gone are claimed first, then the queue, and the files are returned so the caller removes them after delivery. A file another reader claimed first is skipped.

### src/review.mjs

- A review packet names a spec, its sha256, and the paths it refers to; a review record is the verdict of a fresh reviewer on one packet, and the host spawns that reviewer and passes its reply in.
- Both are plain functions with no tool name. gm does not verify the reviewer's isolation: each record says isolation host-attested.
- The join reads the log and attributes the outcomes that follow a record, in order, to that record, up to the next record.
- A packet is the spec's path, the spec's sha256, and the sorted referenced paths; its hash is the sha256 of that content in canonical JSON, so the same spec and references always give the same hash.
- The join gives one row per record, with the outcomes that follow it up to the next record. The spec's sha is read at each commit from the commit's own tree (git show <sha>:<spec>), and at the end from the working tree.
- An outcome whose spec sha is not the packet's sha is after-edit and goes to unattributed; a commit whose spec cannot be read at the commit goes to unattributed too.
- A failed git_commit result is always counted as covered (src/review.mjs:76-79). A successful one takes the attribution of the last commit event seen, and commitCovered is not reset when a new record starts, so it can carry an earlier record's attribution.

### src/runcode.mjs

- run_code runs a body in the project: static imports load ES modules, require() loads CommonJS, and each project file loads in its own format.
- The body receives gm, which has one method per verb, and gm.verbs(); each verb call goes through the session and is logged as a code-call event.
- A failed call returns {ok:false, error} as data, so one failure does not abort the body.
- The body runs on a thread in the worker process, so it is trusted as much as run_shell is: it is not sandboxed.
- A slot is granted to a body in arrival order, and releasing a slot grants it to the next waiting body; only a body that waited is logged at its start and finish, so the log of a body that ran at once is unchanged.
- A body that waited is logged when its thread starts, not when its slot is granted, so a body stopped in between leaves no start.
- A body still waiting leaves the queue when stopped, so a body stopped before its turn never starts.
- A thread runs one body. Its verb calls are messages that the session serves in the body's context, so each call is logged with the body's seq, and a shell it starts is tagged with it.
- done resolves with the body's reply: {ok, text} when it returns, and {ok:false, error} when it fails or its thread stops; terminate stops the thread at once, which also stops a loop that never awaits.
- The body's console output is drained, so it cannot reach the session's stdout, which carries the protocol.
- Whether a path is inside the root decides only how a load is logged, relative to the project or in full: a body may load any path.
- The format of a project file is read the way Node reads it: .mjs is an ES module and .cjs is CommonJS; a .js file follows the "type" of the nearest package.json at or above it; inside() sets how far that search goes, to the project root for a file inside the project and to the filesystem root for one outside it (src/runcode.mjs:85-95); with none, it is CommonJS.
- The generation is taken only when a project file changed: the resolve hook (freshness.mjs) gives every project file the generation as its query; a fingerprint of the project's files (path, mtime and size) is compared with the last one, so a call with no edit keeps the generation and no module loads again.
- One edit gives one new generation, and every project file loads again with it, so a file that imports the edited one is never stale. The hook is registered once; its counter is shared with the hook's thread through a SharedArrayBuffer.
- The tool's description names the verbs and nothing else about them, so a change to a verb's description does not change the served list or the prefix hash that the list feeds.
- run_code is the tool the default surface serves. A body's arguments keep their size and their head; its code-load events list the project files a body loaded, and the second horizon cuts them.
- The arguments run_code takes are fixed; a call with any other name is refused, so a wrong name is not read as a missing body.
- A body is written as an ES module, or as CommonJS when its format is cjs, under the run directory, and the file is deleted when the call ends, success or failure.
- A non-literal import() or require() is refused before the body loads, and logged; a literal path loads as it is, inside or outside the project, and each file it loads is logged with its path and format.
- verbs is the list of {name, description, inputSchema}, and call(name, args) runs one verb through the session.
- The start seq names the body: its verb calls and its shells carry it, and its file is named by it, so two bodies never share a file.
- A body waits for a slot (takeSlot), and its thread starts when it gets one; the slot is held until the thread stops, so the threads that run at once are the cap. A stop terminates the thread, or, while the body still waits, takes it out of the queue.
- The background run's result has the same shape as a foreground reply, so the job's status and the call's reply agree.
- Static import statements are hoisted to the module's top and may span lines; relative (./, ../) and absolute specifiers become absolute paths, a relative one resolved against the project root.
- Dynamic import() and require() must take a literal path, resolved the same way; anything else is a refusal, and a statement that is not closed is an error. Each resolved path is recorded with the way it is loaded.
- The masked text blanks the contents of strings, template literals and comments to spaces, so its length and positions are unchanged; a quote or a backtick stays, so it still shows where each string begins and ends.
- A call written inside a string, a template or a comment is not a call: calls are found in the masked text, and the path is read from the original text at the same position, so a relative literal can be resolved and rewritten.

### src/tools.mjs

- The leaf modules (src/hot-config.mjs) are taken as they were at boot: a worker passes the modules of its current generation to createTools, and the CLI and the gate use these.
- read_file reads its file through one buffer that every call reuses; the buffer starts at READ_BUFFER_BYTES, the size of a page, and grows to the largest file read so far and never shrinks.
- A file bigger than READ_SYNC_LIMIT is read asynchronously, so a large read does not hold the event loop.
- A background run reports that it is still running at each multiple of BODY_NOTICE_MS, once per multiple; each report carries the open PRD rows: the first NOTICE_PRD_WINDOW of them, and the counts, read when the report is made.
- The tools this module owns keep their strategies in the second horizon: a file write keeps its path and size; an edit keeps its path and the sizes of the old and new text; a listing or a log query is cut.
- finish keeps its witness and its gaps whole in both horizons, because the gate and the next step depend on them; run_shell keeps its exit code and its error field in the second horizon, and its error lines only in the first (src/tools.mjs:129, src/compact.mjs:70-80).
- A shell job is stopped by its process group; it ends killed with reason cancelled, and the job event is logged before the answer (finish writes it when the group has closed).
- A job that already ended, and a background run, are error results, not throws.
- The verbs of a set of leaf modules (src/hot-config.mjs), and the row queries the job reminder and the finish refusal read, are built as a whole set before it is returned, so a module that fails to build throws before anything is replaced.
- Search keeps its own paging state, so it is not a leaf, and a reload keeps it as it is.
- Replacing the leaf verbs and the row queries happens in one step, after the new set is built.
- A body that ran past its foreground budget becomes a background job named body-<seq> after its first log event; it has a status file like a shell job, but no process: its output is its verb calls, read back from the log, and it ends with its result.
- A stop settles the job at once and kills the shells the body started; a verb call the body sends after the stop is dropped with no reply and no log event (src/runcode.mjs:64), so a late reply changes nothing.
- A body that waits for a slot is adopted in state queued and starts when its slot is granted (started resolves then); its lifetime and notices count from that start, so a body is not killed for the time it waited.
- The result stays in the status file, as a shell job's output stays in its file, and reaches the agent once, in the exited notice.
- The clock of progress and of the lifetime starts with the thread, not with the adoption, so a body that waited is not stuck for the wait.
- The row read is asynchronous, so the job may settle before it returns; a report for a job that has settled is dropped.
- The job starts when its slot is granted; a stop before that leaves the queue, so the job never starts.
- A job whose status file still says running was started by a worker that stopped without ending it. Since 2026-11-09 a shell job is adopted instead of killed: when its process is alive the new worker keeps it running with its remaining timeout, and when its exit file exists it settles the job with that exit code; only a job with no exit file and no live process is logged as killed with reason restart. Background bodies are still killed at a restart. See "Restart keeps shell jobs (2026-11-09)" at the end of this file.
- The stuck check: a running job that has made no progress for stuckMs is stuck; the agent is told once when a job becomes stuck, and once when it progresses again, so a stuck job is never reported twice in a row; a queued job is waiting for a slot, not stuck.
- The check runs only while a job or a body is open; checkStuck stops it when none is, so an idle worker does not wake for it.
- A query_log reply holds at most 50 events and stays within 20 KB once serialized, because the reply escapes the JSON it carries; when a page is cut short, next is the seq of the last event returned, and the caller passes it as after.
- An event too large for a reply of its own is cut to its head, so the reply is always valid JSON. A query_log result is logged cut to 1000 characters (loggedFor, src/tools.mjs:645-648), so a query result in the log is not oversize.
- A js expression sees one window of matching events: at most QUERY_WINDOW_EVENTS, read from at most QUERY_WINDOW_BYTES of the log.
- The verb calls of a background body are read from the log as JSON lines, oldest first; they are found by walking back from the newest event, so a tail reads only the events it needs; cap keeps the last cap characters.

### src/mcp.mjs

- The protocol versions the server negotiates are newest first; an initialize that asks for another version is answered with the newest.
- The key of a tools/call result's run id is a vendor key in reverse-DNS form (owner decision O3); results carry it, errors do not.
- The served skills (SEP-2640) are read on each request, so an edit under skills/ is served without a restart; each skill's files are listed and read from its directory, every file a resource with a sha256 digest and a size, and SKILL.md is the skill's uri.
- A file caught mid-write keeps the last read of that skill that succeeded; before a skill has read cleanly, the error reaches the caller.
- A resource is one file: SKILL.md is named by its frontmatter, as the SEP asks, and any other file by its path.
- skills/get returns the entry of one served skill, named by its SKILL.md uri; any other uri is -32002 with data.uri (src/mcp.mjs:93), as resources/read is (src/mcp.mjs:467). Decided 2026-11-10; a missing or non-string uri argument stays -32602.
- The prompts are the served skills, read on each request: the gm prompt takes the run's task, which its session prompt gives to a run started without --task; the gm-continue prompt takes no argument.
- A host that stops calling is noticed after --host-idle-ms with no call in flight; next_context waitMs is capped at MAX_WAIT_MS, 300000 ms (src/mcp.mjs:133, 207), because a host cuts a call that runs too long.
- The code surface (--surface code) serves next_context, finish and run_code; every other verb is called from run_code as gm.<name>(args); the tools surface serves the whole list, as before.
- The surface the worker serves (the tool list, the verbs and the compaction registry) is built by surfaceOf from the leaf modules it is given, so a reload builds the next surface from the new code and swaps it in whole.
- Every reloadable module at the current generation is read here; boot and each reload take the same path.
- The hold next_context takes when waitMs is set registers its listener before the check, so an event that lands between them is not missed.
- The tools/call requests in flight are kept by id with the call's name, its trace context and the controller that a cancel aborts; a cancelled request is listed in cancelled, so handleLine drops its reply.
- A host that stops calling leaves the run open, and nothing wakes it: after hostIdleMs with no call in flight and none since, one host-idle event is queued for a watcher on the pending file, once per quiet spell; the timer stops when the run ends.
- The rules watchdog notices the rule breaks it can see: a call before the run's first next_context (rule 2), a finish with no call in its step (rule 3), and a finish refused for its witness (rule 4).
- An open notice is carried in the reply of each call and in next_context until the agent loads the skill again, which clears them all.
- Rule 1 has no check: a path outside the workspace is allowed, so a refusal of one is not a breach of it.
- A call that a background body makes carries the body's seq, so the body's output can be read back from the log; while the call is in flight the body counts as progressing for the stuck check.
- A verb that may change something has its start in the file before it runs; its code-call names that start, as a result names its action.
- A code-call logs its exit code and its output. For query_log, job_status, run_shell and run_code the output is cut to 1000 characters, with outputChars and an outputDigest (src/mcp.mjs:308-310, src/tools.mjs:645-648).
- A cancelled foreground shell gets no answer: its call ended with its kill, and cancelRequest listed its id.
- Loading the skill again is what the notice asks for, so it clears the open notices; each fetch is logged, so a live run can count them.
- A missing resource is -32002 with its uri, as the 2025-11-25 page says; a uri with a .. segment is not served, so it is not found either.
- The checks on one call's result cover the rules the server can see: a finish is judged by its own result; any other call counts toward the step that is open, which the next_context call started.
- notifications/cancelled: a foreground run_shell is killed and its request gets no answer (handleLine); any other cancelled request runs on, because a read-only verb has no effect to undo and a side-effecting verb must finish its effect; each cancel that is not honoured is logged.
- A wrong argument name is refused by name for run_code (src/mcp.mjs:568), query_log (src/tools.mjs:285), search and grep (src/search.mjs:98); the run_code reply names its action, the seq of the action event, so a body can cite it.
- The prefix is the same at every step except for the rules, which are read again at each step; its text is built and hashed again only when the rules, the task or the surface change (src/mcp.mjs:629-632), so a step with none of these changes reuses the hash.
- The open-state list is what is still happening: the jobs that turned stuck or progressed again since the last step, and the first 20 jobs still open now (jobsOpenMore counts the rest; src/mcp.mjs:678-679); it is a snapshot of the present, not a notice, so it is not an event.
- The run's id lets a session that hands work to a child session name the child's log (see query in src/cli.mjs).
- The shell command that waits for the next event ends when it prints the queued events, and what it prints is cleared, so a host that runs it as a background task or a Monitor is told each event once; it names the run directory, so it works from any directory.
- The pending events are claimed last: nothing that can throw runs between the claim and the registration of its clear, so a step that fails before this point claims nothing; the clear runs once the reply carrying the events is written, so a crash before that write delivers them again.
- A tool that may change something has its start in the file before it runs, so a crash after its effect still leaves the start in the log.
- A restart is not a finish: new calls are refused, background jobs and foreground shell groups are killed and logged first, and no end event is written, so the next worker resumes this run.
- The supervisor sends a restart only after every call has answered, so a call still active when the worker stops without a drain (a crash) is answered by the supervisor with an error reply (tools/supervise.mjs:150-153), and the supervisor's state becomes failed. The supervisor kills no shell; the next worker kills a job's shell group (see the job bullets in the tools section).
- The answer to a request id is kept in memory, for the last REPLY_MEMORY ids (src/mcp.mjs:226-229). A restart does not rebuild it from the log, so a repeated id sent after a restart runs again.
- The seq of the last next_context action in the log lets a worker report every job that ended after it, so a job a restart stopped is named by the first next_context of the new worker.
- The open actions of a resumed run are the actions with no result or refusal; recovery starts at the first event that carries actionSeq or rpcId (src/mcp.mjs:823), and a code-call with actionSeq closes an action as a result does (src/mcp.mjs:826).
- A body's verb closes its start with a code-call that names the start, as a top-level call closes its start with a result.
- The tools that only read are listed apart; every other tool is a side effect whose start is flushed before it runs (see perform and innerCall), so recovery can list it as open after a crash; a tool not on the read-only list is treated as a side effect.
- Only fetch, git_fetch, git_pull, git_push and ci_status carry the open-world hint (src/mcp.mjs:858), and the file verbs that reach outside the workspace are marked false (src/mcp.mjs:860-862); a tool that only records the run (next_context, finish) is not destructive; every tool carries a title and all three hints, set explicitly.
- The actions that run once the reply to a request is written are keyed by the request's id; a next_context reply clears the pending events it delivered, and only after its own write, so a crash before the write delivers them again.
- A reply is written only after the events so far are in the log, so the log holds every event a reply reports.
- A notification goes out on stdout without running afterReply, which holds the actions of a reply that is not yet written.
- The lifecycle events the worker writes: a code call is cut in the second horizon; the other kinds use the defaults in compact.mjs.
- The MCP servers configured for this worker are none until main starts them, and their tools are not in the served tool lists (src/mcp.mjs:169, 178-180); they are verbs on the surface (src/mcp.mjs:168, 170-171).
- A reload applies the leaf modules' new code between calls; the surface and the session's verbs are built from the new modules before anything is replaced, so a build that fails leaves the old code serving, and the core is told why; runs, jobs and the log are not touched.
- The hash of the served tool list is logged at each start; a resumed run whose list differs from its last start gets a tools-changed event with both hashes, because a changed description invalidates the host's prompt cache.
- At a server start the body directories of runs that have already ended are deleted; a run with no end event is left alone, because it may still be resumed.
- Without --task, the run's task is the prompt the session sends (the gm prompt's task argument), and the run says so in its start event.
- Under a supervisor, the end of stdin means the supervisor has gone, so the run is paused, not closed: a closed run stays closed, and a paused run has no end event, so the next start resumes it.

## Knowledge overflow from tools/ (2026-11-06)

Rationale the comment sweep moved out of tools/ (relay.mjs is held and unchanged). Each source comment was removed after its text was written here.

### tools/core.mjs

- tools/relay.mjs runs this file and passes the host's lines through it, so the host's connection never changes.
- The core runs the worker (src/mcp.mjs) as a child. When a module the worker loads changes (src/worker-modules.json) or a skill changes, the core holds new host requests, waits for the calls in flight to answer, pauses the worker (SIGTERM), starts a new one on the same run directory, replays the MCP handshake, and tells the host which of its lists changed, by comparing digests.
- The new worker resumes the run from its log. A call in flight is never interrupted or answered with an error.
- The core also runs the update check (tools/update.mjs). When a file under tools/ changes, the core replaces itself: the new code is checked and loaded first, then this core pauses its worker, and the new core takes over this process's stdin and stdout, so the host's pipe stays open.
- The new core starts its worker and answers on fd 3, and this process exits with code 75; the relay reads that the pipe is still in use, so it starts no second core.
- Every exit of this file pauses the worker first, so the run stays open.
- The probe loads this file and its imports, then stops before any side effect; a handover runs it before the new code takes over.
- The flag is true while a restart decides which list notices the host gets.
- The core keeps a digest of each list as the host last fetched it, by kind; host lines are held while the worker starts, restarts or the core hands over; host input after its last line break is kept.
- The core keeps the ids of host requests sent to the worker, with their methods; the ids of the host's run_shell calls in flight, which a cancel ends with no answer (see cancelShell); and the ids the core sent to the worker itself, with the function that takes each reply.
- Transitions waiting to run are a restart of the worker, or a handover to new code.
- --run-dir names the run directory of a fresh session; --runs with --resume resumes it; --runs alone starts a new one under it; with none of them the run is <workspace>/runs/<session>, so a run never lands in the checkout that holds this code.
- The start time of a process, in clock ticks since boot, is read from /proc; it tells a reused pid from the relay that started the session.
- The held lines and the input after the last line break are written only by a handover, so a respawn never replays them twice.
- The resident memory of a child process in MB is read from /proc; zero where /proc is missing, so the limit is not applied there.
- Host input is framed by the core itself, so the input after the last line break can be handed to a new core.
- A run_shell call is killed by a cancel, and the worker sends no answer for it (src/mcp.mjs, cancelRequest); the core stops counting such a request when its cancel passes, or a restart would wait for an answer that never comes.
- Any other request is answered by the worker, so it stays counted until that answer.
- A worker that exits 0 with the run open paused itself on SIGTERM (src/mcp.mjs pauseRun), so a restart follows at once and new calls are held.
- The worker's state for the update check: a report is taken once, by the next wait that is still open.
- A failed start retries by itself, with no change needed: 1 s, then doubling to a 30 s cap; calls that arrive while it is failed are answered with the failure text at once, so none is held silently.
- There is no timeout on a restart: it waits until every call in flight has its result logged.
- After a restart, the lists the new worker serves are compared with the lists the host last fetched; a kind that differs gets its list notice, a kind the host has never fetched gets none, and nothing is sent when nothing differs.
- A change to reloadable modules is applied in the running worker: the worker builds the new code beside the old and swaps it in only when every module loads; a refused reload leaves the old code serving, and the core says why; a worker that does not answer is restarted.
- A status file that is being written is read again at the next check.
- Transitions run one at a time: a restart is not queued twice, and a queued handover makes a queued restart unneeded, because the new code starts its worker itself.
- A refresh is redundant when a transition is queued: a restart announces the lists itself, and a queued refresh already covers this change.
- The end of this process pauses the worker first, with SIGTERM, so its run stays open for the next start.
- A skill file is served in place, so a change to it only refreshes the host's lists; it has its own timer, so a change to src/ is not lost.
- A crash this file can catch pauses the worker before it exits, so the run stays open for the respawn.

### gm-tool continue-setup

- It reads the rows (work/rows) and the git state, and writes nothing. It runs before any work starts: it plans the whole batch of actionable rows, and it prints the handoff only after the witness pass has run.
- Flags: --repo <dir> (default: the current directory), --extra <dir> (more rows), --before <file> (resolved row ids before the last pass), --pass <file> (the last pass record: attempted rows, each row's outcome, and witnessPass).

### tools/supervise.mjs

- Supervisor for the worker, run by tools/relay.mjs, which holds the host's stdio. It runs the worker (src/mcp.mjs) as a child.
- When a file under src/ or skills/ changes, it holds new host requests, waits for calls in flight to answer, asks the worker to pause (SIGTERM, then SIGKILL after EXIT_MS), starts a new worker on the same run directory, replays the MCP handshake, and tells the host that its tool, prompt and resource lists may have changed.
- The new worker resumes the run from its log. A call in flight is never interrupted or answered with an error: the restart waits until its result is logged.
- Every exit of this file pauses the worker first, with SIGTERM, so the run stays open: SIGTERM, SIGINT and the end of stdin all pause it. The worker also pauses if this file is killed, because it runs with --supervised yes.
- The worker is restarted when its resident memory is above a limit, checked after each line it sends (see onChildLine); a restart waits for calls in flight, and the run resumes from its log. The limit must be above the worker's own start, about 75 MB.
- The relay passes the run directory and the worker options in argv, and the start reason and the host's initialize in the environment; both are removed from the environment here, so the worker and its jobs do not inherit them.
- The worker's state, for the relay: running when a start or a restart has answered the handshake, failed when it did not. The relay reads this message and does not forward it to the host; the update check waits for it after a pull, to decide whether to roll back.
- The relay's probe is answered once this supervisor is running, so the relay knows the message loop is alive.
- The resident memory of a child process in MB is read from /proc; zero where /proc is missing, so the limit is not applied there.
- A failed restart retries by itself, with no source change needed: 1 s, then doubling to a 30 s cap; calls that arrive while it is failed are answered with the failure text at once, so none is held silently.
- There is no timeout on a restart: it waits until every call in flight has its result logged.
- The end of this file's stdin, or SIGINT, pauses the worker: ending the worker's stdin would close the run, and a closed run stays closed, so the worker is stopped with SIGTERM instead.
- A crash this file can catch pauses the worker before it exits, so the run stays open for the next start.
- The relay replaces this supervisor with SIGTERM; the calls in flight have all been answered by then, the worker is paused so its run stays open for the next start, and its jobs are stopped and logged.

### tools/update.mjs

- Updates from the repository. A checkout of gm is a clone of origin main, so an update is a fast-forward pull; a check fetches origin.
- When main is ahead, the checks run on the new commit first, in a clone of the checkout at that commit, so a commit they reject never reaches the checkout.
- A commit that changes src/ or tools/ must also load its core and start its worker there.
- The pull waits while a tool call, a body or a job is running, and it never runs in a checkout with changes to tracked files. Then the checkout is fast-forwarded, and npm ci runs when the lock file changed.
- A pull that changes a module the worker loads (src/worker-modules.json) restarts the worker, and the check waits for the worker's report.
- When the worker does not start after a pull, the pull is rolled back by a reset, except a pull that changed the core too: that one is reported and not reset.
- A diverged history is reported and left alone. A check that cannot reach origin is reported and skipped. The checks never throw.
- A pull that changes tools/, other than the relay (tools/relay.mjs), replaces the core, and its check waits for the worker unless the core is the same code.
- A push to origin reaches a running checkout within one check; the check is a fetch of origin, which changes nothing when origin has not moved.
- The targets refused by the gate or rolled back are kept with the reason. Until origin moves to another commit, a refused target is not tried again, so a broken commit on main is not pulled, failed and rolled back at every check.
- The gate runs in its own process, so a crash in it cannot take the caller down; it prints its verdict as JSON.
- The commit is checked in a clone of the checkout at that commit. The clone shares the checkout's objects and creates no branch in the checkout, so the checkout is not touched; its node_modules is shared with the checkout, or installed when the lock file changed.
- The new code must load and start before the checkout moves: the core is probed, then the worker must answer initialize. A commit that fails here is refused, so the checkout keeps the code that is running, and its worker keeps running.
- One check returns what it did as { state, ... }. busy() returns why the worker's work must not be interrupted now, or null; nextWorkerEvent(ms) resolves with the supervisor's next report of the worker's state, or null after ms.
- The candidate is checked again after the commit check, because a body or a job may have started while the commit was checked.
- The wait for the restart starts before the pull, so the worker's report of it is not missed.
- A pull that changes the core replaces it: the new core is checked and loaded before it takes over, and it starts the worker itself, so its take-over is the worker's answer; a core that is the same code takes over with nothing to do, so the worker's report decides.
- The wait returns the next report that the worker is running, or null at the deadline; a report that it failed is an old attempt, because the supervisor keeps retrying the broken code until the checkout is reset, so it is not taken as the outcome of the rollback.
- A rollback undoes a pull: the checkout goes back to the commit before it, and the worker is restarted on the old code by the core's watch on src/ and skills/. The rollback is logged; when the worker does not start on the old code either, the state is stuck, for a person to check.
- The pull waits and is tried again soon, so a body or a job that ends does not wait for the next check; it is logged once for each wait.

## Subagent concurrency cap (2026-11-06)

- Default: 8 in-flight calls, `DEFAULT_MAX_INFLIGHT = 8` (src/mcp.mjs:128). `--max-inflight` overrides it (src/mcp.mjs:1033) and it reaches `createSession` as `maxInflight` (src/mcp.mjs:215).
- Enforced in `startCall` and `drain` (src/mcp.mjs:509): a call waits while `active.size` is at the cap. Every tools call request enters through src/mcp.mjs:466, so a subagent on the parent's connection (`next_context({ child: true, run })`, `run_code`) takes a slot from the same 8 as the parent.
- The cap is per serve process. A separate session has its own process and its own 8 slots.
- Native enforces the same cap. The default is native/components/mcp/include/gm/mcp.hpp:32; `--max-inflight` is parsed by positive_int_flag (native/components/host/options.cpp), which the relay runs in run_serve before it starts the worker (native/components/host/serve.cpp): a value that is not a positive integer exits the relay with status 1 and the text "--max-inflight must be a positive integer" (tools/check-relay-exit.mjs). run_serve refuses a missing workspace and an empty --task the same way, and reads --task as Node does: the file it names, or else the text, trimmed (task_of). The worker checks the same things again. The queue is in native/components/mcp/server.cpp (pump_calls): tools calls start in arrival order, and at most max_inflight run at once. tools/check-inflight.mjs holds a ninth call until one of eight ends.

## Whole-tree grep scan, no file-count budget (2026-11-06)

- The 4096-file scan budget (MAX_SCAN_FILES, src/search.mjs and native/components/search/search_impl.cpp) is removed from both trees. A scope all grep reads every tracked and untracked file the walk lists, and stops only at the byte budget (MAX_SCAN_BYTES, 32 MB) or the deadline (SCAN_DEADLINE_MS, 10 s); either one sets scanTruncated and the "scan incomplete" footer.
- Witness, the same scratch repository on both trees: 4200 tracked files under a/ and NEEDLE_TOKEN in zz/last.txt. grep scope all, limit 20 returns "zz/last.txt:1 NEEDLE_TOKEN here", scanTruncated false, scannedFiles 4202, scannedBytes 24124, identical on Node and native.
- tools/check-search-root.mjs holds the same case, so a file-count budget coming back fails the gate.

## Body console drained and logged, capped (2026-11-06)

- Finding, native: a run_code body that called console failed with "console is not defined" (witness: serve on build/release, body `console.log('hello from body'); return 1;` gave {"ok":false,"error":"console is not defined ..."}). Finding, Node: console worked, and src/runcode.mjs drained the worker's stdout and stderr with no reader, so the output was dropped without a trace.
- Change: the body's console is a sink on both trees. Each line goes into the body's console buffer, one event per body is logged at the body's end as body-console {body, step, lines, dropped, bytes}. The cap is 200 lines and 8 KiB of UTF-8 per body; each line is cut at 512 bytes on a character boundary; lines past the cap count in dropped. Objects format as JSON and other values as String, the same rule in src/body-worker.mjs and in the bootstrap of native/components/quickjs/runcode.cpp.
- Native: ConsoleBuffer in native/include/gm/runcode.hpp is held by BodyControls, and native/components/quickjs/engine.hpp points the session at it. The server logs the event on the job thread before body_finished (native/components/mcp/server.cpp, log_console).
- The run_code description sentence changed, on both trees: the old "is not returned and is not logged" became false. The served tool text changes once, so the prefix hash changes for the first run after this build; G3 numbers across that boundary need that note.
- Witness, the same flood body on both trees (300 console.log lines of 100 characters and one console.error): 76 lines kept, 225 dropped, 8188 bytes; the reply stays {"ok":true,"output":"1"}. tools/check-console.mjs holds this, the format case and the 512-byte cut (a 600-byte line of three-byte characters keeps 510 bytes), and checks that stdout stays JSON-RPC.

## Native body has no setTimeout (documented gap, 2026-11-06)

- Witness, native serve on build/release, body `await new Promise((r) => setTimeout(r, 60000)); return 1;`: {"ok":false,"error":"setTimeout is not defined ... (<body>:2:58)"}. Node runs the same body with setTimeout defined.
- Effect: a body that waits on a timer fails on native only. The parity harness does not cover it.
- Recorded for the owner, not implemented in this cycle.

## Documented gaps: console sequence numbers, stop order and prefix hash (2026-11-06)

- run_code console flood, run_code console format, run_code background console: documented gap. Node logs refusal and code-load events earlier in the run that native does not, so the sequence number of the body's events is one or two lower in native. The result and the console output match; only the sequence field differs.
- query_log body-console: documented gap, the same cause. Its seq and body fields are sequence numbers, and native's are one or two lower.
- finish: documented gap, accepted by the owner. A background body that finish stops logs its last code-call and its body-console after the finish result in Node and before it in native, so native's finish sequence is two higher. Node's order is the reference; nothing here changes it.
- next_context prefixSha (parity row 1): documented gap. The run_code description changed, so the prefix hash differs; it is not a sequence-number gap and not an after-finish row. Not mapped to a category in the Debt review above.

## Push to update: per-target publish, 15-minute check, three versions kept (2026-11-08)

Owner instruction: every push to main ends up as a gm update through the GitHub CI flow, with no manual step. Three gaps blocked it, each fixed here.

- Gap 1, one failing target blocked all. publish needed build and build-windows, so one failing target skipped publish for every target. Change: publish runs with always() and publishes each target that built. A target that did not build keeps its previous archive: tools/release-manifest.mjs carries that target's entry (with its own version) from the previous manifest, if its archive is still on the release (--previous, --present). The run summary lists each target as built, failed (carried), or missing. publish stops only when no target built.
- Gap 2, six-hour check. The relay checked the latest manifest every six hours. Change: kUpdateInterval is 15 minutes (update.hpp). The check was already a conditional request (If-None-Match, a 304 when the release is unchanged). update_once now downloads only when the target's archive sha256 differs from the installed one; is_newer was removed, because a carried target keeps an older version and would otherwise re-download on every check. Each manifest entry has its own version, read by parse_manifest.
- Gap 3, unbounded assets. publish already prunes to the newest three versions (gm-tool prune-release-assets --keep 3 (formerly a Node script)). Witness: latest held 20 assets (three versions of six archives, plus manifest.json and SHA256SUMS). The prune dry run on that list prints nothing, and on a four-version list it prints the oldest.
- Owner decision needed: a target that fails for more than two pushes in a row loses its carried entry once its archive is pruned. Clients then report "the manifest has no build for <target>" until it builds again. Keeping that build would break the three-version rule.
- Witness, commit 0025140 (rebased on de46d25 after a push rejection; gate exit 0, {"gate":true,"failed":[]}). Release run 42458403534: six builds and publish succeeded. `curl https://github.com/AnEntrypoint/gm/releases/download/latest/manifest.json` gave version 0025140-260, commit 0025140fe5f2ef5cc0bb58384a49bc9ce2494919, and every target at version 0025140-260.
- Witness, client on a scratch copy of the local build (7be1790-dev, not the installed gm): `gm update` gave {"ok":true,"updated":true,"from":"7be1790-dev","to":"0025140-260","commit":"0025140fe5f2ef5cc0bb58384a49bc9ce2494919","target":"x64-linux","status":"updated"}. The second check sent the stored ETag as If-None-Match: curl returned HTTP 304, and `gm update` returned "already current". `gm --version` of the updated scratch copy printed 0025140-260 (0025140).
- Not witnessed: a failed target carried on a real release (only the manifest tool was run on scratch inputs, with arm64-windows carried); the 15-minute timer across a long run; the update path on Windows, macOS and arm64 beyond CI builds. The installed gm on this machine is unchanged; its replacement is the owner's decision.

## Publish refuses a partial release (2026-12-05)

Decided by the dispatcher on 2026-12-05, after release run 47406344403: its arm64-macos job was cancelled before any runner took it, and publish carried that target's archive forward from 4cab491, so latest held f81f67c with an older arm64-macos file. This withdraws the carry-forward of Gap 1 above. Change: gm-tool release-manifest reads only the run's archives; for each target in gm::kTargets with no archive it prints "::error::no archive for <target> in this run" and exits 1 before it writes manifest.json. The --previous and --present inputs and release.yml's step that read the published release are removed. A loud failure is kept over a stale binary under a new version; the change is reversed by restoring the carry-forward from the commit before this one.

## run_code returns an object or array as a plain JSON value (2026-11-08)

Friction: every run_code reply carried the body's return value as a JSON string in `output`. An object or array was escaped twice inside the reply, so each reply paid for the escapes. Witness on the unmodified native build (run dir /tmp/gm-probe/ws-before, binary /tmp/gm-probe/gm-before): `return { a: 1, b: [1, 'x'], c: 'qt' };` gave `outputType` string, and `return [1, 'two', { three: 3 }];` gave a string too.

Decision: a return value that is an object or array, with JSON text within the output cap, is `output` as that plain value. Strings keep their form (`return 'probe'` stays `"probe"`), and so do numbers, booleans, null and undefined. A value over the cap keeps the cut form (a JSON string of the summary, `truncated` true). The logged copy keeps the JSON text (`logged_for` in native/components/mcp/server.cpp and `loggedFor` in src/tools.mjs), so the log, query_log and the next_context feed keep their shape. The Node reference (src/runcode.mjs, src/tools.mjs) and native change together, and the parity harness reads the array from `output` directly (native/tests/parity/run.mjs). Not covered: a background body's value through job_status (still a JSON string), and an object over the cap.

Witness, native build of 1e2bc87 (probe /tmp/gm-probe/shape.mjs over /tmp/gm-probe/ws-after): `return { a: 1, b: [1, 'x'], c: 'qt' };` gave an object as output; `return [1, 'two', { three: 3 }];` gave an array; `return 'probe';` stayed a string; `return 42;` stayed the string "42". Parity (native/tests/parity/run.mjs, Node reference at 1e2bc87): before the change 21 of 93 match and 2 differ (alternation node and native, .hits); after the change 23 of 93 match, 47 native-ahead, 23 documented-gap and 0 differ. The two alternation rows changed from diff to match, and that change is unexplained: I did not isolate a cause, and the run_code change is not claimed to fix them. The dotenv rows read the verb reply through verbOutput, which takes both shapes. Friction: the harness needs `npm ci --ignore-scripts` in the repo first; without node_modules the Node reference cannot load acorn and the harness stops at startup and names that step.

## read_file truncation: the reported case does not reproduce; the check reads object output (2026-11-08)

Report: a peer saw `read_file` with `limit` return partial content with `truncated` false. Not reproduced. A 200-line file (`/tmp/gm-trunc-repro-1794123715726/f.txt`, 1692 bytes) read with `{ path, offset: 0, limit: 50 }` on the installed build 5492923-262 returned `truncated: true`, `next: 50`, `totalBytes: 1692`, `hint: "pass offset: 50 and limit: 150 to read the rest"`, `notice: "truncated at 391 of 1692 bytes; pass offset: 50 and limit: 150 to read the rest"`, `nextOffset: 50`, `digest: "2d309fa11b9214d1"`, with 50 lines of output. The earlier build (de46d25) gave the same `truncated`, `next` and `totalBytes`, and no `notice`.

Also run on the installed native build and on the Node reference (`src/tools.mjs` readLinePage and readCharPage): a 2.3 MB, 200000-line file (lines and chars, default and limited, offset at the end), a 25000-character last line with no newline, and `skill://gm/SKILL.md` with offset and limit near the end. Every read that leaves content after its slice had `truncated: true`, and every read that reached the end had `truncated: false`.

Decision: no read_file change. tools/check-read-truncation.mjs (retired 2026-11-11) read the native run_code output as a JSON string, which 1e2bc87 changed to a plain value, so the native half failed with "[object Object] is not valid JSON". It now reads both shapes. `node tools/check-read-truncation.mjs /config/.gmnew/current/gm` passes: native lines, native chars, the small file, and a returned page cut by the reply cap.

Witness: `node tools/check-build.mjs build/release` gave "conformance: 83 passed, 0 failed of 83 checks in 24 scenarios" and "check-build: gm stamp 5492923-dev". Parity: "23/93 scenarios match, 0 cutover-expected, 47 native-ahead, 23 documented-gap, 0 differ", the same match and differ counts as the baseline.

Fixed after this check, one section each below. Before lines were read on the installed build 5492923-262; after lines on a native build of c894b4c plus these changes, and on the Node tree.

## job_status truncated only while content remains (2026-11-08)

Job of 30000 characters, `gm.job_status({ job, offset })`:
- before, native: offset 20000 `{"ok":true,"state":"exited","total":30000,"offset":20000,"next":null,"truncated":true,"outLen":10000}`; offset 30000 `{"ok":true,"state":"exited","total":30000,"offset":30000,"next":null,"truncated":true,"outLen":0}`. Node: offset 20000 and 30000 both `truncated` true.
- after, native and Node: offset 20000 `"offset":20000,"next":null,"truncated":false,"outLen":10000`; offset 30000 `"offset":30000,"next":null,"truncated":false,"outLen":0`.
- Fix: `truncated` is `end < length` in src/tools.mjs:280 and native/components/verbs/job.cpp:524.
- Judgment call: a default tail read (no offset, output over 20000 characters) now reports `truncated:false` with `offset` above 0. The omitted head is before the slice, not after it; read from `offset:0` to get it.

## query_log field pages truncated only while content remains (2026-11-08)

`gm.query_log({ seq: 904, field: "tool", offset })` on the 10-character field "job_status":
- before, native: offset 6 `{"ok":true,"output":"atus","total":10,"next":null,"truncated":true}`; offset 10 `{"ok":true,"output":"","total":10,"next":null,"truncated":true}`.
- after, native: the same two calls return `"truncated":false` with `next` null.
- Fix: native/components/verbs/verbs.cpp:148 (field_page) and native/components/quickjs/query.cpp:21 (the GM_FIELD_PAGE branch). The Node queryField (src/tools.mjs, `truncated: next !== null`) was already right.
- Fixed in the section below: native field_page threw `basic_string::substr` when offset was past the field end.

## Node skill:// read honours offset, limit and unit (2026-11-08)

`gm.read_file({ path: "skill://gm/SKILL.md", offset: 2, limit: 3 })` on a 12-line served text:
- before, Node: `{"ok":true,"output":"line 0\nline 1\n...line 11\n","uri":"skill://gm/SKILL.md","mimeType":"text/markdown"}`, the whole text and no paging fields.
- after, Node: `{"ok":true,"unit":"lines","output":"line 2\nline 3\nline 4\n","total":12,"offset":2,"next":5,"truncated":true,"totalBytes":86,"hint":"pass offset: 5 and limit: 7 to read the rest","notice":"truncated at 21 of 86 bytes; pass offset: 5 and limit: 7 to read the rest","nextOffset":5,"digest":"4dbf95dac7b2"}`. Offset 10 limit 5 returns the last two lines with `truncated:false`, `next:null`. `unit:"chars"` pages by characters. `unit:"bytes"` is refused with `unit must be lines or chars`.
- before, native, installed build: `gm.read_file({ path: "skill://gm/SKILL.md", offset: 5, limit: 3 })` gave `"unit":"lines",...,"total":149,"offset":5,"next":8,"truncated":true,"totalBytes":18713,"hint":...,"notice":...`, with no `nextOffset` and no `digest`; a `unit:"chars"` read had no `unit` field.
- after, native: the same call adds `"nextOffset":8,"digest":"d51255f82df04019"`. A chars read adds `"unit":"chars"`, `nextOffset` and `digest`. Offset 148 limit 5 returns the last line with `truncated:false`, `next:null`.
- Fix: src/tools.mjs:140 (readServedSkill, new), :175 (read_file routes skill:// there), :65 and :75 (readCharPage and readLinePage take the served text as `source`); native/components/verbs/verbs.cpp:353 (the served branch of read_file, which now also checks offset and limit, as file reads do).
- The Node skill reply drops `uri` and `mimeType`; the native reply never had them.

## update.cpp helpers removed (2026-11-08)

native/components/host/update.cpp: `commit_prefix` and `newer_build` had no callers (grep found only their definitions). `build_number` was used only by `newer_build`, so it went too. The release build after the change exits 0 with no warning lines.


## query_log field page past the end returns an empty page (2026-11-08)

`gm.query_log({ seq, field: "tool", offset })` on a 9-character field ("read_file"), before on the installed build 5492923-262 and after on a native build of 26dad3c plus this change:
- before, offset 50: `{"ok":false,"error":"basic_string::substr: __pos (which is 50) > this->size() (which is 9)"}`
- before, offset 9: `{"ok":true,"output":"","total":9,"next":null,"truncated":true}`
- before, offset 4: `{"ok":true,"output":"_file","total":9,"next":null,"truncated":true}`
- after, offset 50: `{"ok":true,"output":"","total":9,"next":null,"truncated":false}`
- after, offset 9: `{"ok":true,"output":"","total":9,"next":null,"truncated":false}`
- after, offset 4: `{"ok":true,"output":"_file","total":9,"next":null,"truncated":false}`
- Fix: native/components/verbs/verbs.cpp:148-149 (field_page) clamps the start to the field length before slicing: `from = min(offset, size)`, `end = min(from + width, size)`, `substr(from, end - from)`.
- The quickjs GM_FIELD_PAGE branch (native/components/quickjs/query.cpp:21) already returned an empty page: JavaScript slice with a start past the end gives "", so it needed no change.

## Four fixes from fx's run: run owner, child task, job names, profile per project (2026-11-09)

- Run owner (native only). next_context followed a run's successor with no owner check, so a second connection pointed at a live run got that run's task and events. Each run now records its owner (the relay pid, passed as --owner to the worker); a connection adopts only an unowned run or one whose owner is dead, and a foreign run is refused with "this connection cannot continue it". Node (src/run.mjs currentRunDir, src/mcp.mjs reopen) still follows successors blindly: its owner token has to come from tools/core.mjs, a singleton whose change restarts live workers, so it is a decision.
- Child task (decision, reverses 2d41445's "a child context cannot write the parent run's task" for owner replacements). A child context (child: true) may replace the run task with owner:true, in both trees, under the same rules as the owner. An unmarked child replacement is still refused, because a child cannot reach the first-step correction (child_context needs run_started). task_set still refuses children. This is the owner's decision as fx reported it.
- Task refusal names the call (2026-11-10). A task replacement after the first step stays refused without owner:true, because accepting it unmarked reverses fcb84df's task-leak fix. The refusal now names the call that unblocks it: next_context({ task, owner: true }), next_context({ child: true, run, task, owner: true }), or gm.task_set({ task, owner: true }) from run_code. jayzee's A2 refusal (actionSeq 151) gave only the flag name.
- Body cutoff and restart orphans (2026-11-10). The default run_code timeoutMs is 100000 ms, under the MCP client's 120 s limit, so a body returns its job id before the client backgrounds it. next_context waitMs is capped at 100000 ms in both trees (Node was 300000). A restart reaps every body ledger in jobs/*.pids, not only the ledgers of jobs with a status file.
- Job names are per run. The job table is keyed by the run's jobs dir plus the name, so two runs may each start a job "build". finish, max_steps and stdin EOF now close a run's running shell jobs (close_jobs, run-ended), which Node's endRun already does. Node has no collision and is unchanged.
- Browser profile per project in Node too: src/mcp-client.mjs sets PLAYWRITER_PROJECT_DIR to the spec workspace, unless the entry's env sets it, as native does. Witness: the profile witness on /tmp/gmfix/nodegm passes.
- README.md pin: pw#1488a92 everywhere (defaults/mcp.json, README, AGENTS.md no longer names a number).


## Feed delta (2026-11-09)

Decision: next_context returns the events since the last step in full, and nothing else from the log. The two-horizon replay (H1 14 and H2 12 events, compact records of earlier events) is removed in both trees, with its zone-2 record path. query_log reaches every older event. The native window read starts at the step's shown total, so it reads no event before it except an action that a new result names.

Cause: the replay put the events of the last 26 steps back into every reply, so each step paid for them again (about 5.8 KB of which 13 of 16 events were repeats in the witness below).

Witness, the same 25 run_shell calls on each host, then two plain next_context calls (scratch workspaces, deleted after the run):

| host | first call total | second call events, bytes, replayed | third call events, bytes, replayed |
|---|---|---|---|
| installed f14c5b7-281 (before) | 110 | 79, 21505, 2 | 16, 5760, 13 |
| native dbed8fb (after) | 110 | 77, 21406, 0 | 3, 2920, 0 |
| Node (after) | 106 | 103, 21268, 0 | 2, 1837, 0 |

Native and Node differ in total because native logs a few startup events that Node does not (parity native-ahead). Each event remains bounded by the 2000-character cap, so the second call is still up to 20000 characters when a step covers many new events.

## Job kill statements (2026-11-09)

Decision: every job kill names its cause in a statement field: timeout, lifetime, cancelled by job_stop, restart, run ended. The statement goes on the job status, the job event, the job-killed record, the job_stop reply and each entry of next_context jobsKilled. The reason stays as it was.

Cause: only the timeout kill had a statement; the other reasons were a bare word in the log and in the reply.

## Job and body lifetime (2026-11-09)

Decision: one job lifetime, 3600000 ms, in both trees and for both shell jobs and background bodies. It is the Node default (DEFAULT_JOB_LIFETIME_MS in src/mcp.mjs and src/tools.mjs) and the default of the native JobTable (core_verbs.hpp). The native body lifetime was 1800000 ms in mcp.hpp, a separate constant: a background body was killed at 30 minutes in native and at 60 minutes in Node.

Cause of the disagreement: three constants, one per layer, set independently. The witness that reported "not killed after 34 minutes" was a shell job (job_start, JobTable, 3600000 ms), which is correct at its own value.

Consequence: a shell job's lifetime equals the largest timeoutMs job_start accepts (3600000), so the job reaches its deadline first and reports reason "timeout", never "lifetime". The lifetime reason is reachable only for background bodies. This is recorded, not changed: a lower job lifetime would change what job_start accepts, which is a decision for the owner.

## Restart keeps shell jobs (2026-11-09)

Decision: a worker restart does not end a shell job. The job's shell runs through a wrapper that writes its exit code to jobs/<name>.exit (native spawn_shell_job in native/components/verbs/job.cpp; wrapShell in src/tools.mjs). The restarted worker adopts a job whose pid is alive (native adopt_orphan/adopt_job, Node adoptShell) and keeps its remaining timeout, computed from the startWall in the status file; it settles a job whose exit file exists with that exit code. Only a job with no exit file and no live process is logged as killed with reason restart. Background bodies are still killed at a restart (their stop_orphans path is unchanged), and the body reaping ledger is unchanged.

Cause: a restart killed every running job in the worker's process group, so a long build or test started with job_start ended with reason restart and empty output, even though the job's own process was still running. The owner asked for this to be a gm defect, not a documented behaviour.

Witness, before, native (tools/check-restart-jobs.mjs build/release/native/components/host/gm, before this change): the job was killed with reason restart and its output was "". Node before (same check, node): 6 failures, including "after the restart the job's process is gone" and "after the restart job_status reports killed, expected running".

Witness, after, native: restart-jobs-check: ok (native: binary mtime changed ... the job's process was alive 614 ms after the trigger; the restart answered in 594 ms; the job exited 0 with output "done" at 8003 ms; carry-over events 1; killed with reason restart 0).

Witness, after, node: restart-jobs-check: ok (node: SIGTERM to the Node worker ... alive 227 ms after the trigger; exited 0 with output "done" at 7969 ms; carry-over events 1; killed with reason restart 0).

Regressions after the change: check-job-bounds.mjs and check-stop-fetch.mjs pass on both engines, and tools/check-build.mjs runs check-restart-jobs.mjs in its list.

Parity: status now carries startWall on both engines, so the job_status row no longer differs (Node previously lacked it). startWall is a volatile key in native/tests/parity/run.mjs. The harness reference defaults to the committed HEAD (--ref-source head), so uncommitted Node edits are not compared unless --ref-source working is given; the score with --ref-source working is 17 match, 54 native-ahead, 22 documented-gap, 0 differ, identical on two consecutive runs.

Caveats, recorded: adoption trusts kill(pid, 0), so a pid reused by another process is adopted until the exit file appears; the native poller stops 10 ticks after a kill request, so a process that ignores the kill is left running; an adopted job whose timeoutMs equals the lifetime reports lifetime, where a fresh job reports timeout (the status does not record which limit applied); Windows has no wrapper and a job orphaned there settles as killed (not witnessed on Windows).

Superseded: the embedded txiki.js runtime (2026-11-10) is removed; the code runner is edge.js, pinned in tools/edgejs/pins.json (specs/txiki-removal.md stage 5).

## run_code reply cap for text is 6000 characters (2026-12-22)

Decision: a run_code reply whose result is a string holds at most 6000 characters inline (kTextOutputCap in native/components/mcp/server.cpp); a structured result (object or array) keeps 20000 (kOutputCap). A longer result is cut to its first part, marked truncated, and outputPath holds all of it. Reason: a body that returns file text must not flood the model's context, so the caller pages the rest with gm.read_file. Job values and job_status pages keep 20000 (kOutputCap and kOutputPage), since they are not run_code replies.

## run_code on edge.js (2026-11-28)

- Decision (owner, 2026-11-28, specs/edge-js.md stage 1): gm is native code apart from the code runner, and the code runner's engine is edge.js (wasmerio/edgejs) in place of the embedded runtime that preceded it. Its vendor tree, patches and tooling are deleted, and the reds and checks that pinned them with them. gm-tool continue-setup is now gm-tool continue-setup (native/components/tool/continue_setup.cpp), so gm keeps no JavaScript outside the runner.
- Pin: edge.js 0.2.5, commit 57af3635598b30ab50fa163328c1ece5d373dc91 (sha256 of its git archive 9921ef1470b9719f2b87a5e09e4bf7e7c50ce0ddd7f03fcf029d2948650ede24), napi f33cd8afc9f2628d5379d8fbd84074794d5827bd, quickjs fcf1604905689e8f878ba300f2ede419a94df38e (tools/edgejs/pins.json). The engine is QuickJS-NG: no measurement asked for V8 (deadlines, host calls, node builtins, fetch, worker_threads and concurrent envs all passed on it), and V8 would need clang and lld 20 and a prebuilt V8.
- Shape: native/components/edgejs. edge_shim.h is a C ABI of seven functions over edge_runtime (init, create with a host callback, run a script file, terminate, free); engine.cpp owns the session clock (host time excluded), a watchdog thread that terminates a run past its deadline or cancel, and the runner file; runner.cpp is the one JavaScript file (body, query, stringify and leaf kinds behind one host bridge). run_code bodies keep the gm object and gm.verbs and gm.try; require is a real Node require rooted at the project, so node: builtins, process.on and fetch work; the third body parameter tjs is gone (a body is (gm, require, data)).
- Cost, measured on the spike: env creation 0.6 ms, bootstrap 100 to 145 ms per run (the old runtime was pre-created), release 9 ms; resident memory flat over 20 runs. Four concurrent envs need creation and bootstrap serialized, and the process-wide CLI init must not run (AGENTS.md, edge.js).
- Windows (decided 2026-11-28 by the dispatcher: build edge.js for MSVC if its CMake supports it, otherwise keep the answer and record why): kept off. edge.js's own CI (.github/workflows/test-and-build.yml) has Linux and macOS jobs only, its README lists Windows under 0.x production readiness, 19 of its source files carry _WIN32 branches that no CI builds, and this host has no MSVC toolchain, so a Windows build cannot be tried here and CI cannot be trusted to be the first try. The MSVC build sets GMNEW_EDGEJS off and run_code answers "run_code needs edge.js, which this platform build does not carry". The browser build of run_code is gone with the vendor tree; stage 3 of the spec replaces it.
- Changes that break callers (pre-alpha, owner-approved): a body is now (gm, require, data), the third parameter tjs is gone; node: builtins, process, fetch and worker_threads are available to a body, and the old refusal text for node: imports is gone; process.exit(n) ends the body and requests exit code n like process.exitCode; a body pays 100 to 145 ms of bootstrap; a relative or bare import in an ESM body resolves through Node's loader from a module file under the project's .gm/run-code; the freddie parity probe (tools/phase-b/parity-body.js, rpc-until.py, parity-verdict.py) is dropped for check-run-code-edge, and freddie runs its own parity on edge.

## read_file inside run_code is not cut by the server (2026-12-22)

Decision: a read_file result that a body receives is whole. The server no longer cuts it to 4500 and 1500 characters with a hint (kBoundedVerbs and bounded_output are removed; run_shell and run_code replies were never bounded there). A chars page holds up to 30000 characters (marker.hpp kReadPageChars), and a whole read returns any file up to 1048576 bytes. Witness: check-read-page-size.
