#include "gm/runcode.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <exception>
#if defined(__GNUC__) || defined(__clang__)
#include <cxxabi.h>
#endif
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <typeinfo>
#include <vector>

#include "engine.hpp"
#include "platform.hpp"

namespace gm {
namespace {

using engine::Session;
namespace fs = std::filesystem;

std::string as_returning_body(std::string_view body) {
    std::size_t start = 0;
    while (start < body.size() && std::isspace(static_cast<unsigned char>(body[start])) != 0) ++start;
    std::size_t end = body.size();
    while (end > start && (std::isspace(static_cast<unsigned char>(body[end - 1])) != 0 || body[end - 1] == ';')) --end;
    const std::string text(body.substr(start, end - start));
    if (text.empty() || text.find_first_of(";\n\r") != std::string::npos || text.find("return") != std::string::npos) return std::string(body);
    static const char* const kStatements[] = {"const ", "let ", "var ", "if", "for", "while", "do", "switch", "try", "throw", "function", "class", "import", "export", "break", "continue", "{"};
    for (const char* statement : kStatements) {
        if (text.rfind(statement, 0) == 0) return std::string(body);
    }
    return "return (" + text + ");";
}

std::size_t count_newlines(std::string_view text) {
    return static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n'));
}

std::string load_error(const std::string& text, std::string_view body, std::size_t head, std::size_t removed, const std::string& source_name) {
    const std::string marker = source_name + ":";
    const std::size_t at = text.find(marker);
    if (at == std::string::npos) return "the body does not load: " + text;
    const std::string message = "the body does not load: " + text.substr(0, text.find('\n'));
    const std::string_view rest = std::string_view(text).substr(at + marker.size());
    const char* end = rest.data() + rest.size();
    std::size_t line = 0;
    std::size_t column = 0;
    auto parsed_line = std::from_chars(rest.data(), end, line);
    if (parsed_line.ec != std::errc() || parsed_line.ptr == end || *parsed_line.ptr != ':') return message;
    if (std::from_chars(parsed_line.ptr + 1, end, column).ec != std::errc()) return message;
    const long long body_line = static_cast<long long>(line) - static_cast<long long>(head) + static_cast<long long>(removed);
    const long long body_lines = static_cast<long long>(count_newlines(body)) + 1;
    if (body_line < 1 || body_line > body_lines) return message;
    return message + " (line " + std::to_string(body_line) + ", column " + std::to_string(column) + ")";
}

std::string with_data_hint(std::string message, std::string_view body) {
    constexpr std::string_view hint = "; text that holds backticks or ${ belongs in run_code's data argument, read in the body as data.<name>";
    const bool unloadable = message.starts_with("the body does not load") && (body.find('`') != std::string_view::npos || body.find("${") != std::string_view::npos);
    bool interpolated = false;
    if (const std::size_t undefined = message.find(" is not defined"); undefined != std::string::npos && undefined > 0) {
        const std::size_t space = message.rfind(' ', undefined - 1);
        const std::size_t start = space == std::string::npos ? 0 : space + 1;
        interpolated = undefined > start && body.find("${" + message.substr(start, undefined - start)) != std::string_view::npos;
    }
    return unloadable || interpolated ? message + std::string(hint) : message;
}

std::optional<std::string> read_text(const fs::path& path) {
    return platform::read_file(path);
}

bool project_is_module(const fs::path& project_root) {
    const auto text = read_text(platform::join_path(project_root, "package.json"));
    if (!text) return false;
    auto parsed = json::parse(*text);
    if (!parsed) return false;
    const json::Value* type = parsed->find("type");
    return type != nullptr && type->is_string() && type->as_string() == "module";
}
bool is_quote(char c) { return c == '\'' || c == '"'; }

bool is_space(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }

std::string_view trim_left(std::string_view text) {
    while (!text.empty() && is_space(text.front())) text.remove_prefix(1);
    return text;
}

std::string_view trim_right(std::string_view text) {
    while (!text.empty() && is_space(text.back())) text.remove_suffix(1);
    return text;
}

bool starts_import(std::string_view line) {
    const std::string_view text = trim_left(line);
    return text.starts_with("import") && text.size() > 6 && is_space(text[6]);
}

bool is_code_line(std::string_view line) {
    const std::string_view text = trim_left(line);
    return !text.empty() && !text.starts_with("//");
}

bool closes_import(std::string_view line) {
    std::string_view text = trim_right(line);
    if (text.ends_with(';')) text = trim_right(text.substr(0, text.size() - 1));
    if (text.size() < 3 || !is_quote(text.back())) return false;
    const std::size_t open = text.find_last_of("'\"", text.size() - 2);
    return open != std::string_view::npos && open + 1 < text.size() - 1;
}

bool is_local_specifier(std::string_view path) {
    return path.starts_with("/") || path.starts_with("./") || path.starts_with("../");
}

std::string absolute_specifiers(const std::string& statement, const fs::path& project) {
    std::string out;
    std::size_t at = 0;
    while (at < statement.size()) {
        if (is_quote(statement[at])) {
            const std::size_t close = statement.find_first_of("'\"", at + 1);
            if (close != std::string::npos && statement[close] == statement[at]) {
                const std::string_view path = std::string_view(statement).substr(at + 1, close - at - 1);
                if (is_local_specifier(path)) {
                    const std::string quote(1, statement[at]);
                    out += quote + platform::normal_path(platform::join_path(project, path)).generic_string() + quote;
                    at = close + 1;
                    continue;
                }
            }
        }
        out += statement[at];
        at += 1;
    }
    return out;
}

std::string join_lines(const std::vector<std::string>& lines) {
    std::string out;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) out += '\n';
        out += lines[i];
    }
    return out;
}

