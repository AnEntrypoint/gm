#include "gm/artifact.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <memory>
#include <fstream>
#include <map>
#include <random>
#include <regex>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>

#include "core_internal.hpp"
#include "gm/numeric.hpp"
#include "gm/proc.hpp"

namespace gm::core {
namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t kMaxBodyBytes = 16777216;
constexpr std::size_t kMaxMatchChars = 4096;
constexpr int kRetries = 3;
constexpr int kMaxRedirects = 30;
constexpr double kBaseMs = 1000;
constexpr double kCapMs = 16000;
constexpr double kJitter = 0.2;
const std::string kMark = "\n--gm-fetch-meta--";

const std::map<int, std::string> kCurlCodes{{6, "ENOTFOUND"}, {7, "ECONNREFUSED"}, {28, "ETIMEDOUT"}, {35, "ECONNRESET"}, {47, "ETOOMANYREDIRECTS"}, {52, "ECONNRESET"}, {56, "ECONNRESET"}, {63, "EFBIG"}};
const std::vector<std::string> kTransient{"ECONNRESET", "ECONNREFUSED", "ECONNABORTED", "ETIMEDOUT", "EAI_AGAIN"};

std::size_t utf8_length(std::string_view text) { return text.size(); }

std::string take_utf8(std::string_view text, std::size_t max_bytes) {
    if (text.size() <= max_bytes) return std::string(text);
    std::size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
    return std::string(text.substr(0, cut));
}

std::uint32_t next_code_point(std::string_view text, std::size_t& at) {
    const auto lead = static_cast<unsigned char>(text[at]);
    std::size_t size = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
    std::uint32_t code = size == 1 ? lead : size == 2 ? lead & 0x1F : size == 3 ? lead & 0x0F : lead & 0x07;
    for (std::size_t i = 1; i < size && at + i < text.size(); ++i) code = (code << 6) | (static_cast<unsigned char>(text[at + i]) & 0x3F);
    at += size;
    return code;
}

std::string ascii_escape(std::string_view text) {
    std::string out;
    std::size_t at = 0;
    char buf[8];
    while (at < text.size()) {
        const std::uint32_t code = next_code_point(text, at);
        if (code < 0x80) {
            out += static_cast<char>(code);
            continue;
        }
        const std::uint32_t units[2] = {code >= 0x10000 ? 0xD800 + ((code - 0x10000) >> 10) : code, code >= 0x10000 ? 0xDC00 + ((code - 0x10000) & 0x3FF) : 0};
        for (std::size_t i = 0; i < (code >= 0x10000 ? 2u : 1u); ++i) {
            std::snprintf(buf, sizeof(buf), "\\u%04x", units[i]);
            out += buf;
        }
    }
    return out;
}

std::string utf8_encode(std::uint32_t code) {
    std::string out;
    if (code < 0x80) {
        out += static_cast<char>(code);
    } else if (code < 0x800) {
        out += static_cast<char>(0xC0 | (code >> 6));
        out += static_cast<char>(0x80 | (code & 0x3F));
    } else if (code < 0x10000) {
        out += static_cast<char>(0xE0 | (code >> 12));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (code & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (code >> 18));
        out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (code & 0x3F));
    }
    return out;
}


std::string decode_entity(const std::string& code, const std::string& match) {
    static const std::map<std::string, std::string> named{{"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"}, {"nbsp", " "}};
    if (!code.empty() && code[0] == '#') {
        const bool hex = code.size() > 1 && (code[1] == 'x' || code[1] == 'X');
        const std::string digits = code.substr(hex ? 2 : 1);
        const unsigned long long value = std::strtoull(digits.c_str(), nullptr, hex ? 16 : 10);
        return value <= 0x10FFFF ? utf8_encode(static_cast<std::uint32_t>(value)) : match;
    }
    std::string lower = code;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto found = named.find(lower);
    return found == named.end() ? match : found->second;
}

