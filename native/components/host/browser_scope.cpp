#include "gm/host/browser_scope.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <set>
#include <sstream>
#include <system_error>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#include "gm/proc.hpp"

namespace gm::host {
namespace {

namespace fs = std::filesystem;

long long serve_pid() {
#if defined(_WIN32)
    return static_cast<long long>(_getpid());
#else
    return static_cast<long long>(getpid());
#endif
}

std::optional<std::string> script_from_file(const std::string& text) {
    if (text.empty() || text.size() > 4096 || text.find('\n') != std::string::npos) return std::nullopt;
    std::error_code ec;
    if (!fs::is_regular_file(fs::path(text), ec)) return std::nullopt;
    std::ifstream in(text, std::ios::binary);
    std::ostringstream body;
    body << in.rdbuf();
    return body.str();
}

constexpr const char* kExecute = "playwriter_execute";
constexpr const char* kBrowsers = "playwriter_browsers";
constexpr double kMinExecuteTimeoutMs = 1000;
constexpr const char* kTabsFile = "browser-pages.txt";
constexpr std::size_t kTitleChars = 80;
constexpr std::size_t kUrlChars = 200;
constexpr int kBrowserTimeoutMs = 10000;
constexpr const char* kGoneMarker = "gm-browser-gone-before-body";
constexpr const char* kConnectFailure = "browserType.connectOverCDP:";
constexpr const char* kStartExited = "so this code did not run: browser exited (";
constexpr const char* kGateStopped = "the gate for this project stopped during this call";
constexpr const char* kBodyFrame = ".playwriter-eval.js";
constexpr int kGoneAttempts = 5;
constexpr int kGoneBackoffMs = 250;

const char* kOpenRunContext =
    "{ if (typeof browser.isConnected === 'function' && !browser.isConnected()) throw new Error('gm-browser-gone-before-body: the project browser stopped under this executor, before the body ran; the host resends the call'); "
    "const sleep = (ms) => new Promise((done) => setTimeout(done, ms)); "
    "const borrow = (id) => { require('fs').writeFileSync(claimDir + '/' + id + '/borrowed', ''); }; "
    "const claim = (id) => { const fs = require('fs'); const dir = claimDir + '/' + id; const me = String(claimOwner); try { fs.mkdirSync(dir); fs.writeFileSync(dir + '/owner', me); return true; } catch (e) {} let other = null; try { other = fs.readFileSync(dir + '/owner', 'utf8').trim(); } catch (e) { return false; } if (other === me) return true; let alive = true; try { process.kill(Number(other), 0); } catch (e) { alive = e.code === 'EPERM'; } if (alive) return false; try { const kept = borrowed(id); fs.renameSync(dir, dir + '.stale-' + me); fs.rmSync(dir + '.stale-' + me, { recursive: true, force: true }); fs.mkdirSync(dir); fs.writeFileSync(dir + '/owner', me); if (kept) borrow(id); return true; } catch (e) { return false; } }; "
    "const live = async (want) => { if (!want && browser.contexts().length) return { home: browser.contexts()[0], page: null, adopted: false }; let last = null; for (let attempt = 0; attempt < 5; attempt += 1) { for (const c of browser.contexts()) { try { let open = null; for (const blank of [false, true]) if (!open) for (const p of c.pages()) { if (p.isClosed() || (p.url() === 'about:blank') !== blank) continue; const cdp = await c.newCDPSession(p); const { targetInfo } = await cdp.send('Target.getTargetInfo'); await cdp.detach(); if (!elsewhere.has(targetInfo.targetId) && claim(targetInfo.targetId)) { open = p; const own = blank || p.url().startsWith('chrome://new') || runTabs.has(targetInfo.targetId) || (state.gmRunPages && state.gmRunPages.has(p)); if (!own) borrow(targetInfo.targetId); break; } } if (open) return { home: c, page: open, adopted: !(state.gmRunPages && state.gmRunPages.has(open)) }; return { home: c, page: await c.newPage(), adopted: false }; } catch (e) { last = e; } } try { const fresh = await browser.newContext(); try { return { home: fresh, page: await fresh.newPage(), adopted: false }; } catch (e) { last = e; await fresh.close().catch(() => {}); } } catch (e) { last = e; } await sleep(200 * 2 ** attempt); } throw new Error('gm-browser-gone-before-body: no listed context takes a page: ' + String(last && last.message)); }; "
    "const gmNewPage = async (first, args) => { let last = null; for (let attempt = 0; attempt < 5; attempt += 1) { const order = [first, ...browser.contexts()].filter((c, i, all) => c && all.indexOf(c) === i); for (const c of order) { try { return await c.newPage(...args); } catch (e) { last = e; } } try { const fresh = await browser.newContext(); try { return await fresh.newPage(...args); } catch (e) { last = e; await fresh.close().catch(() => {}); } } catch (e) { last = e; } await sleep(200 * 2 ** attempt); } throw last || new Error('no browser context accepted a new page'); }; "
    "const idOf = async (p) => { const cdp = await p.context().newCDPSession(p); try { return (await cdp.send('Target.getTargetInfo')).targetInfo.targetId; } finally { await cdp.detach().catch(() => {}); } }; "
    "state.gmOpeners = state.gmOpeners || new WeakMap(); state.gmFollowed = state.gmFollowed || new WeakSet(); "
    "const follow = (p) => { if (state.gmFollowed.has(p)) return; state.gmFollowed.add(p); p.on('popup', (child) => { state.gmOpeners.set(child, p); if (state.gmRunPages) state.gmRunPages.add(child); follow(child); idOf(child).then(claim).catch(() => {}); closeDropped(child).catch(() => {}); }); }; "
    "state.gmHeld = state.gmHeld || new WeakSet(); "
    "const keptBy = (p, held) => { for (let q = p; q; q = state.gmOpeners.get(q)) { if (held.has(q)) return true; if (state.gmHeld.has(q)) return false; } return false; }; "
    "state.gmWants = wantsPage; state.gmPruned = false; "
    "const heldPages = (value, held, seen, depth) => { if (!value || typeof value !== 'object' || seen.has(value) || depth > 4) return held; seen.add(value); if (typeof value.isClosed === 'function' && typeof value.goto === 'function') { held.add(value); return held; } if (typeof value.page === 'function') { try { held.add(value.page()); } catch (e) {} return held; } const items = value instanceof Map || value instanceof Set ? [...value.values()] : Array.isArray(value) || Object.getPrototypeOf(value) === null || value.constructor?.name === 'Object' ? Object.values(value) : []; for (const item of items) heldPages(item, held, seen, depth + 1); return held; }; "
    "const heldInState = () => { const held = new Set(); const seen = new Set(); for (const key of Object.keys(state)) if (!key.startsWith('gm')) heldPages(state[key], held, seen, 0); for (const p of held) state.gmHeld.add(p); return held; }; "
    "const heldWith = (opened) => { const held = heldInState(); held.add(opened); held.add(state.gmAdopted); if (state.gmWants) held.add(state.gmPage); return held; }; "
    "const closeAll = async (pages) => { for (const p of pages) { if (!p.isClosed()) await p.close().catch(() => {}); state.gmRunPages.delete(p); } }; "
    "const closeUnheld = async (opened) => { const held = heldWith(opened); await closeAll([...state.gmRunPages].filter((p) => !keptBy(p, held))); }; "
    "const closeDropped = async (opened) => { if (!state.gmRunPages) return; const held = heldWith(opened); await closeAll([...state.gmRunPages].filter((p) => state.gmOpeners.has(p) && state.gmHeld.has(p) && !held.has(p))); }; "
    "const mine = async (p) => { try { const cdp = await p.context().newCDPSession(p); const { targetInfo } = await cdp.send('Target.getTargetInfo'); await cdp.detach(); return require('fs').readFileSync(claimDir + '/' + targetInfo.targetId + '/owner', 'utf8').trim() === String(claimOwner) && !borrowed(targetInfo.targetId); } catch (e) { return false; } }; "
    "if (!state.gmRunPages || (state.gmProject && !browser.contexts().includes(state.gmProject))) { state.gmRunPages = new Set(); for (const c of browser.contexts()) for (const p of c.pages()) if (await mine(p)) state.gmRunPages.add(p); } "
    "const heldAtStart = heldInState(); "
    "if (wantsPage && (!state.gmPage || state.gmPage.isClosed())) { const free = [...state.gmRunPages].filter((p) => !p.isClosed() && !heldAtStart.has(p) && !state.gmOpeners.has(p)).pop(); if (free) state.gmPage = free; } "
    "if (!state.gmProject || !browser.contexts().includes(state.gmProject) || (wantsPage && (!state.gmPage || state.gmPage.isClosed()))) { const got = await live(wantsPage); state.gmProject = got.home; state.gmPage = got.page; state.gmSpare = got.page; state.gmAdopted = got.adopted ? got.page : null; } "
    "state.gmRunPages = state.gmRunPages || new Set(); if (state.gmPage) state.gmRunPages.add(state.gmPage); "
    "for (const p of state.gmRunPages) if (!p.isClosed() && !state.gmFollowed.has(p) && !borrowed(await idOf(p).catch(() => ''))) follow(p); "
    "if (!state.gmRun || state.gmRunFor !== state.gmProject) { const home = state.gmProject; state.gmRun = home; state.gmRunFor = home; state.gmRun.setDefaultTimeout(60000); state.gmRun.setDefaultNavigationTimeout(10000); "
    "const owned = state.gmRunPages = state.gmRunPages || new Set(); "
    "state.gmRunView = new Proxy(home, { get(target, key) { if (key === 'newPage') return async (...args) => { const spare = state.gmSpare; state.gmSpare = null; const page = spare && !spare.isClosed() && (spare.url() === 'about:blank' || spare.url().startsWith('chrome://new')) ? spare : await gmNewPage(state.gmProject, args); owned.add(page); follow(page); const cdp = await page.context().newCDPSession(page); const { targetInfo } = await cdp.send('Target.getTargetInfo'); await cdp.detach(); claim(targetInfo.targetId); if (!state.gmPage || state.gmPage.isClosed()) state.gmPage = page; if (!state.gmPruned) { state.gmPruned = true; await closeUnheld(page); if (state.gmPage.isClosed()) state.gmPage = page; } return page; }; const value = Reflect.get(target, key, target); return typeof value === 'function' ? value.bind(target) : value; } }); } } "
    "var page = state.gmPage; context = state.gmRunView; ";
const char* kPagesCode =
    "const cdp = await browser.newBrowserCDPSession(); const { targetInfos } = await cdp.send('Target.getTargets'); "
    "const { browserContextIds } = await cdp.send('Target.getBrowserContexts'); await cdp.detach(); "
    "const pages = targetInfos.filter((t) => t.type === 'page').map((t) => ({ id: t.targetId, url: t.url, title: t.title, context: t.browserContextId })); "
    "const owned = []; for (const p of [...(state.gmRunPages || [])].filter((q) => !q.isClosed())) { const s = await state.gmRun.newCDPSession(p); owned.push((await s.send('Target.getTargetInfo')).targetInfo.targetId); await s.detach(); } "
    "return 'GMPAGES' + JSON.stringify({ pages, created: browserContextIds, owned }) + 'GMPAGES';";
const char* kDescend =
    "const descend = async (cdp, roots) => { const { targetInfos } = await cdp.send('Target.getTargets'); const found = new Set(roots); "
    "for (let grew = true; grew;) { grew = false; for (const t of targetInfos) if (t.type === 'page' && found.has(t.openerId) && !found.has(t.targetId) && !elsewhere.has(t.targetId) && !borrowed(t.targetId)) { found.add(t.targetId); grew = true; } } return [...found]; }; ";
const char* kCloseCode =
    "let n = 0; if (state.gmRun) { const cdp = await browser.newBrowserCDPSession(); try { const listed = new Map(); "
    "for (const p of [...(state.gmRunPages || [])].filter((q) => !q.isClosed())) { const s = await p.context().newCDPSession(p); listed.set((await s.send('Target.getTargetInfo')).targetInfo.targetId, p); await s.detach(); } "
    "const own = [...listed.keys()].filter((id) => !borrowed(id)); const strays = (await descend(cdp, own)).filter((id) => !listed.has(id)); "
    "for (const id of own) if (listed.get(id) !== state.gmAdopted) { await listed.get(id).close(); n += 1; } "
    "for (const targetId of strays) { try { await cdp.send('Target.closeTarget', { targetId }); n += 1; } catch (error) { } } "
    "} finally { await cdp.detach().catch(() => {}); delete state.gmRun; delete state.gmRunFor; delete state.gmRunView; delete state.gmRunPages; delete state.gmAdopted; } } return 'GMCLOSED' + n + 'GMCLOSED';";

std::string close_by_id_code(const std::string& id) {
    return "const wanted = " + json::quote(id) + "; let n = 0; for (const p of [...(state.gmRunPages || [])].filter((q) => !q.isClosed())) { "
           "const s = await state.gmRun.newCDPSession(p); const targetId = (await s.send('Target.getTargetInfo')).targetInfo.targetId; await s.detach(); "
           "if (targetId === wanted) { await p.close(); n += 1; } } "
           "if (n === 0) { const cdp = await browser.newBrowserCDPSession(); try { await cdp.send('Target.closeTarget', { targetId: wanted }); n += 1; } catch (error) { } finally { await cdp.detach(); } } "
           "return 'GMCLOSEDIDS' + n + 'GMCLOSEDIDS';";
}

std::string recorded_close_code(const std::vector<std::string>& recorded) {
    std::string ids;
    for (const std::string& id : recorded) {
        if (!ids.empty()) ids += ",";
        ids += json::quote(id);
    }
    return "const recorded = [" + ids + "]; let n = 0; let cdp; "
           "try { cdp = await browser.newBrowserCDPSession(); } catch (error) { if (!/has been closed/.test(String(error && error.message))) throw error; return 'GMCLOSEDIDS0GMCLOSEDIDS'; } "
           "const owned = await descend(cdp, recorded.filter((id) => !borrowed(id))); "
           "try { for (const targetId of recorded.filter(borrowed)) require('fs').rmSync(claimDir + '/' + targetId, { recursive: true, force: true }); for (const targetId of owned) { try { await cdp.send('Target.closeTarget', { targetId }); n += 1; } catch (error) { } } } finally { await cdp.detach().catch(() => {}); } "
           "return 'GMCLOSEDIDS' + n + 'GMCLOSEDIDS';";
}

bool identifier_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '$';
}

bool quoted_whole(const std::string& code, std::size_t at, std::size_t end) {
    if (at == 0 || end >= code.size()) return false;
    const char quote = code[at - 1];
    return (quote == '\'' || quote == '"' || quote == '`') && code[end] == quote;
}

bool at_top_level(const std::string& code, std::size_t end) {
    int depth = 0;
    char quote = 0;
    for (std::size_t i = 0; i < end; ++i) {
        const char c = code[i];
        if (quote != 0) {
            if (c == '\\') ++i;
            else if (c == quote || (c == '\n' && quote != '`')) quote = 0;
            continue;
        }
        if (c == '\'' || c == '"' || c == '`') quote = c;
        else if (c == '{' || c == '(' || c == '[') ++depth;
        else if (c == '}' || c == ')' || c == ']') --depth;
    }
    return depth == 0 && quote == 0;
}

bool set_from_new_page(const std::string& code, std::size_t end) {
    std::string next;
    for (std::size_t i = end; i < code.size() && next.size() < 32; ++i) {
        if (std::isspace(static_cast<unsigned char>(code[i])) == 0) next += code[i];
    }
    return next.starts_with("=awaitcontext.newPage(");
}

bool names_page(const std::string& code) {
    constexpr std::string_view word = "page";
    for (std::size_t at = code.find(word); at != std::string::npos; at = code.find(word, at + 1)) {
        const bool starts = at == 0 || (!identifier_char(code[at - 1]) && code[at - 1] != '.');
        const std::size_t end = at + word.size();
        if (!starts || (end < code.size() && identifier_char(code[end])) || quoted_whole(code, at, end)) continue;
        return !(set_from_new_page(code, end) && at_top_level(code, at));
    }
    return false;
}

json::Value failure(std::string message) {
    json::Value reply;
    reply.set("ok", false);
    reply.set("error", std::move(message));
    return reply;
}

bool ok_of(const json::Value& reply) {
    const json::Value* ok = reply.find("ok");
    return ok != nullptr && ok->is_bool() && ok->as_bool();
}

std::string output_of(const json::Value& reply) {
    const json::Value* output = reply.find("output");
    if (output != nullptr && output->is_string()) return output->as_string();
    const json::Value* error = reply.find("error");
    if (error != nullptr && error->is_string()) return error->as_string();
    return "the browser did not answer";
}

std::optional<std::string> between(const std::string& text, std::string_view mark) {
    const std::size_t first = text.find(mark);
    if (first == std::string::npos) return std::nullopt;
    const std::size_t start = first + mark.size();
    const std::size_t last = text.rfind(mark);
    if (last == std::string::npos || last < start) return std::nullopt;
    return text.substr(start, last - start);
}

std::string head_chars(const std::string& text, std::size_t bytes) {
    if (text.size() <= bytes) return text;
    std::size_t cut = bytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) cut -= 1;
    return text.substr(0, cut) + "...";
}

