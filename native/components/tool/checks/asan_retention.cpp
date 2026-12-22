#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <thread>

namespace gm::tool {
namespace {

namespace fs = std::filesystem;

constexpr int kWarm = 600;
constexpr int kCalls = 150;
constexpr std::uint64_t kWatchdogMs = 900000;
constexpr double kLimitBytesPerCall = 64.0;
constexpr const char* kHeapMarker = "asan-heap live ";
constexpr int kProbePollMs = 50;
constexpr int kProbeWaitMs = 10000;

std::size_t occurrences(const std::string& text, const std::string& word) {
    std::size_t count = 0;
    for (std::size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + word.size())) ++count;
    return count;
}

#if defined(_WIN32)
long long live_bytes(const Session&, long long) {
    return -1;
}
#else
long long live_bytes(const Session& session, long long pid) {
    const std::size_t before = occurrences(session.stderr_text(), kHeapMarker);
    ::kill(static_cast<pid_t>(pid), SIGUSR2);
    for (int waited = 0; waited < kProbeWaitMs; waited += kProbePollMs) {
        std::this_thread::sleep_for(std::chrono::milliseconds(kProbePollMs));
        const std::string text = session.stderr_text();
        if (occurrences(text, kHeapMarker) <= before) continue;
        const std::size_t at = text.rfind(kHeapMarker);
        return std::atoll(text.c_str() + at + std::strlen(kHeapMarker));
    }
    return -1;
}
#endif

}

CheckResult check_asan_retention(const std::string& binary) {
    CheckResult result;
    const char* enabled = std::getenv("GMNEW_ASAN_PROBE");
    if (enabled == nullptr || std::strcmp(enabled, "1") != 0) {
        result.summary = "skipped: set GMNEW_ASAN_PROBE=1 on an ASan build to read the worker's live heap";
        return result;
    }
    const auto started = std::chrono::steady_clock::now();
    const auto stamp = started.time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("gm-asan-retention-" + std::to_string(stamp));
    const fs::path workspace = sandbox / "ws";
    fs::create_directories(workspace);
    std::ofstream(sandbox / "quiet.json") << R"({"mcpServers":{"playwriter":{"disabled":true}}})";
    long long first = -1;
    long long second = -1;
    long long third = -1;
    {
        Session session(binary, workspace, sandbox, kWatchdogMs, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            start_session(session, "check-asan-retention");
            for (int i = 0; i < kWarm; ++i) session.body("return 1;");
            const long long pid = worker_pid(session);
            if (pid < 0) {
                result.failures.push_back("no gm-core worker process was found under the session");
            } else {
                first = live_bytes(session, pid);
                for (int i = 0; i < kCalls; ++i) session.body("return 1;");
                second = live_bytes(session, pid);
                for (int i = 0; i < kCalls; ++i) session.body("return 1;");
                third = live_bytes(session, pid);
                if (first < 0 || second < 0 || third < 0) {
                    result.failures.push_back("the worker did not answer the ASan probe; is this an ASan build?");
                } else {
                    const double first_window = static_cast<double>(second - first) / kCalls;
                    const double second_window = static_cast<double>(third - second) / kCalls;
                    if (first_window > kLimitBytesPerCall && second_window > kLimitBytesPerCall) {
                        result.failures.push_back("live heap grows " + std::to_string(first_window) + " then " + std::to_string(second_window) +
                                                  " bytes per run_code call over two windows of " + std::to_string(kCalls) + " calls (limit " +
                                                  std::to_string(kLimitBytesPerCall) + "; live " + std::to_string(first) + ", " + std::to_string(second) + ", " +
                                                  std::to_string(third) + " bytes)");
                    }
                    result.summary = "live heap per run_code call over two windows of " + std::to_string(kCalls) + " calls: " + std::to_string(first_window) +
                                     " then " + std::to_string(second_window) + " bytes (live " + std::to_string(first) + " after warm-up, " +
                                     std::to_string(second) + " then " + std::to_string(third) + " bytes)";
                }
            }
        }
        session.stop();
    }
    std::error_code ignored;
    fs::remove_all(sandbox, ignored);
    if (result.summary.empty()) {
        const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        result.summary = "the probe did not report a live heap (wall " + std::to_string(wall) + " s)";
    }
    return result;
}

}
