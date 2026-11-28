#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <mutex>

namespace gm::platform {

struct FileStamp {
    std::int64_t mtime = 0;
    std::uintmax_t size = 0;
    bool operator==(const FileStamp&) const = default;
};

using Mutex = std::mutex;

template <class M>
using LockGuard = std::lock_guard<M>;

std::optional<std::string> read_file(const std::filesystem::path& file);
std::optional<FileStamp> stamp_of(const std::filesystem::path& file);
std::vector<std::filesystem::path> regular_files_in(const std::filesystem::path& dir);
std::filesystem::path join_path(const std::filesystem::path& dir, std::string_view name);
std::filesystem::path normal_path(const std::filesystem::path& file);
std::filesystem::path absolute_path(const std::filesystem::path& file);
unsigned long process_id();
unsigned long user_id();

}