std::string string_field(const json::Value& object, std::string_view key) {
    const json::Value* value = object.find(key);
    return value != nullptr && value->is_string() ? value->as_string() : std::string();
}

std::vector<std::string> strings_of(const json::Value* value) {
    std::vector<std::string> out;
    if (value == nullptr || !value->is_array()) return out;
    for (const json::Value& item : value->as_array()) {
        if (item.is_string()) out.push_back(item.as_string());
    }
    return out;
}

std::string join(const std::vector<std::string>& parts, std::string_view separator) {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) out += std::string(separator);
        out += parts[i];
    }
    return out;
}

bool contains(const std::vector<std::string>& ids, const std::string& id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

std::size_t count_of(const std::string& digits) {
    std::size_t value = 0;
    for (char c : digits) {
        if (c < '0' || c > '9') break;
        value = value * 10 + static_cast<std::size_t>(c - '0');
    }
    return value;
}

json::Value tabs_reply(std::string state, std::string text) {
    json::Value reply;
    reply.set("ok", true);
    reply.set("state", std::move(state));
    reply.set("text", std::move(text));
    return reply;
}

long long own_process() {
#if defined(_WIN32)
    return static_cast<long long>(_getpid());
#else
    return static_cast<long long>(::getpid());
#endif
}

struct Owner {
    long long pid = 0;
    long long start = 0;
    std::vector<std::string> ids;
};

Owner read_owner(const fs::path& file) {
    Owner owner;
    std::ifstream in(file);
    std::string line;
    for (bool first = true; std::getline(in, line); first = false) {
        if (line.empty()) continue;
        if (first && line.starts_with("owner ")) {
            std::istringstream fields(line.substr(6));
            fields >> owner.pid >> owner.start;
            continue;
        }
        owner.ids.push_back(line);
    }
    return owner;
}

std::string elsewhere_literal(const fs::path& pages_file) {
    std::string out = "[";
    std::error_code ec;
    const fs::path own_dir = pages_file.parent_path();
    bool first = true;
    for (fs::directory_iterator it(own_dir.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec) || it->path() == own_dir) continue;
        for (const std::string& id : read_owner(it->path() / kTabsFile).ids) {
            out += (first ? "" : ",") + std::string("\"") + id + "\"";
            first = false;
        }
    }
    return out + "]";
}