struct ModuleSplit {
    std::string imports;
    std::string code;
    std::size_t removed_lines;
};

deoxidene::Result<ModuleSplit, std::string> split_module_body(std::string_view body, const fs::path& project) {
    std::vector<std::string> statements;
    std::vector<std::string> code;
    std::optional<std::string> pending;
    bool started = false;
    std::size_t from = 0;
    for (;;) {
        const std::size_t newline = body.find('\n', from);
        const std::string line(body.substr(from, newline == std::string_view::npos ? std::string_view::npos : newline - from));
        if (pending) {
            *pending += "\n" + line;
            if (closes_import(line)) {
                statements.push_back(std::move(*pending));
                pending.reset();
            }
        } else if (!started && starts_import(line)) {
            if (closes_import(line)) statements.push_back(line);
            else pending = line;
        } else {
            if (is_code_line(line)) started = true;
            code.push_back(line);
        }
        if (newline == std::string_view::npos) break;
        from = newline + 1;
    }
    if (pending) return deoxidene::Err<std::string>("an import statement is not closed");
    for (std::string& statement : statements) statement = absolute_specifiers(statement, project);
    const std::string code_text = join_lines(code);
    ModuleSplit split{join_lines(statements), code_text, count_newlines(body) - count_newlines(code_text)};
    return split;
}

std::string verb_name_of(std::string_view name) { return std::string(name.substr(std::string_view("verb:").size())); }

json::Value verbs_array(const std::vector<VerbInfo>& verb_list) {
    json::Value list(json::Array{});
    for (const auto& verb : verb_list) {
        json::Value entry;
        entry.set("name", verb.name);
        entry.set("description", verb.description);
        auto schema = json::parse(verb.input_schema_json.empty() ? std::string_view("{}") : verb.input_schema_json);
        entry.set("inputSchema", schema ? std::move(*schema) : json::Value(json::Object{}));
        list.push(std::move(entry));
    }
    return list;
}

