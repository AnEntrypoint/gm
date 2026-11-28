#include "platform.hpp"

#include <fstream>
#include <iterator>
#include <system_error>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace gm::platform {


std::optional<std::string> read_file(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::optional<FileStamp> stamp_of(const std::filesystem::path& file) {
    std::error_code ec;
    auto mtime = std::filesystem::last_write_time(file, ec);
    if (ec) return std::nullopt;
    auto size = std::filesystem::file_size(file, ec);
    if (ec) return std::nullopt;
    return FileStamp{static_cast<std::int64_t>(mtime.time_since_epoch().count()), size};
}

std::vector<std::filesystem::path> regular_files_in(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.is_regular_file(ec)) files.push_back(entry.path());
    }
    return files;
}

std::filesystem::path join_path(const std::filesystem::path& dir, std::string_view name) {
    return dir / std::filesystem::path(name);
}

std::filesystem::path normal_path(const std::filesystem::path& file) {
    return file.lexically_normal();
}

std::filesystem::path absolute_path(const std::filesystem::path& file) {
    return std::filesystem::absolute(file);
}

unsigned long process_id() {
#if defined(_WIN32)
    return static_cast<unsigned long>(_getpid());
#else
    return static_cast<unsigned long>(::getpid());
#endif
}

unsigned long user_id() {
#if defined(_WIN32)
    return 0;
#else
    return static_cast<unsigned long>(::getuid());
#endif
}

}
