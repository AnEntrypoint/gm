#pragma once

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "gm/verbs.hpp"

namespace gm::host {

class BrowserScope final : public VerbTable {
public:
    struct Page {
        std::string id;
        std::string url;
        std::string title;
        std::string context;
    };

    struct Snapshot {
        bool ok = false;
        std::string error;
        std::vector<Page> pages;
        std::vector<std::string> created;
        std::vector<std::string> owned;
    };

    struct Tally {
        bool known = false;
        std::vector<std::string> ids;
        std::string elsewhere;
        std::vector<std::string> all;
    };

    BrowserScope(VerbTable& inner, std::filesystem::path pages_file);

    std::vector<VerbInfo> list() const override;
    json::Value call_sibling(std::string_view sibling, std::string_view tool, const json::Value& args) override;
    json::Value call(std::string_view name, const json::Value& args) override;
    bool held() const { return used_; }

private:
    json::Value user_execute(const json::Value& args);
    json::Value browsers_call(const json::Value& args);
    json::Value browsers(const json::Value& args);
    json::Value close_machine(const json::Value& args);
    json::Value tabs();
    json::Value close_tab(const json::Value& args);
    json::Value close_run();
    Snapshot snapshot();
    Tally census();
    void record(const Snapshot& snap) const;
    std::filesystem::path claims_dir() const;
    std::string tab_scope() const;
    std::vector<std::string> recorded_pages() const;
    void write_recorded_pages(const std::vector<std::string>& ids) const;

    VerbTable& inner_;
    std::filesystem::path pages_file_;
    std::mutex mutex_;
    std::atomic<bool> used_ = false;
    std::optional<std::string> last_view_;
    std::size_t last_count_ = 0;
};

}
