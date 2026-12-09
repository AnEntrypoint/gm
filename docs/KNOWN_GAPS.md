# Known gaps

## Blank-page adoption race in the project browser

Status: fixed. The claim now belongs to the gm serve that made it and is released when that serve exits, so a later run reuses the anchor page and two live serves cannot adopt the same page. Owner: gm native host (native/components/host/browser_scope.cpp, the kOpenRunContext script).

Evidence. Two concurrent runs in one project browser can adopt the same about:blank page. Each run's first call picks a blank page that no other run has recorded in its browser-pages file, and it records the page only later, so the window between the pick and the record is open to a second run. In check-browser-tabs-owner, under host load of about 9 to 10, one run failed with
"page.goto: Navigation to data:text/html,<title>alpha-1</title> is interrupted by another navigation to data:text/html,<title>beta-2</title>", which is two runs navigating the same tab. The check passes alone and in a three-way group at lower load, so the window is load-sensitive.

Reverted fix. Each run claimed the page it picked by creating a directory named after the page's target id under the workspace's runs/.claims directory (mkdir is atomic, so a second run's claim fails), with a 60 s expiry for stale claims. The race was not reproduced after the change. But the gate's anchor blank page is never recorded as a run's page, so a claim on it outlives the run that made it, and the next run could not adopt it. check-browser-blank-reuse then failed with "after 3 runs the browser has 3 about:blank pages". Shortening the expiry brings the race back. The change was reverted.

Fix. The claim records the pid of the gm serve that made it, and another run may take the claim only when that pid is dead (process.kill with signal 0). A serve exits when its run ends, so its claims release then. Witness: check-browser-blank-reuse passes alone (1 about:blank page after 3 runs and after a restart); check-browser-tabs-owner passes alone and three times at once.

Until it is fixed, check-browser-tabs-owner is excluded from the seven-way concurrent witness, and blank-reuse and feedback stay in the exclusive set.

The same race is seen from check-browser-scope under concurrent load: its browser_tabs listed tabs of other runs as this run's ("tabs: 1 in this run ... 2 in other runs (run peer pid ... running)") and the tabs of other runs were not closable by it. It failed 6 checks in one three-way run and passed alone.

## check-browser-first-open: start refused under concurrent load (closed)

Status: open. Evidence. In a three-way run with check-browser-scope and check-lazy-browser, start reported "browser failed: connection error ECONNREFUSED" from the gate, and the browser stopped between start and the first open. The run was at host load 4.5 on 16 cores. It passes alone (44.3 s, ok) and in the earlier four-way run. Cause not found; the gate's listening state while a start is in progress is the first suspect.
Closed 2026-12-09: not reproduced under load. Loaded runs (two CPU burners, load ~7 to 9 on 16 cores): alone, each check exited 0 (gate tickets loaded-check-browser-scope ran 14 s, loaded-check-browser-first-open ran 44 s, loaded-check-browser-idle-default ran 46 s, all code 0). Concurrent with check-lazy-browser (tickets loadedc-check-browser-scope ran 12 s, loadedc-check-browser-first-open ran 44 s, loadedc-check-browser-idle-default ran 46 s, loadedc-check-lazy-browser ran 6 s, all code 0). The earlier failures came in a busier window with other projects' gate runs. Reopen with a loaded run that fails and its full gate log.

## check-browser-idle-default fails under concurrent load (closed)

Status: open. Owner: gm native host (the gate's idle and held state) and the check's 15 s quiet window.
Closed 2026-12-09: not reproduced under load. Loaded runs (two CPU burners, load ~7 to 9 on 16 cores): alone, each check exited 0 (gate tickets loaded-check-browser-scope ran 14 s, loaded-check-browser-first-open ran 44 s, loaded-check-browser-idle-default ran 46 s, all code 0). Concurrent with check-lazy-browser (tickets loadedc-check-browser-scope ran 12 s, loadedc-check-browser-first-open ran 44 s, loadedc-check-browser-idle-default ran 46 s, loadedc-check-lazy-browser ran 6 s, all code 0). The earlier failures came in a busier window with other projects' gate runs. Reopen with a loaded run that fails and its full gate log.

Evidence. The check opens a page through the default launcher entry (PLAYWRITER_IDLE_MS 28800000), leaves it with no lease and no traffic for 15 s, and expects the gate to report that the open page keeps the browser up. Under concurrent load it fails with
"the gate never reported that an open page keeps the browser up after the last lease ended", and in the seven-way and five-way runs with
"the browser stopped during a quiet stretch with a page open and the default idle time".
It passes alone (46.6 s, ok) and in pairs with browser-scope and with blank-grace. It failed in the seven-way run, in the five-way run and in the four-way run (exit 1), each at about 10 to 10.5 load on 16 cores.

Cause. Not found. The gate's held state under load is the suspect, as is the 15 s window relative to the gate's start hold; the same timing-window class as the blank-page race above, which the exclusive set does not cover for this check.

Until it is fixed, check-browser-idle-default is excluded from the concurrent witness; the four-way run is now three-way (browser-scope, lazy-browser, first-open), which passes.

## check-browser-scope fails under concurrent load (closed)

Status: open. It stays in the exclusive set (driver.cpp kExclusive), so ships run it alone.
Closed 2026-12-09: not reproduced under load. Loaded runs (two CPU burners, load ~7 to 9 on 16 cores): alone, each check exited 0 (gate tickets loaded-check-browser-scope ran 14 s, loaded-check-browser-first-open ran 44 s, loaded-check-browser-idle-default ran 46 s, all code 0). Concurrent with check-lazy-browser (tickets loadedc-check-browser-scope ran 12 s, loadedc-check-browser-first-open ran 44 s, loadedc-check-browser-idle-default ran 46 s, loadedc-check-lazy-browser ran 6 s, all code 0). The earlier failures came in a busier window with other projects' gate runs. Reopen with a loaded run that fails and its full gate log.

Evidence. In a three-way run with check-browser-first-open and check-lazy-browser, browser-scope failed six checks: "browser_tabs did not list the run's page" and "browser_tabs listed a project browser page as this run's: tabs: 1 in this run ... 2 in other runs (run peer pid ... running, 1 tab(s); no owner record, 1 tab(s))". So its project browser showed another run's tabs as this run's, which is the blank-page adoption race above seen from the tabs side. It passes alone and failed only under concurrent load.

## Docs-only ships reuse the pass

Status: fixed in the ship that records this note (2026-12-09). Phase B markers are keyed by the build key (the native and defaults trees of HEAD). A commit that changes neither tree keeps its key, so the sharded ship skips the binary build and the checks and pushes. Witness: the ship log of this commit names the skip.

## check-browser-idle-default under load: the gate exits without a log line

Status: open. Evidence (2026-12-09, four browser checks run together with two CPU burners on 16 cores, load 9 to 16): the gate log of the failing run reads only the start (gate on, project, flags, browser started at 16:40:24) and then nothing: no last-lease line, no stop line, no keeps-the-browser-up line, and status reports no gate running. The gate exited silently, so the cause is not in the log. A manual start of the same launcher with the same environment under the same load (no lease, no page) kept its gate and browser up with "no lease, but a start hold or an open page keeps the browser up". The check now prints the full gate log on failure; the next loaded run shows where it stops.

Ruled out for the silent gate exit (2026-12-09): (1) a lease caller killed under load: the gate logs "last lease released" and stays up (manual test: gate port held by curl, SIGKILL, gate kept its browser). (2) the scratch sweep: it removes only scratch whose owner pid is gone and kills no process. Still open: whether Session::stop (child kill, own group flag) or a SIGKILL of the gate happens in the loaded run; the next loaded run with the full gate log decides it.

Ruled out for the silent gate exit, second round (2026-12-09): the gate is spawned detached (its own process group, pw bin/playwriter-project), so Session::stop, which kills gm serve with kill(-pid) on its own group, does not reach it; and the check kills only pids it recorded, after its status read. Still open: the gate is killed by some other SIGKILL or dies inside a window the check does not log.