class ModuleFile {
public:
    ModuleFile(const fs::path& project_root, std::string_view source) {
        static std::atomic<unsigned> counter{0};
        const std::string name = "body-" + std::to_string(platform::process_id()) + "-" + std::to_string(counter.fetch_add(1)) + ".mjs";
        std::error_code ec;
        for (const fs::path& dir : {project_root / ".gm" / "run-code", fs::temp_directory_path(ec) / "gm-run-code"}) {
            fs::create_directories(dir, ec);
            const fs::path candidate = dir / name;
            std::ofstream out(candidate, std::ios::binary);
            out.write(source.data(), static_cast<std::streamsize>(source.size()));
            if (out) {
                path_ = platform::absolute_path(candidate);
                return;
            }
            fs::remove(candidate, ec);
        }
    }
    ~ModuleFile() {
        std::error_code ec;
        if (!path_.empty()) fs::remove(path_, ec);
    }
    ModuleFile(const ModuleFile&) = delete;
    ModuleFile& operator=(const ModuleFile&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

}

deoxidene::Result<json::Value, std::string> run_body(VerbTable& verbs, std::string_view body,
                                                     const std::filesystem::path& project_root, std::string_view format,
                                                     BodyControlsPtr controls) {
    using Fail = deoxidene::Err<std::string>;
    if (body.find_first_not_of(" \t\r\n") == std::string_view::npos) return Fail("body must be a non-empty string");

    if (!controls) controls = thread_body_controls();
    if (!controls) controls = std::make_shared<BodyControls>();
    Session session;
    session.gm_verbs = &verbs;
    session.gm_verb_list = verbs.list();
    session.cancel = &controls->stopped;
    session.console = &controls->console;
    session.module_root = project_root;
    session.js_budget = controls->js_budget;
    session.deadline_budget = controls->js_budget;
    session.started = std::chrono::steady_clock::now();

    const bool esm = format.empty() ? project_is_module(project_root) : format == "esm";
    auto split = split_module_body(body, project_root);
    if (!esm && split && !split->imports.empty()) return Fail("refused: a CommonJS body cannot use a static import; use format esm");

    json::Value config;
    config.set("kind", std::string("body"));
    config.set("root", project_root.generic_string());
    config.set("verbs", verbs_array(session.gm_verb_list));
    if (!controls->data_json.empty()) {
        auto data = json::parse(controls->data_json);
        if (!data) return Fail("the data argument is not JSON: " + data.error());
        config.set("data", std::move(*data));
    }
    std::string source_name = "<body>";
    std::size_t head = 1;
    std::size_t removed = 0;
    std::optional<ModuleFile> module;
    if (esm) {
        if (!split) return Fail("the body does not load: " + split.error());
        const std::string source = split->imports + "\nexport default async function body(gm, require, data) {\n" + split->code + "\n}\n";
        head = count_newlines(split->imports) + 2;
        removed = split->removed_lines;
        module.emplace(project_root, source);
        if (module->path().empty()) return Fail("the body module could not be written");
        source_name = module->path().generic_string();
        config.set("module", source_name);
    } else {
        config.set("body", as_returning_body(body));
    }

    auto run = engine::execute(session, std::move(config), [&](std::string_view name, std::string_view args, bool& failed) -> std::string {
        if (name == "console") {
            if (session.console != nullptr) session.console->add(args);
            return {};
        }
        if (name.starts_with("verb:")) {
            json::Value verb_args(json::Object{});
            auto parsed = json::parse(args);
            if (parsed && !parsed->is_null()) verb_args = std::move(*parsed);
            json::Value reply;
#if defined(__cpp_exceptions)
            try {
#endif
                reply = session.gm_verbs->call(verb_name_of(name), verb_args);
#if defined(__cpp_exceptions)
            } catch (const std::exception& err) {
                reply = engine::failed_reply(err.what());
            } catch (...) {
#if defined(__GNUC__) || defined(__clang__)
                const std::type_info* thrown = abi::__cxa_current_exception_type();
                reply = engine::failed_reply("the verb failed with a non-standard exception" + std::string(thrown != nullptr ? " of type " + std::string(thrown->name()) : std::string()));
#else
                reply = engine::failed_reply("the verb failed");
#endif
            }
#endif
            return json::dump(reply);
        }
        failed = true;
        return "the host has no call " + std::string(name);
    });
    if (!run) return Fail(run.error());
    switch (run->outcome) {
        case engine::Outcome::Fulfilled: {
            auto converted = json::parse(run->text);
            if (!converted) return Fail(converted.error());
            return std::move(*converted);
        }
        case engine::Outcome::Rejected: {
            constexpr std::string_view load_prefix = "LOAD:";
            constexpr std::string_view json_prefix = "JSON:";
            if (run->text.starts_with(load_prefix)) {
                return Fail(with_data_hint(load_error(run->text.substr(load_prefix.size()), body, head, removed, source_name), body));
            }
            if (run->text.starts_with(json_prefix)) return Fail(run->text.substr(json_prefix.size()));
            return Fail(with_data_hint(engine::deadline_or(session, run->text), body));
        }
        case engine::Outcome::Stopped:
            return Fail(with_data_hint(engine::deadline_or(session, "the call did not finish"), body));
        case engine::Outcome::Unsettled:
            break;
    }
    return Fail("the body stopped before it returned");
}

}

namespace gm {

void ConsoleBuffer::add(std::string_view text) {
    if (text.size() > kLineBytes) {
        std::size_t cut = kLineBytes;
        while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) cut -= 1;
        text = text.substr(0, cut);
    }
    if (lines.size() >= kLines || bytes + text.size() > kBytes) {
        dropped += 1;
        return;
    }
    lines.emplace_back(text);
    bytes += text.size();
}

}


namespace gm {

int requested_exit_code() { return engine::requested_exit_code(); }

}