void write_owner(const fs::path& file, const std::vector<std::string>& ids) {
    std::error_code ignored;
    if (ids.empty()) {
        fs::remove(file, ignored);
        return;
    }
    const long long pid = own_process();
    fs::path temp = file;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::trunc);
        out << "owner " << pid << ' ' << proc::start_time_of(pid) << '\n';
        for (const std::string& id : ids) out << id << '\n';
    }
    fs::rename(temp, file, ignored);
}

bool alive(const Owner& owner) {
    return owner.pid > 0 && owner.start != 0 && proc::start_time_of(owner.pid) == owner.start;
}

struct Others {
    std::size_t tabs = 0;
    std::size_t project = 0;
    std::vector<std::string> owners;
};

Others others_of(const fs::path& pages_file, const BrowserScope::Snapshot& snap, const std::vector<std::string>& own) {
    Others others;
    std::set<std::string> claimed(own.begin(), own.end());
    const fs::path own_dir = pages_file.parent_path();
    std::error_code ec;
    std::size_t unowned = 0;
    for (fs::directory_iterator it(own_dir.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec) || it->path() == own_dir) continue;
        const Owner owner = read_owner(it->path() / kTabsFile);
        std::size_t count = 0;
        for (const BrowserScope::Page& page : snap.pages) {
            if (!contains(owner.ids, page.id)) continue;
            count += 1;
            claimed.insert(page.id);
        }
        if (count == 0) continue;
        others.tabs += count;
        others.owners.push_back("run " + it->path().filename().string() + " pid " + std::to_string(owner.pid) + (alive(owner) ? " running" : " not running") + ", " +
                                std::to_string(count) + " tab(s)");
    }
    for (const BrowserScope::Page& page : snap.pages) {
        if (claimed.count(page.id) > 0) continue;
        if (contains(snap.created, page.context)) {
            others.tabs += 1;
            unowned += 1;
        } else {
            others.project += 1;
        }
    }
    if (unowned > 0) others.owners.push_back("no owner record, " + std::to_string(unowned) + " tab(s)");
    return others;
}

