# gm reply shapes: inventory

Stage 1 of specs/response-diet.md (hyperagent). Measured on 2026-12-12 from real calls to the built worker (gm-core worker, one session per shape, fresh scratch workspace, skill read first, no finish in the same batch). Sizes are the whole JSON-RPC reply line; depth counts nested objects and arrays from the reply root.

| shape id | transport | size now (bytes) | depth now | what is in it | readers |
|---|---|---|---|---|---|
| initialize | initialize | 2005 | 5 | protocolVersion, capabilities, instructions, serverInfo | MCP clients |
| next_context | tools/call next_context, the step after an event | 1841 | 5 | ok, step, run, stepsLeft, maxSteps, witness, prefixSha, total, pendingCommands, events, query, remaining, tabs, same (the volatile fields equal to the last reply); rules and task only when they changed, or in full with full: true (3795 bytes, was 3408 for the same step before stage 2 item 2); in content[0] text as JSON | server.cpp; next_context_record, parity_contract, turn_economy, next_context_same checks; skills/gm/SKILL.md |
| skill read | resources/read skill://gm/SKILL.md | 16587 | 4 | contents[0].text with the whole skill, ttlMs, cacheScope | every session (gate) |
| skill read repeat | resources/read of the gm skill again on the same connection, no compaction or rules signal pending | 417 | 4 | contents[0].text is the short already-loaded reply: the sha256, the size and when to read again; a repeat gm.read_file of the skill in band gets the same text | every session (gate) |
| run_code value | tools/call run_code, body returns a value | 437 | 4 | structuredContent ok, output (a header line), truncated, complete, loads, actionSeq; the value is in content[1] text | server.cpp, compact.cpp; run_shell_shape, mcp_conformance checks; agents |
| run_code verb write and read | run_code body calls gm.write_file then gm.read_file | 409 | 4 | same envelope as run_code value | same |
| run_code shell | run_code body returns gm.run_shell | 588 | 4 | output is the shell result once: ok, exitCode, signal, output (text), launcher, truncated, complete | run_shell_shape, run_shell_dump_cd_hint, run_shell_script_hint checks |
| run_code stat | run_code body returns gm.stat_file | 499 | 4 | output is the stat object once: ok, type, size, mtime (was 559 bytes, with the JSON as a string inside output) | no skill reads it; cut_marker and rows checks read ok only; run_shell_shape checks its keys |
| finish | tools/call finish | 411 | 4 | ok, finished, output, browser {ok, closedPages, skipped} | server.cpp; finish checks |
| events | notifications/message from a run | 61 to 65 | 1 to 2 | a notification line, one per event | agents |

## Findings

- A repeat read of the gm skill on one connection is the short reply (417 bytes, was 16587), until a compaction (next_context full: true) or a rules signal makes the next read full again. In a measured run 120 reads of one sha were logged, 119 of them in band.
- The shell reply already holds the verb result once (588 bytes, re-measured; the earlier double-wrap note did not reproduce). stat_file returned its JSON as a string inside output; it now returns an object (559 -> 499 bytes).
- next_context sent rules and task on every step (the step after an event: 3408 bytes, now 1841). They are sent only when they changed, or with full: true, and a field equal to the last reply is listed in same. Rules are 1 KB or more of the skill text.
- actionSeq has 3 readers, loads has 2, pendingEvents, pendingCommands and stepsLeft have several each. A field with a reader stays; the fields with no reader are the ones stage 3 may remove.
- Stage 2 item 4 (grep of skills/, checks and leaves for each field): no field lacks a reader, so none was removed. Later (2026-12-15): taskNotice and the remaining arrays were removed, since no checker or skill reader used them; the guidance for reading a cut task moved into the served skill (Task text) or that none is set, so it stays. remaining lists the open rows, parked rows and active jobs that finish refuses on, so it stays.

## Ceilings for stage 3

Each shape above stays at or under its size here, and at depth 1 for the value of a verb. A change that makes a reply larger or deeper than its row fails review.
