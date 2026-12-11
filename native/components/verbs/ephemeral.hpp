#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "gm/json.hpp"
#include "core_internal.hpp"

namespace gm::core {

bool is_ephemeral_verb(std::string_view name);
json::Value ephemeral_call(std::string_view name, const json::Value& args, const std::filesystem::path& workspace, LockedLog& log);

}