std::string render(const std::vector<BrowserScope::Page>& rows, const Others& others) {
    std::string text = rows.empty() ? std::string("tabs: none in this run") : "tabs: " + std::to_string(rows.size()) + " in this run, safe to close on finish: ";
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const BrowserScope::Page& row = rows[i];
        text += (i == 0 ? "" : "; ") + std::string("[") + row.id + "] " + head_chars(row.url, kUrlChars) + " \"" + head_chars(row.title, kTitleChars) + "\"";
    }
    if (others.tabs + others.project > 0) {
        text += "; not this run and not closable by it: " + std::to_string(others.tabs) + " in other runs";
        if (!others.owners.empty()) text += " (" + join(others.owners, "; ") + ")";
        text += " and " + std::to_string(others.project) + " in the project browser";
    }
    return text;
}

std::string describe(std::string_view when, const BrowserScope::Tally& tally) {
    if (!tally.known) return std::string(when) + " unavailable";
    return std::string(when) + " " + std::to_string(tally.ids.size()) + " [" + join(tally.ids, ", ") + "], other runs hold " + tally.elsewhere;
}

std::string closed_since(const BrowserScope::Tally& before, const BrowserScope::Tally& after) {
    if (!before.known || !after.known) return {};
    std::vector<std::string> gone;
    for (const std::string& id : before.ids) {
        if (std::find(after.ids.begin(), after.ids.end(), id) == after.ids.end()) gone.push_back(id);
    }
    return gone.empty() ? std::string() : "; this run's tab " + join(gone, ", ") + " was closed outside this call, so any state pointing at it is dead";
}

