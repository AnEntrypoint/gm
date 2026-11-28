#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "deoxidene/result.hpp"
#include "gm/host.hpp"
#include "gm/json.hpp"
#include "gm/verbs.hpp"

namespace gm {
struct ConsoleBuffer;
}

namespace gm::engine {

using Clock = std::chrono::steady_clock;

struct Session {
    VerbTable* gm_verbs = nullptr;
    std::vector<VerbInfo> gm_verb_list;
    const HostServices* host = nullptr;
    std::filesystem::path module_root;
    gm::ConsoleBuffer* console = nullptr;
    Clock::time_point deadline = Clock::time_point::max();
    std::chrono::milliseconds deadline_budget{0};
    std::atomic<bool> deadline_passed{false};
    std::atomic<bool>* cancel = nullptr;
    std::atomic<bool> cancelled{false};
    std::chrono::milliseconds js_budget{0};
    Clock::time_point started = Clock::now();
    Clock::duration paused{0};
    Clock::time_point host_start{};
    int host_depth = 0;
    std::mutex pause_mutex;
};

class HostPause {
public:
    explicit HostPause(Session& session) : session_(session) {
        std::lock_guard lock(session_.pause_mutex);
        if (session_.host_depth++ == 0) session_.host_start = Clock::now();
    }
    ~HostPause() {
        std::lock_guard lock(session_.pause_mutex);
        if (--session_.host_depth == 0) {
            session_.paused += Clock::now() - session_.host_start;
            session_.host_start = {};
        }
    }
    HostPause(const HostPause&) = delete;
    HostPause& operator=(const HostPause&) = delete;

private:
    Session& session_;
};

using HostHandler = std::function<std::string(std::string_view name, std::string_view args, bool& failed)>;

enum class Outcome { Fulfilled, Rejected, Stopped, Unsettled };

struct Execution {
    Outcome outcome = Outcome::Unsettled;
    std::string text;
    int exit_code = 0;
};

bool available();
bool past_deadline(Session& session);
deoxidene::Result<Execution, std::string> execute(Session& session, json::Value config, const HostHandler& handler);
std::string deadline_or(const Session& session, std::string text);
json::Value failed_reply(std::string error);
int requested_exit_code();

deoxidene::Result<std::string, std::string> stringify_function_of(std::string_view parameter, std::string_view source,
                                                                  const json::Value& argument, std::chrono::milliseconds deadline);

std::string_view runner_source();

}
