# Known gaps

## Blank-page adoption race in the project browser

Status: open. Owner: gm native host (native/components/host/browser_scope.cpp, the kOpenRunContext script).

Evidence. Two concurrent runs in one project browser can adopt the same about:blank page. Each run's first call picks a blank page that no other run has recorded in its browser-pages file, and it records the page only later, so the window between the pick and the record is open to a second run. In check-browser-tabs-owner, under host load of about 9 to 10, one run failed with
"page.goto: Navigation to data:text/html,<title>alpha-1</title> is interrupted by another navigation to data:text/html,<title>beta-2</title>", which is two runs navigating the same tab. The check passes alone and in a three-way group at lower load, so the window is load-sensitive.

Reverted fix. Each run claimed the page it picked by creating a directory named after the page's target id under the workspace's runs/.claims directory (mkdir is atomic, so a second run's claim fails), with a 60 s expiry for stale claims. The race was not reproduced after the change. But the gate's anchor blank page is never recorded as a run's page, so a claim on it outlives the run that made it, and the next run could not adopt it. check-browser-blank-reuse then failed with "after 3 runs the browser has 3 about:blank pages". Shortening the expiry brings the race back. The change was reverted.

Fix still needed. A claim must be released when the run that made it ends (or when its page is recorded), not by time. That needs a run-end hook in the host that the claim can be tied to; the browser-pages file is written on record, not on run end.

Until it is fixed, check-browser-tabs-owner is excluded from the seven-way concurrent witness, and blank-reuse and feedback stay in the exclusive set.