void append_census(json::Value& reply, const BrowserScope::Tally& before, const BrowserScope::Tally& after) {
    const std::string line = "gm tabs: " + describe("at start", before) + "; " + describe("at end", after) + closed_since(before, after);
    const json::Value* output = reply.find("output");
    const std::string text = output != nullptr && output->is_string() ? output->as_string() : std::string();
    reply.set("output", text.empty() ? line : text + "\n" + line);
}

}

BrowserScope::BrowserScope(VerbTable& inner, std::filesystem::path pages_file) : inner_(inner), pages_file_(std::move(pages_file)) {}

std::vector<VerbInfo> BrowserScope::list() const {
    std::vector<VerbInfo> verbs = inner_.list();
    verbs.push_back({"browser_tabs",
                     "The tabs this run opened, each with its targetId, and the tabs of other runs counted with the run id and pid that own them. When nothing changed since the last call the reply says unchanged.",
                     R"json({"type":"object","properties":{}})json"});
    verbs.push_back({"browser_close_tab",
                     "Close one tab this run opened, by its targetId from browser_tabs. A tab of another run is refused.",
                     R"json({"type":"object","properties":{"targetId":{"type":"string"}},"required":["targetId"]})json"});
    verbs.push_back({"browser_close_run",
                     "Close this run's browser context and every tab in it. Other runs and other projects are not touched. finish calls it.",
                     R"json({"type":"object","properties":{}})json"});
    verbs.push_back({"browser_close_machine",
                     "Close the whole project browser, with every run's tabs. A separate explicit action that needs confirm true. playwriter_browsers close is run-scoped and never does this.",
                     R"json({"type":"object","properties":{"confirm":{"type":"boolean"},"target":{"type":"string"},"force":{"type":"boolean"}},"required":["confirm"]})json"});
    verbs.push_back({"playwriter_browsers",
                     "List the project browser with its browsers and tabs, or close this run's browser context with action close. action defaults to list. close is run-scoped; browser_close_machine closes the whole project browser.",
                     R"json({"type":"object","properties":{"action":{"type":"string","enum":["list","close"]}}})json"});
    return verbs;
}

