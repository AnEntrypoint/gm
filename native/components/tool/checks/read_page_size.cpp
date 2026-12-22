#include "gm/tool.hpp"
#include "support.hpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace gm::tool {

namespace {

constexpr std::size_t kFileChars = 40000;
constexpr std::size_t kPageChars = 30000;

std::string page_size_text(std::size_t count) {
    std::string text;
    text.reserve(count);
    for (std::size_t i = 0; i < count; ++i) text += i % 80 == 79 ? '\n' : static_cast<char>('a' + i % 26);
    return text;
}

}

CheckResult check_read_page_size(const std::string& binary) {
    CheckResult result;
    const std::filesystem::path sandbox = support::fresh_sandbox("read-page-size");
    const std::filesystem::path workspace = sandbox / "ws";
    std::filesystem::create_directories(workspace);
    {
        std::ofstream out(workspace / "page-size.txt", std::ios::binary);
        out << page_size_text(kFileChars);
    }
    const std::string body =
        "const make = (n) => { let s = ''; for (let i = 0; i < n; i++) s += i % 80 === 79 ? '\\n' : String.fromCharCode(97 + (i % 26)); return s; }; "
        "const expected = make(40000); "
        "const whole = await gm.read_file({ path: 'page-size.txt' }); "
        "const page = await gm.read_file({ path: 'page-size.txt', unit: 'chars', offset: 0, limit: 30000 }); "
        "const wholeText = String(whole.output ?? ''); const pageText = String(page.output ?? ''); "
        "return { wholeLength: wholeText.length, wholeTruncated: whole.truncated === true, wholeMatches: wholeText === expected, "
        "pageLength: pageText.length, pageTruncated: page.truncated === true, pageMatches: pageText === expected.slice(0, 30000) };";
    json::Value answer;
    bool started = false;
    {
        Session session(binary, workspace, sandbox, 300000, true);
        if (!session.started()) {
            result.failures.push_back("gm serve did not start from " + binary);
        } else {
            started = true;
            support::start_session(session, "check-read-page-size");
            answer = output_value(tool_json(session, "run_code", json::Object{{"body", body}}));
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(sandbox, ec);
    if (!started) return result;
    const auto number_of = [&answer](const char* key) -> double {
        const json::Value* value = answer.find(key);
        return value != nullptr && value->is_number() ? value->as_number() : -1;
    };
    const auto flag_of = [&answer](const char* key) -> bool {
        const json::Value* value = answer.find(key);
        return value != nullptr && value->is_bool() && value->as_bool();
    };
    if (number_of("wholeLength") != static_cast<double>(kFileChars)) {
        result.failures.push_back("whole: gm.read_file({ path }) in run_code returned " + std::to_string(number_of("wholeLength")) + " characters, expected the whole " + std::to_string(kFileChars));
    }
    if (flag_of("wholeTruncated")) result.failures.push_back("whole: the whole-file read in run_code is marked truncated");
    if (!flag_of("wholeMatches")) result.failures.push_back("whole: the text returned does not equal the file");
    if (number_of("pageLength") != static_cast<double>(kPageChars)) {
        result.failures.push_back("page: gm.read_file({ path, unit: 'chars', offset: 0, limit: 30000 }) returned " + std::to_string(number_of("pageLength")) + " characters, expected " + std::to_string(kPageChars));
    }
    if (!flag_of("pageTruncated")) result.failures.push_back("page: the 30000-character page of a 40000-character file in run_code is not marked truncated, although 10000 characters remain");
    if (!flag_of("pageMatches")) result.failures.push_back("page: the page text does not equal the first 30000 characters of the file");
    result.summary = "read_file returns a 40000-character text file whole inside run_code with one call, and a unit chars page of 30000 characters at offset 0 returns 30000 characters";
    return result;
}

}
