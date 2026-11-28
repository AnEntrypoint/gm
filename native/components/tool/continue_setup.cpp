#include "gm/tool.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace gm::tool {
namespace {

namespace fs = std::filesystem;

struct Row {
    std::string id;
    std::string title;
    std::string status;
};

std::optional<std::string> read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string string_field(const json::Value& value) { return value.is_string() ? value.as_string() : std::string(); }

bool is_word(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; }

std::vector<Row> read_rows(const fs::path& dir) {
    std::vector<Row> rows;
    std::error_code ec;
    if (dir.empty() || !fs::exists(dir, ec)) return rows;
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.path().extension() == ".yml") files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    for (const auto& file : files) {
        Row row;
        std::istringstream lines(read_text(file).value_or(""));
        for (std::string line; std::getline(lines, line);) {
            const std::size_t colon = line.find(": ");
            if (colon == 0 || colon == std::string::npos || !std::all_of(line.begin(), line.begin() + static_cast<std::ptrdiff_t>(colon), is_word)) continue;
            auto parsed = json::parse(line.substr(colon + 2));
            if (!parsed) continue;
            const std::string key = line.substr(0, colon);
            if (key == "id") row.id = string_field(*parsed);
            else if (key == "title") row.title = string_field(*parsed);
            else if (key == "status") row.status = string_field(*parsed);
        }
        rows.push_back(std::move(row));
    }
    return rows;
}

void open_runs(const fs::path& dir, int depth, const std::string& repo, std::vector<std::string>& found) {
    std::error_code ec;
    if (!fs::exists(dir, ec) || depth > 3) return;
    std::vector<fs::path> children;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.is_directory(ec)) children.push_back(entry.path());
    }
    std::sort(children.begin(), children.end());
    for (const auto& path : children) {
        const fs::path log = path / "log.jsonl";
        if (fs::exists(log, ec)) {
            if (read_text(log).value_or("").find("\"kind\":\"end\"") == std::string::npos) found.push_back(path.string().substr(repo.size() + 1));
        } else {
            open_runs(path, depth + 1, repo, found);
        }
    }
}

std::string flag_of(const std::vector<std::string>& args, const std::string& name) {
    const auto at = std::find(args.begin(), args.end(), name);
    return at == args.end() || at + 1 == args.end() ? std::string() : *(at + 1);
}

std::string join(const std::vector<std::string>& parts, const std::string& separator) {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) out += (i > 0 ? separator : std::string()) + parts[i];
    return out;
}

std::vector<std::string> ids_of(const json::Value* list) {
    std::vector<std::string> ids;
    if (list != nullptr && list->is_array()) {
        for (const json::Value& id : list->as_array()) ids.push_back(string_field(id));
    }
    return ids;
}

}