json::Value BrowserScope::call(std::string_view name, const json::Value& args) {
    if (name == kExecute) return user_execute(args);
    if (name == kBrowsers) return browsers(args);
    if (name == "browser_tabs") return tabs();
    if (name == "browser_close_tab") return close_tab(args);
    if (name == "browser_close_run") return close_run();
    if (name == "browser_close_machine") return close_machine(args);
    return inner_.call(name, args);
}

static bool failed_before_body(const json::Value& answer) {
    const std::string reply = json::dump(answer);
    if (!ok_of(answer) && reply.find(kStartExited) != std::string::npos) return true;
    if (reply.find(kGoneMarker) != std::string::npos || reply.find(kGateStopped) != std::string::npos) return true;
    return reply.find(kConnectFailure) != std::string::npos && reply.find(kBodyFrame) == std::string::npos;
}

json::Value BrowserScope::user_execute(const json::Value& args) {
    const json::Value* code_arg = args.find("code");
    if (code_arg == nullptr || !code_arg->is_string()) return inner_.call(kExecute, args);
    std::string code = code_arg->as_string();
    if (const auto from_file = script_from_file(code)) code = *from_file;
    if (const json::Value* timeout_arg = args.find("timeout"); timeout_arg != nullptr && timeout_arg->is_number() && timeout_arg->as_number() < kMinExecuteTimeoutMs) {
        return failure("timeout is in milliseconds: " + std::to_string(static_cast<long long>(timeout_arg->as_number())) + " is below 1000; the default is 10000");
    }
    std::string trimmed = code;
    while (!trimmed.empty() && (trimmed.back() == ';' || trimmed.back() == ' ' || trimmed.back() == '\n' || trimmed.back() == '\t' || trimmed.back() == '\r')) {
        trimmed.pop_back();
    }
    const bool single_expression = !trimmed.empty() && trimmed.find_first_of(";\n") == std::string::npos && trimmed.find("return") == std::string::npos;
    const bool parenthesized = !trimmed.empty() && trimmed.front() == '(' && trimmed.back() == ')';
    const std::string body = single_expression || parenthesized ? "return await (" + trimmed + ");" : code;
    json::Value forwarded = args;
    std::error_code claims_ec;
    fs::create_directories(claims_dir(), claims_ec);
    forwarded.set("code", tab_scope() + "var claimOwner = " + std::to_string(serve_pid()) + "; var wantsPage = " + (names_page(body) ? "true" : "false") + "; " + std::string(kOpenRunContext) + body);
    bool had_browser = false;
    {
        std::lock_guard lock(mutex_);
        had_browser = used_;
        used_ = true;
    }
    const Tally before = had_browser ? census() : Tally{true, {}};
    json::Value reply = inner_.call(kExecute, forwarded);
    for (int attempt = 1; attempt < kGoneAttempts && failed_before_body(reply); ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(kGoneBackoffMs << attempt));
        reply = inner_.call(kExecute, forwarded);
    }
    const Tally after = ok_of(reply) ? census() : Tally{};
    const bool changed = !ok_of(reply) || !before.known || !after.known || before.ids != after.ids || before.all != after.all;
    if (changed) append_census(reply, before, after);
    return reply;
}

