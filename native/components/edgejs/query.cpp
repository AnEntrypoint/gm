#include "gm/query.hpp"

#include "engine.hpp"

namespace gm {

deoxidene::Result<std::string, std::string> run_query(std::string_view events_json_array, std::string_view js) {
    using Fail = deoxidene::Err<std::string>;
    engine::Session session;
    json::Value config;
    config.set("kind", std::string("query"));
    config.set("events", std::string(events_json_array));
    config.set("js", std::string(js));
    auto run = engine::execute(session, std::move(config), [](std::string_view name, std::string_view, bool& failed) -> std::string {
        failed = true;
        return "the host has no call " + std::string(name);
    });
    if (!run) return Fail(run.error());
    if (run->outcome != engine::Outcome::Fulfilled) return Fail(run->text.empty() ? "undefined" : run->text);
    auto parsed = json::parse(run->text);
    if (!parsed) return Fail(parsed.error());
    const json::Value* ok = parsed->find("ok");
    if (ok != nullptr && ok->as_bool()) return parsed->find("output")->as_string();
    const json::Value* error = parsed->find("error");
    return Fail(error != nullptr && error->is_string() ? error->as_string() : "undefined");
}

}
