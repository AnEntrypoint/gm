#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "gm/host/options.hpp"

namespace gm::host {

int run_install_command(const HostArgs& args);
int run_playwriter_cache(const HostArgs& args);
int run_uninstall_command(const HostArgs& args);
void prepend_playwriter_bin();
std::vector<std::string> with_pinned_playwriter(std::vector<std::string> argv);

}