json::Value BrowserScope::call_sibling(std::string_view sibling, std::string_view tool, const json::Value& args) {
    return inner_.call_sibling(sibling, tool, args);
}

json::Value BrowserScope::browsers_call(const json::Value& args) {
    for (const VerbInfo& verb : inner_.list()) {
        if (verb.name == kBrowsers) return inner_.call(kBrowsers, args);
    }
    return inner_.call_sibling(kExecute, "browsers", args);
}

json::Value BrowserScope::browsers(const json::Value& args) {
    const json::Value* action = args.find("action");
    if (action == nullptr) {
        json::Value listing = args;
        listing.set("action", "list");
        return browsers_call(listing);
    }
    if (action != nullptr && action->is_string() && action->as_string() == "close") return close_run();
    return browsers_call(args);
}

json::Value BrowserScope::close_machine(const json::Value& args) {
    const json::Value* confirm = args.find("confirm");
    if (confirm == nullptr || !confirm->is_bool() || !confirm->as_bool()) {
        return failure("browser_close_machine needs confirm true: it closes the whole project browser, with every run's tabs in it");
    }
    json::Value request;
    request.set("action", "close");
    const json::Value* target = args.find("target");
    request.set("target", target != nullptr && target->is_string() ? target->as_string() : std::string("project"));
    const json::Value* force = args.find("force");
    request.set("force", force != nullptr && force->is_bool() && force->as_bool());
    json::Value reply = browsers_call(request);
    if (ok_of(reply)) {
        std::lock_guard lock(mutex_);
        write_recorded_pages({});
        used_ = false;
        last_view_.reset();
        last_count_ = 0;
    }
    return reply;
}

BrowserScope::Snapshot BrowserScope::snapshot() {
    Snapshot snap;
    json::Value request;
    request.set("code", kPagesCode);
    request.set("timeout", kBrowserTimeoutMs);
    json::Value reply = inner_.call(kExecute, request);
    if (!ok_of(reply)) {
        snap.error = output_of(reply);
        return snap;
    }
    const std::optional<std::string> body = between(output_of(reply), "GMPAGES");
    if (!body) {
        snap.error = "the browser answer had no tab view";
        return snap;
    }
    auto parsed = json::parse(*body);
    if (!parsed || !parsed->is_object()) {
        snap.error = "the tab view was not JSON";
        return snap;
    }
    if (const json::Value* pages = parsed->find("pages"); pages != nullptr && pages->is_array()) {
        for (const json::Value& row : pages->as_array()) {
            snap.pages.push_back({string_field(row, "id"), string_field(row, "url"), string_field(row, "title"), string_field(row, "context")});
        }
    }
    snap.created = strings_of(parsed->find("created"));
    snap.owned = strings_of(parsed->find("owned"));
    snap.ok = true;
    return snap;
}

void BrowserScope::record(const Snapshot& snap) const {
    const Owner mine = read_owner(pages_file_);
    std::vector<std::string> candidates = mine.ids;
    candidates.insert(candidates.end(), snap.owned.begin(), snap.owned.end());
    std::vector<std::string> keep;
    for (const std::string& id : candidates) {
        const bool live = std::any_of(snap.pages.begin(), snap.pages.end(), [&id](const Page& page) { return page.id == id; });
        if (live && !contains(keep, id)) keep.push_back(id);
    }
    write_owner(pages_file_, keep);
}

BrowserScope::Tally BrowserScope::census() {
    const Snapshot snap = snapshot();
    if (!snap.ok) return Tally{};
    record(snap);
    const std::vector<std::string> own = recorded_pages();
    const Others others = others_of(pages_file_, snap, own);
    std::string elsewhere = std::to_string(others.tabs) + " tab(s)";
    if (!others.owners.empty()) elsewhere += " (" + join(others.owners, "; ") + ")";
    elsewhere += " and " + std::to_string(others.project) + " in the project browser";
    std::vector<std::string> all;
    for (const Page& page : snap.pages) all.push_back(page.id + "|" + page.url + "|" + page.title);
    return Tally{true, own, elsewhere, all};
}

