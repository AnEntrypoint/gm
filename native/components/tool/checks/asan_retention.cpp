#include "gm/tool.hpp"
#include "support.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <thread>
#include <vector>

namespace gm::tool {
namespace {

namespace fs = std::filesystem;

constexpr int kWarm = 600;
constexpr int kPoints = 12;
constexpr int kCallsPerPoint = 300;
constexpr int kProbesPerPoint = 5;
constexpr std::uint64_t kWatchdogMs = 1800000;
constexpr double kLimitBytesPerCall = 16.0;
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

long long median_live_bytes(const Session& session, long long pid) {
    std::vector<long long> probes;
    for (int i = 0; i < kProbesPerPoint; ++i) {
        const long long bytes = live_bytes(session, pid);
        if (bytes < 0) return -1;
        probes.push_back(bytes);
    }
    std::sort(probes.begin(), probes.end());
    return probes[probes.size() / 2];
}

double slope_per_call(const std::vector<long long>& samples) {
    const double n = static_cast<double>(samples.size());
    double mean_x = 0;
    double mean_y = 0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        mean_x += static_cast<double>(i) * kCallsPerPoint;
        mean_y += static_cast<double>(samples[i]);
    }
    mean_x /= n;
    mean_y /= n;
    double sxy = 0;
    double sxx = 0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const double dx = static_cast<double>(i) * kCallsPerPoint - mean_x;
        sxy += dx * (static_cast<double>(samples[i]) - mean_y);
        sxx += dx * dx;
    }
    return sxy / sxx;
}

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
    std::vector<long long> samples;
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
                for (int point = 0; point < kPoints; ++point) {
                    if (point > 0) {
                        for (int i = 0; i < kCallsPerPoint; ++i) session.body("return 1;");
                    }
                    samples.push_back(median_live_bytes(session, pid));
                }
                const bool probed = std::find(samples.begin(), samples.end(), -1LL) == samples.end();
                if (!probed) {
                    result.failures.push_back("the worker did not answer the ASan probe; is this an ASan build?");
                } else {
                    const double per_call = slope_per_call(samples);
                    const std::string series = [&samples] {
                        std::string text;
                        for (const long long bytes : samples) text += (text.empty() ? "" : " ") + std::to_string(bytes);
                        return text;
                    }();
                    if (per_call > kLimitBytesPerCall) {
                        result.failures.push_back("live heap grows " + std::to_string(per_call) + " bytes per run_code call (least-squares slope over " +
                                                  std::to_string((kPoints - 1) * kCallsPerPoint) + " calls after warm-up; limit " + std::to_string(kLimitBytesPerCall) +
                                                  "; median live bytes per point: " + series + ")");
                    }
                    result.summary = "live heap slope over " + std::to_string((kPoints - 1) * kCallsPerPoint) + " run_code calls after warm-up: " +
                                     std::to_string(per_call) + " bytes per call (median of " + std::to_string(kProbesPerPoint) + " probes at " +
                                     std::to_string(kPoints) + " points; live bytes: " + series + ")";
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