int continue_setup_command(const std::filesystem::path& cwd, const std::vector<std::string>& args) {
    const std::string repo_flag = flag_of(args, "--repo");
    const std::string repo = repo_flag.empty() ? cwd.string() : repo_flag;
    const std::string extra = flag_of(args, "--extra");
    const std::string before_path = flag_of(args, "--before");
    const std::string pass_path = flag_of(args, "--pass");
    const fs::path repo_path(repo);

    const std::string head = git_output(repo_path, {"rev-parse", "--short", "HEAD"}).value_or("");
    const std::string ahead = git_output(repo_path, {"rev-list", "--count", "origin/main..main"}).value_or("0");
    const std::string status = git_output(repo_path, {"status", "--short"}).value_or("");
    const std::size_t changed = static_cast<std::size_t>(std::count(status.begin(), status.end(), '\n')) + (status.empty() || status.back() == '\n' ? 0 : 1);

    std::vector<Row> rows = read_rows(repo_path / "work" / "rows");
    for (Row& row : read_rows(extra)) rows.push_back(std::move(row));
    std::vector<Row> actionable;
    std::vector<Row> stray;
    for (const Row& row : rows) {
        if (row.status == "open") actionable.push_back(row);
        else if (row.status != "resolved") stray.push_back(row);
    }
    std::vector<std::string> runs;
    open_runs(repo_path / "runs", 0, repo, runs);

    std::vector<std::string> out;
    out.push_back("GM-CONTINUE SETUP (read-only)");
    out.push_back("HEAD " + head + "; " + ahead + " commit(s) ahead of origin; working tree: " + std::to_string(changed) + " changed");
    out.push_back("Batch plan: " + std::to_string(actionable.size()) + " open row(s), planned before any work starts.");
    for (const Row& row : actionable) out.push_back("  plan " + row.id + ": " + row.title);
    out.push_back("Open runs: " + std::to_string(runs.size()));
    if (!stray.empty()) {
        std::vector<std::string> described;
        for (const Row& row : stray) described.push_back(row.id + " is " + row.status);
        out.push_back("Row defect (reported): " + join(described, "; ") + ". A row is open until it is implemented, or deleted if it is a PRD.");
    }

    std::optional<json::Value> pass;
    if (!pass_path.empty()) {
        if (auto text = read_text(pass_path)) {
            if (auto parsed = json::parse(*text)) pass = std::move(*parsed);
        }
    }
    std::optional<std::vector<std::string>> before;
    if (!before_path.empty()) {
        if (auto text = read_text(before_path)) {
            if (auto parsed = json::parse(*text)) {
                before = ids_of(&*parsed);
                std::sort(before->begin(), before->end());
            }
        }
    }
    std::vector<std::string> resolved_now;
    for (const Row& row : rows) {
        if (row.status == "resolved") resolved_now.push_back(row.id);
    }
    std::sort(resolved_now.begin(), resolved_now.end());
    std::vector<std::string> closed;
    if (before) {
        for (const std::string& id : resolved_now) {
            if (!std::binary_search(before->begin(), before->end(), id)) closed.push_back(id);
        }
    }

    std::vector<std::string> attempted_ids = pass ? ids_of(pass->find("attempted")) : std::vector<std::string>();
    const std::set<std::string> attempted(attempted_ids.begin(), attempted_ids.end());
    std::vector<std::string> defects;
    std::vector<std::string> ended;
    if (pass) {
        const json::Value* outcomes = pass->find("outcomes");
        for (const Row& row : actionable) {
            if (attempted.count(row.id) == 0) {
                defects.push_back(row.id + " is actionable and was left unattempted");
                continue;
            }
            const json::Value* outcome = outcomes != nullptr ? outcomes->find(row.id) : nullptr;
            const json::Value* outcome_status = outcome != nullptr ? outcome->find("status") : nullptr;
            if (outcome_status == nullptr || string_field(*outcome_status) != "resolved") {
                defects.push_back(row.id + " was attempted and did not end resolved");
                continue;
            }
            ended.push_back(row.id);
        }
    }
    if (!defects.empty()) out.push_back("Pass defect (reported): " + join(defects, "; ") + ".");

    if (!pass) {
        out.push_back("Re-entry: no pass record yet. The batch is built first, then the witness pass runs once over all of it.");
    } else if (!before) {
        out.push_back("Re-entry: first pass; re-enter the gm skill while actionable rows remain.");
    } else if (!closed.empty()) {
        out.push_back("Re-entry: " + std::to_string(closed.size()) + " row(s) closed in the last pass (" + join(closed, ", ") + "); re-enter the gm skill while actionable rows remain.");
    } else if (!defects.empty()) {
        out.push_back("Re-entry: the last pass closed no row and has a defect, so this is not a stop.");
    } else {
        out.push_back("Re-entry: the last pass closed no row, and every actionable row ended resolved. Stop.");
        const json::Value* witness = pass->find("witnessPass");
        if (witness != nullptr && witness->is_bool() && witness->as_bool()) {
            out.push_back("HANDOFF");
            out.push_back("  HEAD " + head + "; open runs: " + std::to_string(runs.size()));
            for (const std::string& id : ended) out.push_back("  attempted this pass, resolved: " + id);
            for (const Row& row : stray) out.push_back("  defect, " + row.status + ": " + row.id + ": " + row.title);
        } else {
            out.push_back("Handoff withheld: the witness pass has not run. It prints only after the witness pass.");
        }
    }
    for (const std::string& line : out) std::printf("%s\n", line.c_str());
    return 0;
}

}
