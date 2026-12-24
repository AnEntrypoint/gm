#pragma once

namespace gm {

struct PlaywriterHook {
    const char* name;
    const char* file;
    const char* needle;
};

inline constexpr PlaywriterHook kPlaywriterHooks[] = {
    {"executor PLAYWRITER_CHROMIUM_ARGS", "node_modules/playwriter/dist/executor.js", "process.env.PLAYWRITER_CHROMIUM_ARGS"},
    {"executor chromiumLaunchArgs spread", "node_modules/playwriter/dist/executor.js", "...chromiumLaunchArgs(),"},
    {"executor displayStatus", "node_modules/playwriter/dist/executor.js", "function displayStatus("},
    {"executor quiet close warning", "node_modules/playwriter/dist/executor.js", "namedByCall"},
    {"launcher CHROMIUM_ARGS_VARIABLE", "bin/playwriter-project", "CHROMIUM_ARGS_VARIABLE"},
    {"launcher listing ignores the scan time", "bin/playwriter-project", "SCAN_TIME_PATTERN"},
    {"launcher fixed-wait hint", "bin/playwriter-project", "WAIT_HINT_MS"},
    {"launcher start reason", "bin/playwriter-project", "START_REASON_CHARS"},
    {"launcher sanitized 503 text", "bin/playwriter-project", "res.end(startReason(error.message))"},
    {"launcher blank-tab sweep", "bin/playwriter-project", "closeBlankTabs"},
    {"launcher keeps the first gate's browser when its port is taken", "bin/playwriter-project", "keepBrowser: true"},
    {"launcher reads the browser's websocket address with the probe's client", "bin/playwriter-project", "gave no websocket address"},
    {"launcher hands an idle gate over to a newer launcher build", "bin/playwriter-project", "/__pwp/handoff"},
    {"launcher keeps the browser profile's caches under a limit", "bin/playwriter-project", "trimProfileCaches"},
    {"launcher keeps a browser that does not answer while it is alive", "bin/playwriter-project", "listed === null"},
    {"launcher restores the last session only when PLAYWRITER_RESTORE_SESSION is 1", "bin/playwriter-project", "PLAYWRITER_RESTORE_SESSION === '1'"},
    {"launcher starts a browser only on a display", "bin/playwriter-project", "browsers run headful on a display"},
    {"launcher waits for a browser start while it makes progress, and stops one it gives up on", "bin/playwriter-project", "startOutcome"},
    {"launcher starts the browser and asks again when a call finds it gone", "bin/playwriter-project", "answered no request on"},
    {"launcher starts the browser before it hands a call to playwriter", "bin/playwriter-project", "/__pwp/ready"},
    {"launcher hides the crash restore bubble", "bin/playwriter-project", "--hide-crash-restore-bubble"},
    {"launcher's playwriter child dies with a killed launcher", "bin/playwriter-project", "--pdeathsig"},
    {"launcher falls back to an installed Chromium when PLAYWRITER_BROWSER_PATH is missing", "bin/playwriter-project", "does not exist; using an installed Chromium"},
    {"launcher starts a browser only after a closing one has exited, and reports ready only for one that stays up", "bin/playwriter-project", "START_ATTEMPTS"},
    {"launcher moves a browser or gate log past its size limit to .1", "bin/playwriter-project", "rotateLog"},
    {"launcher keeps a running browser when a caller computes another browser fingerprint", "bin/playwriter-project", "fingerprintNote"},
    {"launcher logs an adopted browser whose fingerprint differs, for any recorded or unrecorded browser", "bin/playwriter-project", "an unrecorded browser"},
    {"launcher records the configured browser path in its fingerprint, as an older launcher compares it", "bin/playwriter-project", "const sharedFingerprint = () => [browserBinary(),"},
    {"launcher records the GPU ICD apart from the fingerprint fields older launchers compute", "bin/playwriter-project", "BROWSER_ICD"},
    {"launcher keeps a window the client does not own, so closing a client's last page does not exit the browser", "bin/playwriter-project", "keepAnchor"},
    {"launcher hands the gate over when its leases are idle, and only to a newer caller", "bin/playwriter-project", "HANDOVER_IDLE_MS"},
};

}
