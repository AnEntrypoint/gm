#include "gm/tool.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>

namespace gm::tool {

Session::Session(const std::string& binary, const std::filesystem::path& workspace, const std::filesystem::path& home,
                 std::uint64_t watchdog_ms, bool quiet, std::vector<std::string> extra, std::vector<std::pair<std::string, std::string>> env) {
    std::vector<std::string> argv{binary, "serve", "--workspace", workspace.string(), "--run-dir", (workspace / "runs" / "check").string()};
    if (quiet) {
        argv.push_back("--mcp-config");
        argv.push_back((home / "quiet.json").string());
    }
    argv.insert(argv.end(), extra.begin(), extra.end());
    start(argv, workspace, home, watchdog_ms, std::move(env));
}

Session::Session(std::vector<std::string> argv, const std::filesystem::path& workspace, const std::filesystem::path& home, std::uint64_t watchdog_ms) {
    start(argv, workspace, home, watchdog_ms);
}

void Session::start(const std::vector<std::string>& argv, const std::filesystem::path& workspace, const std::filesystem::path& home, std::uint64_t watchdog_ms,
                    std::vector<std::pair<std::string, std::string>> env) {
    proc::SpawnOptions options(workspace);
    options.own_group = true;
    options.capture_stderr = true;
    options.env = {{"HOME", home.string()}};
    options.env.insert(options.env.end(), env.begin(), env.end());
    auto spawned = proc::Child::spawn(argv, options);
    if (!spawned) return;
    child_ = *spawned;
    inbox_ = std::make_shared<Inbox>();
    std::thread([child = child_, inbox = inbox_] {
        for (;;) {
            auto chunk = child->read_error_chunk();
            if (!chunk) break;
            std::lock_guard lock(inbox->mutex);
            inbox->errors += *chunk;
        }
    }).detach();
    std::thread([child = child_, inbox = inbox_] {
        for (;;) {
            auto line = child->read_line();
            if (!line) break;
            auto parsed = json::parse(*line);
            std::lock_guard lock(inbox->mutex);
            if (!parsed) {
                inbox->strays.push_back(*line);
                continue;
            }
            const json::Value* id = parsed->find("id");
            if (!id || !id->is_number()) {
                if (parsed->find("method")) inbox->notes.push_back(*parsed);
                continue;
            }
            inbox->replies[static_cast<std::int64_t>(id->as_number())] = *parsed;
            inbox->cv.notify_all();
        }
        std::lock_guard lock(inbox->mutex);
        inbox->closed = true;
        inbox->cv.notify_all();
    }).detach();
    watchdog_ = std::thread([this, watchdog_ms] {
        std::unique_lock lock(mutex_);
        if (!done_cv_.wait_for(lock, std::chrono::milliseconds(watchdog_ms), [this] { return done_; })) {
            expired_ = true;
            if (child_) child_->kill();
        }
    });
}

Session::~Session() { stop(); }

void Session::close_input() {
    if (child_) child_->close_input();
}

std::optional<int> Session::wait_exit(std::chrono::milliseconds timeout) {
    if (!child_) return std::nullopt;
    child_->close_input();
    return child_->wait_for(timeout);
}

void Session::stop() {
    {
        std::lock_guard lock(mutex_);
        done_ = true;
    }
    done_cv_.notify_all();
    if (watchdog_.joinable()) watchdog_.join();
    if (child_) {
        child_->close_input();
        child_->kill();
        child_->wait_for(std::chrono::milliseconds(2000));
        child_.reset();
    }
}

std::vector<long long> Session::descendants() const {
    std::vector<long long> found;
    if (!child_) return found;
    std::map<long long, std::vector<long long>> children;
    for (const auto& row : proc::process_table()) children[row.parent].push_back(row.pid);
    std::vector<long long> frontier{child_->pid()};
    while (!frontier.empty()) {
        const long long current = frontier.back();
        frontier.pop_back();
        for (long long next : children[current]) {
            found.push_back(next);
            frontier.push_back(next);
        }
    }
    return found;
}

void Session::notify(const std::string& method, json::Value params) {
    if (!child_) return;
    json::Value message = json::Object{{"jsonrpc", "2.0"}, {"method", method}, {"params", std::move(params)}};
    child_->write_line(json::dump(message));
}

std::int64_t Session::send(const std::string& method, json::Value params) {
    if (!child_) return -1;
    const std::int64_t id = next_id_.fetch_add(1);
    json::Value message = json::Object{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
    if (!child_->write_line(json::dump(message))) return -1;
    return id;
}

std::string Session::stderr_text() const {
    if (!inbox_) return {};
    std::lock_guard lock(inbox_->mutex);
    return inbox_->errors;
}

long long Session::pid() const { return child_ ? child_->pid() : -1; }

std::vector<std::string> Session::stray_lines() const {
    if (!inbox_) return {};
    std::lock_guard lock(inbox_->mutex);
    return inbox_->strays;
}

std::vector<json::Value> Session::notes() const {
    if (!inbox_) return {};
    std::lock_guard lock(inbox_->mutex);
    return inbox_->notes;
}

std::optional<json::Value> Session::await_reply(std::int64_t id, std::chrono::milliseconds wait) {
    if (!inbox_) return std::nullopt;
    std::unique_lock lock(inbox_->mutex);
    inbox_->cv.wait_for(lock, wait, [&] { return inbox_->replies.count(id) > 0 || inbox_->closed; });
    const auto found = inbox_->replies.find(id);
    if (found == inbox_->replies.end()) return std::nullopt;
    json::Value reply = found->second;
    inbox_->replies.erase(found);
    return reply;
}

json::Value Session::rpc(const std::string& method, json::Value params) {
    const std::int64_t id = send(method, std::move(params));
    if (id < 0) return nullptr;
    const auto reply = await_reply(id, std::chrono::hours(24));
    return reply ? *reply : json::Value();
}

std::string flat_text(const json::Value& content) {
    std::string text;
    std::string returned;
    bool plain = false;
    for (const json::Value& block : content.as_array()) {
        const json::Value* part = block.find("text");
        if (!part || !part->is_string()) continue;
        if (!text.empty()) {
            text.push_back('\n');
            text += part->as_string();
            continue;
        }
        auto envelope = json::parse(part->as_string());
        const json::Value* output = envelope ? envelope->find("output") : nullptr;
        plain = output != nullptr && !output->is_object() && !output->is_array();
        if (!plain) {
            text = part->as_string();
            continue;
        }
        returned = output->is_string() ? output->as_string() : json::dump(*output);
        envelope->set("output", "[the output is the line after this one]");
        text = json::dump(*envelope);
    }
    if (plain) text += "\n" + returned;
    return text;
}

std::string Session::body(const std::string& source) {
    json::Value reply = rpc("tools/call", json::Object{{"name", "run_code"}, {"arguments", json::Object{{"body", source}}}});
    const json::Value* result = reply.find("result");
    const json::Value* content = result ? result->find("content") : nullptr;
    if (!content || !content->is_array()) return json::dump(reply);
    const std::string text = flat_text(*content);
    return text.empty() ? json::dump(reply) : text;
}

std::string tool_text(Session& session, const std::string& name, json::Value args) {
    const json::Value reply = session.rpc("tools/call", json::Object{{"name", name}, {"arguments", std::move(args)}});
    const json::Value* result = reply.find("result");
    const json::Value* content = result ? result->find("content") : nullptr;
    if (!content || !content->is_array()) return json::dump(reply);
    const std::string text = flat_text(*content);
    return text.empty() ? json::dump(reply) : text;
}

json::Value tool_json(Session& session, const std::string& name, json::Value args) {
    const json::Value reply = session.rpc("tools/call", json::Object{{"name", name}, {"arguments", std::move(args)}});
    const json::Value* result = reply.find("result");
    const json::Value* content = result ? result->find("content") : nullptr;
    const json::Value* first = content && content->is_array() && !content->as_array().empty() ? content->as_array().front().find("text") : nullptr;
    const std::string text = first && first->is_string() ? first->as_string() : json::dump(reply);
    auto parsed = json::parse(text);
    if (!parsed) return json::Object{{"ok", false}, {"error", name + " reply was not JSON: " + text.substr(0, 200)}};
    json::Value envelope = *parsed;
    const json::Value* output = envelope.find("output");
    if (output != nullptr && output->is_string()) {
        if (auto value_json = json::parse(output->as_string())) envelope.set("output", *value_json);
    }
    return envelope;
}

void set_env(const char* name, const char* value) {
#if defined(_WIN32)
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

void unset_env(const char* name) {
#if defined(_WIN32)
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

std::vector<json::Value> run_events(const std::filesystem::path& log, const std::string& kind) {
    std::vector<json::Value> events;
    std::ifstream in(log);
    std::string line;
    while (std::getline(in, line)) {
        auto parsed = json::parse(line);
        if (!parsed) continue;
        const json::Value* found = parsed->find("kind");
        if (found != nullptr && found->is_string() && found->as_string() == kind) events.push_back(*parsed);
    }
    return events;
}

json::Value output_value(const json::Value& reply) {
    const json::Value* output = reply.find("output");
    if (output == nullptr) return json::Value();
    if (output->is_string()) {
        if (auto parsed = json::parse(output->as_string())) return *parsed;
    }
    return *output;
}

const json::Value* value_at(const json::Value& value, const std::string& dotted) {
    const json::Value* at = &value;
    std::size_t start = 0;
    while (start <= dotted.size()) {
        const std::size_t dot = dotted.find('.', start);
        const std::string key = dotted.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        at = at->find(key);
        if (at == nullptr) return nullptr;
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    return at;
}

std::string text_at(const json::Value& value, const std::string& dotted) {
    const json::Value* found = value_at(value, dotted);
    return found != nullptr && found->is_string() ? found->as_string() : std::string();
}

}
