#include "engine.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <memory>
#include <thread>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "edge_shim.h"
#include "platform.hpp"

namespace gm::engine {
namespace {

namespace fs = std::filesystem;

constexpr std::chrono::milliseconds watchdog_retry{5};
constexpr std::chrono::milliseconds watchdog_poll{100};

std::atomic<int> sticky_exit_code{0};

struct EdgeDeleter {
    void operator()(gm_edge* edge) const { gm_edge_free(edge); }
};

struct Call {
    Session* session;
    const HostHandler* handler;
    std::string config_text;
    bool bounded;
};

bool deadline_reached(Session& session) {
    const auto now = Clock::now();
    if (session.cancel != nullptr && session.cancel->load(std::memory_order_relaxed)) {
        session.cancelled = true;
        return true;
    }
    if (session.js_budget.count() > 0) {
        Clock::duration paused;
        Clock::time_point started;
        {
            std::lock_guard lock(session.pause_mutex);
            paused = session.paused;
            if (session.host_depth > 0) paused += now - session.host_start;
            started = session.started;
        }
        if (now - started - paused >= session.js_budget) {
            session.deadline_passed = true;
            return true;
        }
    }
    if (session.deadline == Clock::time_point::max() || now < session.deadline) return false;
    session.deadline_passed = true;
    return true;
}

Clock::time_point next_wake(Session& session) {
    const auto now = Clock::now();
    if (session.deadline_passed || session.cancelled) return now + watchdog_retry;
    auto wake = now + watchdog_poll;
    if (session.deadline < wake) wake = session.deadline;
    if (session.js_budget.count() > 0) {
        std::lock_guard lock(session.pause_mutex);
        if (session.host_depth == 0) wake = std::min(wake, session.started + session.paused + session.js_budget);
    }
    return wake;
}

void restart_clock(Session& session, bool bounded) {
    const auto now = Clock::now();
    std::lock_guard lock(session.pause_mutex);
    session.started = now;
    session.paused = Clock::duration{0};
    if (bounded) session.deadline = now + session.deadline_budget;
}

void return_freed_memory() {
#if defined(__GLIBC__)
    malloc_trim(0);
#endif
}

char* host_trampoline(void* user, const char* name, const char* args, int* failed) {
    auto* call = static_cast<Call*>(user);
    const std::string_view verb(name);
    if (verb == "config") {
        restart_clock(*call->session, call->bounded);
        return gm_edge_copy_string(call->config_text.data(), call->config_text.size());
    }
    std::string reply;
    bool failure = false;
    HostPause paused(*call->session);
#if defined(__cpp_exceptions)
    try {
#endif
        reply = (*call->handler)(verb, args, failure);
#if defined(__cpp_exceptions)
    } catch (const std::exception& err) {
        reply = err.what();
        failure = true;
    } catch (...) {
        reply = "the host call failed";
        failure = true;
    }
#endif
    *failed = failure ? 1 : 0;
    return gm_edge_copy_string(reply.data(), reply.size());
}

std::string hex_of(std::string_view text) {
    std::uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    char out[17];
    std::snprintf(out, sizeof out, "%016llx", static_cast<unsigned long long>(hash));
    return out;
}

fs::path write_runner() {
    const std::string_view source = runner_source();
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) / ("gm-edgejs-" + std::to_string(platform::user_id()));
    fs::create_directories(dir, ec);
    const fs::path path = dir / ("runner-" + hex_of(source) + ".cjs");
    if (fs::exists(path, ec) && fs::file_size(path, ec) == source.size()) return path;
    const fs::path partial = dir / ("runner-" + std::to_string(platform::process_id()) + ".partial");
    {
        std::ofstream out(partial, std::ios::binary);
        out.write(source.data(), static_cast<std::streamsize>(source.size()));
        if (!out) return {};
    }
    fs::rename(partial, path, ec);
    return ec ? fs::path{} : path;
}

const fs::path& runner_path() {
    static const fs::path path = write_runner();
    return path;
}

}

