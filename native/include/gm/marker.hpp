#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace gm::marker {

inline constexpr std::string_view kCutMarker = "<<<gm-cut";
inline constexpr std::string_view kCutHere = "<<<gm-cut-here>>>";
inline constexpr std::size_t kInlineChars = 12000;

inline std::string cut_line(std::size_t omitted, const std::string& path) {
    return std::string(kCutMarker) + " omitted=" + std::to_string(omitted) + " outputPath=" + path + " full=true>>>";
}

inline std::string escape_content(std::string_view text) {
    constexpr std::string_view kOpen = "<<<gm-";
    std::string out;
    out.reserve(text.size());
    for (std::size_t at = 0; at < text.size();) {
        if (text.compare(at, kOpen.size(), kOpen) == 0) {
            out += "<<<gm\\-";
            at += kOpen.size();
        } else {
            out += text[at++];
        }
    }
    return out;
}

inline bool expect(std::string_view text, std::size_t& at, std::string_view part) {
    if (text.substr(at, part.size()) != part) return false;
    at += part.size();
    return true;
}

inline bool digits(std::string_view text, std::size_t& at) {
    const std::size_t begin = at;
    while (at < text.size() && text[at] >= '0' && text[at] <= '9') ++at;
    return at > begin;
}

inline std::optional<std::string> cut_path(std::string_view text) {
    for (std::size_t at = text.find(kCutMarker); at != std::string_view::npos; at = text.find(kCutMarker, at + 1)) {
        std::size_t cursor = at + kCutMarker.size();
        if (!expect(text, cursor, " omitted=") || !digits(text, cursor) || !expect(text, cursor, " outputPath=")) continue;
        const std::size_t end = text.find(" full=true>>>", cursor);
        const std::size_t newline = text.find('\n', cursor);
        if (end == std::string_view::npos || (newline != std::string_view::npos && newline < end)) continue;
        return std::string(text.substr(cursor, end - cursor));
    }
    return std::nullopt;
}

inline std::optional<std::string> write_refusal(std::string_view text, std::string_view verb) {
    if (const std::optional<std::string> path = cut_path(text)) {
        return std::string(verb) + " refused: the text holds a cut from a bounded reply, not file text; the whole text is at outputPath " + *path +
               ", so call the read with full: true and write that text";
    }
    return std::nullopt;
}

}