json::Value BrowserScope::tabs() {
    {
        std::lock_guard lock(mutex_);
        if (!used_) return tabs_reply("none", "tabs: none in this run");
    }
    const Snapshot snap = snapshot();
    if (!snap.ok) return tabs_reply("unavailable", "tabs: unavailable: " + head_chars(snap.error, kTitleChars));
    record(snap);
    const std::vector<std::string> own = recorded_pages();
    std::vector<Page> rows;
    for (const std::string& id : own) {
        for (const Page& page : snap.pages) {
            if (page.id == id) rows.push_back(page);
        }
    }
    const std::string text = render(rows, others_of(pages_file_, snap, own));
    std::lock_guard lock(mutex_);
    if (last_view_ && *last_view_ == text) {
        return tabs_reply("unchanged", "tabs: unchanged, " + std::to_string(last_count_) + " in this run");
    }
    last_view_ = text;
    last_count_ = rows.size();
    return tabs_reply("changed", text);
}

json::Value BrowserScope::close_tab(const json::Value& args) {
    const json::Value* target = args.find("targetId");
    if (target == nullptr || !target->is_string() || target->as_string().empty()) {
        return failure("browser_close_tab needs targetId, an id from browser_tabs");
    }
    const std::string id = target->as_string();
    const Snapshot snap = snapshot();
    if (!snap.ok) return failure("tabs are unavailable: " + head_chars(snap.error, kTitleChars));
    record(snap);
    std::vector<std::string> mine = recorded_pages();
    if (!contains(mine, id)) {
        return failure("target " + id + " is not a live tab this run opened; browser_close_tab closes only this run's own tabs");
    }
    json::Value request;
    request.set("code", close_by_id_code(id));
    request.set("timeout", kBrowserTimeoutMs);
    json::Value reply = inner_.call(kExecute, request);
    const std::optional<std::string> count = between(output_of(reply), "GMCLOSEDIDS");
    if (!ok_of(reply) || !count || count_of(*count) != 1) return failure("the tab " + id + " was not closed: " + output_of(reply));
    mine.erase(std::remove(mine.begin(), mine.end(), id), mine.end());
    write_recorded_pages(mine);
    json::Value closed;
    closed.set("ok", true);
    closed.set("closed", id);
    return closed;
}

fs::path BrowserScope::claims_dir() const {
    return pages_file_.parent_path().parent_path() / ".claims";
}

std::string BrowserScope::tab_scope() const {
    json::Value own(json::Array{});
    for (const std::string& id : recorded_pages()) own.push(id);
    return "var elsewhere = new Set(" + elsewhere_literal(pages_file_) + "); var runTabs = new Set(" + json::dump(own) + "); var claimDir = " + json::dump(json::Value(claims_dir().string())) +
           "; var borrowed = (id) => require('fs').existsSync(claimDir + '/' + id + '/borrowed'); ";
}

json::Value BrowserScope::close_run() {
    const std::vector<std::string> recorded = recorded_pages();
    {
        std::lock_guard lock(mutex_);
        if (!used_ && recorded.empty()) {
            json::Value reply;
            reply.set("ok", true);
            reply.set("closedPages", 0);
            reply.set("skipped", true);
            return reply;
        }
    }
    json::Value request;
    request.set("code", tab_scope() + kDescend + kCloseCode);
    request.set("timeout", kBrowserTimeoutMs);
    json::Value reply = inner_.call(kExecute, request);
    std::lock_guard lock(mutex_);
    used_ = false;
    last_view_.reset();
    last_count_ = 0;
    if (!ok_of(reply)) return failure("this run's browser context was not closed: " + output_of(reply));
    const std::optional<std::string> count = between(output_of(reply), "GMCLOSED");
    std::size_t closed_pages = count ? count_of(*count) : 0;
    if (!recorded.empty()) {
        json::Value recorded_request;
        recorded_request.set("code", tab_scope() + kDescend + recorded_close_code(recorded));
        recorded_request.set("timeout", kBrowserTimeoutMs);
        json::Value recorded_reply = inner_.call(kExecute, recorded_request);
        if (!ok_of(recorded_reply)) return failure("the pages this run recorded were not closed: " + output_of(recorded_reply));
        const std::optional<std::string> recorded_count = between(output_of(recorded_reply), "GMCLOSEDIDS");
        closed_pages += recorded_count ? count_of(*recorded_count) : 0;
        write_recorded_pages({});
    }
    json::Value closed;
    closed.set("ok", true);
    closed.set("closedPages", static_cast<std::uint64_t>(closed_pages));
    return closed;
}

std::vector<std::string> BrowserScope::recorded_pages() const {
    return read_owner(pages_file_).ids;
}

void BrowserScope::write_recorded_pages(const std::vector<std::string>& ids) const {
    write_owner(pages_file_, ids);
}

}