bool available() { return gm_edge_available() != 0; }

int requested_exit_code() { return sticky_exit_code.load(); }

json::Value failed_reply(std::string error) {
    json::Value reply;
    reply.set("ok", false);
    reply.set("error", std::move(error));
    return reply;
}

std::string deadline_or(const Session& session, std::string text) {
    if (session.cancelled) return "the body was stopped";
    if (!session.deadline_passed) return text;
    if (session.js_budget.count() > 0) {
        return "the body passed its JavaScript deadline of " + std::to_string(session.js_budget.count()) + " ms";
    }
    return "the call passed its deadline of " + std::to_string(session.deadline_budget.count()) + " ms";
}

deoxidene::Result<Execution, std::string> execute(Session& session, json::Value config, const HostHandler& handler) {
    using Fail = deoxidene::Err<std::string>;
    if (!available()) return Fail("run_code needs edge.js, which this platform build does not carry");
    const fs::path& runner = runner_path();
    if (runner.empty()) return Fail("the JavaScript runner could not be written to the temporary directory");

    Call call{&session, &handler, json::dump(config), session.deadline != Clock::time_point::max()};
    char error[256] = {0};
    std::unique_ptr<gm_edge, EdgeDeleter> edge(gm_edge_create(host_trampoline, &call, error, sizeof error));
    if (!edge) return Fail(std::string("the JavaScript runtime did not start: ") + error);

    std::mutex finished_mutex;
    std::condition_variable finished_changed;
    bool finished = false;
    std::thread watchdog([&] {
        std::unique_lock lock(finished_mutex);
        while (!finished_changed.wait_until(lock, next_wake(session), [&] { return finished; })) {
            if (deadline_reached(session)) gm_edge_terminate(edge.get());
        }
    });
    gm_edge_result result;
    gm_edge_run_file(edge.get(), runner.string().c_str(), &result);
    {
        std::lock_guard lock(finished_mutex);
        finished = true;
    }
    finished_changed.notify_all();
    watchdog.join();

    Execution execution;
    execution.exit_code = result.exit_code;
    if (result.settled != 0) {
        execution.outcome = result.ok != 0 ? Outcome::Fulfilled : Outcome::Rejected;
        execution.text = result.value != nullptr ? result.value : "";
        if (result.exit_code != 0) sticky_exit_code = result.exit_code;
    } else if (result.terminated != 0) {
        execution.outcome = Outcome::Stopped;
    } else if (result.exit_code != 0) {
        execution.outcome = Outcome::Rejected;
        execution.text = "the body ended the process with exit code " + std::to_string(result.exit_code);
    } else {
        execution.outcome = Outcome::Unsettled;
        if (result.error != nullptr) execution.text = result.error;
    }
    gm_edge_free_result(&result);
    edge.reset();
    return_freed_memory();
    return execution;
}

deoxidene::Result<std::string, std::string> stringify_function_of(std::string_view parameter, std::string_view source,
                                                                  const json::Value& argument, std::chrono::milliseconds deadline) {
    using Fail = deoxidene::Err<std::string>;
    Session session;
    session.deadline_budget = deadline;
    session.deadline = Clock::now() + deadline;
    json::Value config;
    config.set("kind", "stringify");
    config.set("parameter", std::string(parameter));
    config.set("source", std::string(source));
    config.set("argument", json::dump(argument));
    auto run = execute(session, std::move(config), [](std::string_view name, std::string_view, bool& failed) {
        failed = true;
        return "the host has no verb " + std::string(name);
    });
    if (!run) return Fail(run.error());
    if (run->outcome == Outcome::Fulfilled) return run->text;
    if (run->outcome == Outcome::Rejected) return Fail(run->text);
    return Fail(deadline_or(session, "the call did not finish"));
}

}