std::string lower_copy(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool word_byte(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; }

bool entity_code(const std::string& code) {
    if (code.empty()) return false;
    if (code[0] != '#') {
        for (const char c : code) if (!std::isalpha(static_cast<unsigned char>(c))) return false;
        return true;
    }
    const bool hex = code.size() > 1 && (code[1] == 'x' || code[1] == 'X');
    const std::size_t start = hex ? 2 : 1;
    if (start == code.size()) return false;
    for (std::size_t i = start; i < code.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(code[i]);
        if (!(hex ? std::isxdigit(c) : std::isdigit(c))) return false;
    }
    return true;
}

std::string html_to_text(const std::string& html) {
    static const std::string kBlocks = " p div br li tr h1 h2 h3 h4 h5 h6 section article header footer table ul ol pre blockquote ";
    const std::string lower = lower_copy(html);
    std::string decoded;
    decoded.reserve(html.size());
    std::size_t at = 0;
    while (at < html.size()) {
        if (lower.compare(at, 4, "<!--") == 0) {
            const auto end = lower.find("-->", at + 4);
            decoded += ' ';
            at = end == std::string::npos ? html.size() : end + 3;
            continue;
        }
        if (lower[at] == '<' && at + 1 < html.size()) {
            std::size_t name_at = at + 1;
            const bool closing = lower[name_at] == '/';
            if (closing) ++name_at;
            std::size_t name_end = name_at;
            while (name_end < html.size() && word_byte(lower[name_end])) ++name_end;
            const std::string name = lower.substr(name_at, name_end - name_at);
            const bool boundary = name_end == html.size() || !word_byte(lower[name_end]);
            const auto gt = lower.find('>', name_end);
            if (gt == std::string::npos) { decoded += html[at++]; continue; }
            if (!closing && boundary && (name == "script" || name == "style" || name == "noscript")) {
                const std::string needle = "</" + name;
                std::size_t seek = gt + 1;
                std::size_t close = std::string::npos;
                while ((seek = lower.find(needle, seek)) != std::string::npos) {
                    std::size_t p = seek + needle.size();
                    while (p < html.size() && std::isspace(static_cast<unsigned char>(lower[p]))) ++p;
                    if (p < html.size() && lower[p] == '>') { close = p + 1; break; }
                    ++seek;
                }
                decoded += ' ';
                at = close == std::string::npos ? gt + 1 : close;
                continue;
            }
            decoded += boundary && kBlocks.find(" " + name + " ") != std::string::npos ? '\n' : ' ';
            at = gt + 1;
            continue;
        }
        if (html[at] == '&') {
            const auto semi = html.find(';', at + 1);
            if (semi != std::string::npos && semi - at <= 32) {
                const std::string code = html.substr(at + 1, semi - at - 1);
                if (entity_code(code)) {
                    decoded += decode_entity(code, html.substr(at, semi - at + 1));
                    at = semi + 1;
                    continue;
                }
            }
        }
        decoded += html[at++];
    }
    std::string out;
    std::istringstream lines(decoded);
    for (std::string line; std::getline(lines, line);) {
        std::string spaced;
        bool pending = false;
        for (const char c : line) {
            if (std::isspace(static_cast<unsigned char>(c))) { if (!spaced.empty()) pending = true; continue; }
            if (pending) { spaced += ' '; pending = false; }
            spaced += c;
        }
        if (spaced.empty()) continue;
        if (!out.empty()) out += '\n';
        out += spaced;
    }
    return out;
}

struct Parsed {
    int status = 0;
    std::map<std::string, std::string> headers;
    std::string body;
};

Parsed parse_headers(std::string text) {
    static const std::regex blank(R"(\r?\n\r?\n)");
    Parsed parsed;
    while (text.rfind("HTTP/", 0) == 0) {
        std::smatch end;
        const bool found = std::regex_search(text, end, blank);
        const std::string block = found ? text.substr(0, end.position()) : text;
        text = found ? text.substr(end.position() + end.length()) : std::string();
        std::istringstream lines(block);
        std::string status_line;
        std::getline(lines, status_line);
        if (!status_line.empty() && status_line.back() == '\r') status_line.pop_back();
        std::istringstream words(status_line);
        std::string skip;
        words >> skip;
        words >> skip;
        parsed.status = std::atoi(skip.c_str());
        parsed.headers.clear();
        for (std::string line; std::getline(lines, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto at = line.find(':');
            if (at == std::string::npos || at < 1) continue;
            std::string name = line.substr(0, at);
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            std::string value = line.substr(at + 1);
            const auto first = value.find_first_not_of(" \t");
            value = first == std::string::npos ? "" : value.substr(first, value.find_last_not_of(" \t") - first + 1);
            const auto existing = parsed.headers.find(name);
            parsed.headers[name] = existing == parsed.headers.end() ? value : existing->second + ", " + value;
        }
    }
    parsed.body = text;
    return parsed;
}

struct Archive {
    std::string id;
    bool created = false;
};

bool archive_requested(const json::Value& args) {
    const json::Value* archive = args.find("archive");
    return archive != nullptr && !archive->is_null() && archive->is_bool() && archive->as_bool();
}

Archive archive_source(const fs::path& workspace, const std::string& body, const std::string& url) {
    const std::string stored = ascii_escape(body);
    const std::string id = sha256_hex(stored).substr(0, 12);
    const fs::path file = workspace / "sources" / (id + ".txt");
    Archive archive{id, false};
    std::error_code ec;
    if (!fs::exists(file, ec)) {
        archive.created = true;
        fs::create_directories(file.parent_path(), ec);
        write_text(file, stored);
    }
    const fs::path registry = workspace / "sources" / "index.jsonl";
    const std::string line = "{\"url\":" + json::dump(json::Value(url)) + ",\"id\":\"" + id + "\",\"at\":\"" + iso_now() + "\"}\n";
    const auto previous = read_text(registry, "open");
    write_text(registry, (previous.ok ? previous.text : std::string()) + line);
    return archive;
}

json::Value store_artifact(const fs::path& run_dir, const std::string& value) {
    const std::string clean = redact_secrets(value);
    const std::string bounded = clean.size() > 20000 ? take_utf8(clean, 10000) + "\n[gm: middle omitted]\n" + clean.substr(clean.size() - 10000) : clean;
    const std::string digest = sha256_hex(bounded).substr(0, 12);
    const fs::path path = run_dir / "outputs" / (digest + "-fetch.txt");
    write_text(path, bounded);
    const std::string notice = "[gm: full output at " + path.string() + "; page with gm.read_file({ path: " + json::dump(json::Value(path.string())) + ", unit: \"chars\", offset: 0 })]";
    json::Value out;
    out.set("outputPath", path.string());
    out.set("totalChars", static_cast<std::uint64_t>(utf16_length(clean)));
    out.set("totalBytes", static_cast<std::uint64_t>(utf8_length(clean)));
    out.set("digest", digest);
    out.set("offset", static_cast<std::uint64_t>(0));
    out.set("next", static_cast<std::uint64_t>(0));
    out.set("truncated", true);
    out.set("notice", notice);
    return out;
}

std::string shown_text(const std::string& text, const json::Value& args) {
    std::string shown = text;
    if (const json::Value* match = args.find("match"); match != nullptr && match->is_string()) {
        const std::regex pattern(match->as_string());
        std::string kept;
        std::istringstream lines(text);
        for (std::string line; std::getline(lines, line);)
            if (std::regex_search(line, pattern)) kept += (kept.empty() ? "" : "\n") + line;
        shown = kept;
    }
    const json::Value* max = args.find("maxBytes");
    if (max == nullptr || !max->is_number()) return shown;
    const auto limit = static_cast<std::size_t>(max->as_number());
    if (utf8_length(shown) <= limit) return shown;
    const std::string kept = take_utf8(shown, limit);
    return kept + (kept.empty() || kept.back() == '\n' ? "" : "\n") + "[gm-fetch: body truncated to " + std::to_string(utf8_length(kept)) + " bytes of " + std::to_string(utf8_length(shown)) + " bytes]";
}

std::optional<std::string> shown_before(const std::string& text, const json::Value& args, std::chrono::steady_clock::time_point deadline) {
    if (args.find("match") == nullptr) return shown_text(text, args);
    auto task = std::make_shared<std::packaged_task<std::string()>>([text, args] { return shown_text(text, args); });
    std::future<std::string> done = task->get_future();
    std::thread([task] { (*task)(); }).detach();
    if (done.wait_until(deadline) != std::future_status::ready) return std::nullopt;
    return done.get();
}

bool capped(const std::string& text, const json::Value& args) {
    const json::Value* max = args.find("maxBytes");
    return max != nullptr && max->is_number() && utf8_length(text) > static_cast<std::size_t>(max->as_number());
}

json::Value timed_out(std::uint64_t timeout_ms) {
    json::Value reply;
    reply.set("ok", false);
    reply.set("error", "timed out after " + std::to_string(timeout_ms) + " ms");
    reply.set("code", "ETIMEDOUT");
    return reply;
}

json::Value error_of(std::string message, const std::string& code = "") {
    json::Value reply;
    reply.set("ok", false);
    reply.set("error", std::move(message));
    if (!code.empty()) reply.set("code", code);
    return reply;
}

std::string percent_decode(const std::string& raw, bool& valid) {
    std::string out;
    valid = true;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '+') {
            out += ' ';
        } else if (raw[i] == '%') {
            if (i + 2 >= raw.size() || !std::isxdigit(static_cast<unsigned char>(raw[i + 1])) || !std::isxdigit(static_cast<unsigned char>(raw[i + 2]))) {
                valid = false;
                return out;
            }
            out += static_cast<char>(std::stoi(raw.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            out += raw[i];
        }
    }
    return out;
}

std::optional<fs::path> save_path(const fs::path& workspace, const json::Value& args) {
    const json::Value* save = args.find("saveTo");
    if (save == nullptr || save->is_null()) return std::nullopt;
    fs::path target(save->as_string());
    if (!target.is_absolute()) target = workspace / target;
    return target.lexically_normal();
}

json::Value saved_reply(int status, std::uint64_t bytes, const std::string& final_url, int redirects, const fs::path& target) {
    json::Value reply;
    reply.set("ok", true);
    reply.set("status", status);
    reply.set("bytes", bytes);
    reply.set("finalUrl", final_url);
    reply.set("redirects", redirects);
    reply.set("savedTo", target.string());
    reply.set("output", std::to_string(status) + " " + std::to_string(bytes) + " bytes " + final_url + "\nsaved to " + target.string());
    return reply;
}

std::string over_cap_message(const std::string& headers) {
    const Parsed parsed = parse_headers(headers);
    const auto length = parsed.headers.find("content-length");
    const std::string size = length == parsed.headers.end() ? "" : length->second + " bytes, ";
    return "request failed: EFBIG: the body is " + size + "over the " + std::to_string(kMaxBodyBytes) +
           "-byte cap; call fetch again with saveTo: \"<file path>\" to write the body to a file, or use run_shell: curl -sSL -o <file> <url>";
}

json::Value get_data_url(const fs::path& workspace, const std::string& url, const json::Value& args, std::uint64_t timeout_ms, std::chrono::steady_clock::time_point deadline) {
    const auto comma = url.find(',');
    if (comma == std::string::npos || comma < 5) return error_of("url is not a valid URL");
    const std::string meta = url.substr(5, comma - 5);
    if (std::regex_search(meta, std::regex(";base64", std::regex::icase))) return error_of("base64 data URLs are not supported");
    bool valid = true;
    const std::string body = percent_decode(url.substr(comma + 1), valid);
    if (!valid) return error_of("url is not a valid URL");
    const std::string type = meta.substr(0, meta.find(';')).empty() ? "text/plain" : meta.substr(0, meta.find(';'));
    const bool html = type.rfind("text/html", 0) == 0 || type.rfind("application/xhtml", 0) == 0;
    if (const auto target = save_path(workspace, args)) {
        std::error_code ec;
        fs::create_directories(target->parent_path(), ec);
        if (const std::string problem = write_text(*target, body); !problem.empty()) return error_of("could not save to " + target->string() + ": " + problem);
        return saved_reply(200, utf8_length(body), url, 0, *target);
    }
    const std::string text = html ? html_to_text(body) : type.rfind("text/", 0) == 0 ? body : "(binary content not shown: " + type + "; pass saveTo to write it to a file)";
    std::optional<std::string> shown;
    try {
        shown = shown_before(text, args, deadline);
    } catch (const std::regex_error& error) {
        return error_of(std::string("match stopped: ") + error.what());
    }
    if (!shown) return timed_out(timeout_ms);
    const std::string full = "200 " + std::to_string(utf8_length(body)) + " bytes " + url + "\n" + *shown;
    json::Value reply;
    reply.set("ok", true);
    reply.set("status", 200);
    reply.set("bytes", static_cast<std::uint64_t>(utf8_length(body)));
    reply.set("finalUrl", url);
    reply.set("redirects", 0);
    if (archive_requested(args)) {
        const Archive archived = archive_source(workspace, body, url);
        reply.set("source", archived.id);
        reply.set("sourceNew", archived.created);
    }
    reply.set("output", full);
    return reply;
}

json::Value get_http(const fs::path& workspace, const fs::path& run_dir, const std::string& url, const json::Value& args, std::uint64_t timeout_ms, std::chrono::steady_clock::time_point deadline) {
    const bool bounded = deadline != std::chrono::steady_clock::time_point::max();
    const auto left = bounded ? std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count() : 0;
    if (bounded && left < 1) return timed_out(timeout_ms);
    char max_time[32];
    std::snprintf(max_time, sizeof(max_time), "%.3f", bounded ? static_cast<double>(left) / 1000.0 : 0.0);
    const std::optional<fs::path> target = save_path(workspace, args);
    const fs::path part = target ? fs::path(target->string() + ".gm-part") : fs::path();
    std::error_code ec;
    if (target) {
        if (fs::is_directory(*target, ec)) return error_of("saveTo is a directory: " + target->string());
        fs::create_directories(target->parent_path(), ec);
        fs::remove(part, ec);
    }
    std::vector<std::string> command{"curl", "-sS", "-L", "--max-redirs", std::to_string(kMaxRedirects), "--proto", "=http,https", "--proto-redir", "=http,https", "--max-time", max_time, "-A", "gm-fetch/1", "-H", "accept: text/html,text/plain;q=0.9,*/*;q=0.5", "-w", kMark + "%{url_effective}\n%{num_redirects}"};
    if (target) command.insert(command.end(), {"-D", "-", "-o", part.string()});
    else command.insert(command.end(), {"-i", "--max-filesize", std::to_string(kMaxBodyBytes)});
    command.insert(command.end(), {"--url", url});
    struct PartGuard {
        const fs::path& path;
        ~PartGuard() {
            std::error_code ignored;
            if (!path.empty()) fs::remove(path, ignored);
        }
    } guard{part};
    const auto outcome = proc::run(command, workspace, {}, static_cast<std::uint64_t>(left) + 5000);
    if (!outcome.started) return error_of("request failed: could not start curl");
    if (outcome.timed_out || outcome.exit_code == 28) return timed_out(timeout_ms);
    if (outcome.exit_code == 1 || outcome.exit_code == 3) return error_of("request failed: fetch failed");
    if (outcome.exit_code == 63) return error_of(over_cap_message(outcome.out.substr(0, outcome.out.rfind(kMark))), "EFBIG");
    if (outcome.exit_code != 0) {
        const auto found = kCurlCodes.find(outcome.exit_code);
        const std::string code = found == kCurlCodes.end() ? "" : found->second;
        std::string detail = outcome.err;
        while (!detail.empty() && std::isspace(static_cast<unsigned char>(detail.back()))) detail.pop_back();
        return error_of("request failed: " + (code.empty() ? (detail.empty() ? "curl exited " + std::to_string(outcome.exit_code) : detail) : code), code);
    }
    const auto mark_at = outcome.out.rfind(kMark);
    const std::string meta = outcome.out.substr(mark_at + kMark.size());
    const auto newline = meta.find('\n');
    const std::string final_url = meta.substr(0, newline);
    const int redirects = std::atoi(newline == std::string::npos ? "0" : meta.substr(newline + 1).c_str());
    const Parsed parsed = parse_headers(outcome.out.substr(0, mark_at));
    if (target) {
        if (parsed.status < 200 || parsed.status >= 300) {
            json::Value reply = error_of("HTTP status " + std::to_string(parsed.status) + ": nothing was saved");
            reply.set("status", parsed.status);
            return reply;
        }
        if (!fs::exists(part, ec)) write_text(part, "");
        const std::uint64_t saved = fs::file_size(part, ec);
        fs::rename(part, *target, ec);
        if (ec) return error_of("could not save to " + target->string() + ": " + ec.message());
        return saved_reply(parsed.status, saved, final_url, redirects, *target);
    }
    const auto type_found = parsed.headers.find("content-type");
    const std::string type = type_found == parsed.headers.end() ? "" : type_found->second;
    std::string text;
    if (type.find("text/html") != std::string::npos || type.find("application/xhtml") != std::string::npos) text = html_to_text(parsed.body);
    else if (type.empty() || type.rfind("text/", 0) == 0 || type.find("json") != std::string::npos || type.find("xml") != std::string::npos || type.find("javascript") != std::string::npos) text = parsed.body;
    else text = "(binary content not shown: " + type + "; pass saveTo to write it to a file)";
    const bool wanting_archive = archive_requested(args);
    const Archive archived = wanting_archive ? archive_source(workspace, parsed.body, final_url) : Archive{"", false};
    std::optional<std::string> shown;
    try {
        shown = shown_before(text, args, deadline);
    } catch (const std::regex_error& error) {
        return error_of(std::string("match stopped: ") + error.what());
    }
    if (!shown) return timed_out(timeout_ms);
    const std::string full = std::to_string(parsed.status) + " " + std::to_string(utf8_length(parsed.body)) + " bytes " + final_url + "\n" + *shown;
    json::Value reply;
    reply.set("ok", parsed.status >= 200 && parsed.status < 300);
    reply.set("status", parsed.status);
    reply.set("bytes", static_cast<std::uint64_t>(utf8_length(parsed.body)));
    reply.set("finalUrl", final_url);
    reply.set("redirects", redirects);
    if (wanting_archive) {
        reply.set("source", archived.id);
        reply.set("sourceNew", archived.created);
    }
    if (!capped(text, args)) {
        reply.set("output", full);
        return reply;
    }
    const json::Value artifact = store_artifact(run_dir, full);
    reply.set("output", full + "\n" + artifact.find("notice")->as_string());
    for (const auto& member : artifact.as_object()) reply.set(member.first, member.second);
    return reply;
}

std::optional<std::string> status_type(int status) {
    if (status == 408 || status == 429 || (status >= 500 && status <= 599)) return "HTTP-" + std::to_string(status);
    return std::nullopt;
}

std::optional<std::string> classify(const json::Value& result) {
    if (const json::Value* status = result.find("status"); status != nullptr && status->is_number()) return status_type(static_cast<int>(status->as_number()));
    const json::Value* code = result.find("code");
    if (code == nullptr || !code->is_string()) return std::nullopt;
    if (std::find(kTransient.begin(), kTransient.end(), code->as_string()) != kTransient.end()) return code->as_string();
    return std::nullopt;
}

double backoff_ms(int attempt) {
    static std::mt19937 engine{std::random_device{}()};
    const double base = std::min(kBaseMs * static_cast<double>(1ull << (attempt - 1)), kCapMs);
    std::uniform_real_distribution<double> jitter(-1.0, 1.0);
    return std::round(base * (1 + kJitter * jitter(engine)));
}

}

json::Value fetch_call(const json::Value& args, const fs::path& workspace, LockedLog& log, const fs::path& run_dir) {
    const json::Value* url_value = args.find("url");
    if (url_value == nullptr || !url_value->is_string()) return error_of("url must be a string");
    const std::string url = url_value->as_string();
    std::uint64_t timeout_ms = 0;
    if (const json::Value* t = args.find("timeoutMs"); t != nullptr && !t->is_null()) {
        if (!t->is_number() || !std::isfinite(t->as_number()) || std::floor(t->as_number()) != t->as_number() || t->as_number() < 1)
            return error_of("timeoutMs must be an integer from 1");
        timeout_ms = gm::timeout_ms_of(t->as_number());
    }
    if (const json::Value* max = args.find("maxBytes"); max != nullptr && !max->is_null()) {
        if (!max->is_number() || max->as_number() < 0 || max->as_number() > static_cast<double>(kMaxBodyBytes) || max->as_number() != static_cast<double>(static_cast<std::uint64_t>(max->as_number())))
            return error_of("maxBytes must be an integer from 0 to " + std::to_string(kMaxBodyBytes));
    }
    if (const json::Value* archive = args.find("archive"); archive != nullptr && !archive->is_null() && !archive->is_bool()) return error_of("archive must be a boolean");
    if (const json::Value* match = args.find("match"); match != nullptr && !match->is_null()) {
        if (!match->is_string() || match->as_string().size() > kMaxMatchChars) return error_of("match must be a string of at most " + std::to_string(kMaxMatchChars) + " characters");
        try {
            std::regex check(match->as_string());
        } catch (const std::regex_error& error) {
            return error_of(std::string("match is not a valid regular expression: ") + error.what());
        }
    }
    if (const json::Value* save = args.find("saveTo"); save != nullptr && !save->is_null()) {
        if (!save->is_string() || save->as_string().empty()) return error_of("saveTo must be a non-empty file path");
        for (const char* other : {"match", "maxBytes", "archive"}) {
            if (const json::Value* value = args.find(other); value != nullptr && !value->is_null()) return error_of(std::string("saveTo writes the raw body to a file and takes no ") + other);
        }
    }
    std::string scheme = url.substr(0, 8);
    std::transform(scheme.begin(), scheme.end(), scheme.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const bool data = scheme.rfind("data:", 0) == 0;
    const bool web = scheme.rfind("http:", 0) == 0 || scheme.rfind("https:", 0) == 0;
    if (!data && !std::regex_match(url, std::regex(R"(^[a-zA-Z][a-zA-Z0-9+.-]*:\/\/?\S+$)"))) return error_of("url is not a valid URL");
    if (!data && !web) return error_of("url must be an http, https or data URL");
    const auto deadline = timeout_ms == 0 ? std::chrono::steady_clock::time_point::max() : std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    int attempt = 0;
    for (;;) {
        ++attempt;
        json::Value result = data ? get_data_url(workspace, url, args, timeout_ms, deadline) : get_http(workspace, run_dir, url, args, timeout_ms, deadline);
        const auto error_type = classify(result);
        if (!error_type) {
            result.set("attempts", attempt);
            return result;
        }
        if (attempt > kRetries) {
            result.set("attempts", attempt);
            result.set("exhausted", true);
            return result;
        }
        const double delay = backoff_ms(attempt);
        if (std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<std::int64_t>(delay)) >= deadline) {
            result.set("attempts", attempt);
            result.set("exhausted", true);
            return result;
        }
        json::Value fields;
        fields.set("tool", "fetch");
        fields.set("attempt", attempt);
        fields.set("errorType", *error_type);
        fields.set("delayMs", delay);
        log.append("retry", std::move(fields));
        std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<std::int64_t>(delay)));
    }
}

}
