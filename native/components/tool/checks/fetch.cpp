#include "gm/tool.hpp"
#include "support.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <system_error>
#include <thread>

namespace gm::tool {
namespace {

const std::string kBody = R"js(
const out = {};
out.plain = await gm.fetch({ url: 'data:text/plain,hello%20world' });
out.beforeHasSources = (await gm.list_dir({ path: '.' })).output.includes('sources');
out.archive = await gm.fetch({ url: 'data:text/plain,wiki%20source%20text', archive: true });
out.afterHasSources = (await gm.list_dir({ path: '.' })).output.includes('sources');
out.archiveBad = await gm.fetch({ url: 'data:text/plain,x', archive: 'yes' });
out.cut = await gm.fetch({ url: 'data:text/plain,abcdefghij', maxBytes: 4 });
out.match = await gm.fetch({ url: 'data:text/plain,a%0Ab%0Aa2', match: '^a' });
const large = await gm.fetch({ url: 'data:text/html,<script>' + 'a'.repeat(120000) + '</script><p>visible</p>' });
const long = await gm.fetch({ url: 'data:text/html,<!--' + 'b'.repeat(120000) + '--><p>after</p>' });
out.largehtml = large.ok && String(large.output).includes('visible') && long.ok && String(long.output).includes('after') ? 'kept' : 'failed';
out.base64 = await gm.fetch({ url: 'data:text/plain;base64,aGk=' });
out.invalid = await gm.fetch({ url: 'not a url' });
out.timeout = await gm.fetch({ url: 'data:text/plain,x', timeoutMs: 0 });
out.refused = await gm.fetch({ url: 'http://127.0.0.1:1/' });
return JSON.stringify(out);
)js";

const std::string kServerScript = R"js(
import { createServer } from 'node:https';
import { readFileSync, writeFileSync } from 'node:fs';
const [key, cert, portFile] = process.argv.slice(2);
const text = (res, body) => { res.writeHead(200, { 'content-type': 'text/plain' }); res.end(body); };
const bytes = (res, size) => { res.writeHead(200, { 'content-type': 'text/plain', 'content-length': size }); res.end(Buffer.alloc(size, 97)); };
const server = createServer({ key: readFileSync(key), cert: readFileSync(cert) }, (req, res) => {
    const path = new URL(req.url, 'https://127.0.0.1').pathname;
    const chain = /^\/chain\/(\d+)$/.exec(path);
    const loop = /^\/loop\/(\d+)$/.exec(path);
    if (chain) {
        const hop = Number(chain[1]);
        if (hop < 3) {
            res.writeHead(302, { location: '/chain/' + (hop + 1) });
            res.end();
            return;
        }
        text(res, 'landed after ' + hop);
        return;
    }
    if (loop) {
        res.writeHead(302, { location: '/loop/' + (Number(loop[1]) + 1) });
        res.end();
        return;
    }
    if (path === '/plain') return text(res, 'secure over https');
    if (path === '/edge') return bytes(res, 16777216);
    if (path === '/big') return bytes(res, 17825792);
    res.writeHead(404);
    res.end();
});
server.listen(0, '127.0.0.1', () => writeFileSync(portFile, String(server.address().port)));
)js";

std::string transport_body(const std::string& origin) {
    return "const origin = '" + origin + "';\n" + R"js(
const out = {};
out.https = await gm.fetch({ url: origin + '/plain' });
out.chain = await gm.fetch({ url: origin + '/chain/0' });
out.loop = await gm.fetch({ url: origin + '/loop/0' });
out.edge = await gm.fetch({ url: origin + '/edge', maxBytes: 16 });
out.big = await gm.fetch({ url: origin + '/big', maxBytes: 16 });
out.saved = await gm.fetch({ url: origin + '/big', saveTo: 'dl/big.bin' });
out.savedStat = await gm.stat_file({ path: 'dl/big.bin' });
out.unsaved = await gm.fetch({ url: origin + '/none', saveTo: 'dl/none.bin' });
out.mixed = await gm.fetch({ url: origin + '/plain', saveTo: 'dl/plain.txt', maxBytes: 4 });
out.file = await gm.fetch({ url: 'file:///etc/hostname' });
return JSON.stringify(out);
)js";
}

}

CheckResult check_fetch(const std::string& binary) {
    CheckResult result;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto sandbox = std::filesystem::temp_directory_path() / ("gm-fetch-" + std::to_string(stamp));
    const auto workspace = sandbox / "ws";
    std::filesystem::create_directories(workspace);
    std::string text;
    {
        Session session(binary, workspace, sandbox);
        if (!session.started()) result.failures.push_back("gm serve did not start from " + binary);
        if (session.started()) {
            initialize_session(session, "gm-tool");
            session.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
            session.rpc("tools/call", json::Object{{"name", "next_context"}, {"arguments", json::Object{}}});
            text = session.body(kBody);
        }
        session.stop();
    }
    auto expect = [&](bool condition, const std::string& what) {
        if (!condition) result.failures.push_back(what + ": " + text.substr(0, 400));
    };
    expect(contains(text, "200 11 bytes data:text/plain,hello%20world\\nhello world"), "a data URL was not returned as its text body");
    expect(contains(text, "body truncated to 4 bytes of 10 bytes"), "maxBytes did not cut the body with its marker");
    expect(contains(text, "a\\na2"), "match did not keep only the lines that match, in order");
    expect(contains(text, "\"largehtml\":\"kept\""), "large text/html data URLs did not convert their script block and long comment without crashing the worker");
    expect(contains(text, "base64 data URLs are not supported"), "a base64 data URL was not refused");
    expect(contains(text, "url is not a valid URL"), "an invalid url was not refused");
    expect(contains(text, "timeoutMs must be an integer from 1"), "timeoutMs 0 was not refused");
    expect(contains(text, "\"attempts\":4") && contains(text, "\"exhausted\":true"), "an unreachable host did not make 4 attempts (1 + 3 retries) and report exhaustion");
    expect(contains(text, "ECONNREFUSED"), "an unreachable host did not report ECONNREFUSED");
    expect(contains(text, "\"beforeHasSources\":false"), "a plain fetch wrote sources/ into the workspace");
    expect(contains(text, "\"afterHasSources\":true"), "a fetch with archive: true did not create sources/");
    expect(contains(text, "\"sourceNew\":true"), "an archived fetch did not report sourceNew");
    expect(contains(text, "archive must be a boolean"), "archive: yes was not refused as not a boolean");
    expect(std::filesystem::exists(workspace / "sources" / "index.jsonl"), "an archived fetch did not write sources/index.jsonl");
    std::error_code ignored;
    std::filesystem::remove_all(sandbox, ignored);
    result.summary = "data URLs return their text, cut and match, large text/html bodies convert without crashing the worker, base64 and bad input are refused, write sources/ only with archive: true, and an unreachable host retries 3 times then reports exhaustion";
    return result;
}

CheckResult check_fetch_transport(const std::string& binary) {
    CheckResult result;
#if defined(_WIN32)
    result.summary = "skipped (platform: the transport check needs openssl and node on PATH; it runs on linux and macOS)";
    return result;
#else
    const auto started = std::chrono::steady_clock::now();
    const auto sandbox = std::filesystem::temp_directory_path() / ("gm-fetch-transport-" + std::to_string(started.time_since_epoch().count()));
    const auto workspace = sandbox / "ws";
    const auto script = sandbox / "server.mjs";
    const auto key = sandbox / "key.pem";
    const auto cert = sandbox / "cert.pem";
    const auto port_file = sandbox / "port.txt";
    std::filesystem::create_directories(workspace);
    std::ofstream(script) << kServerScript;
    std::string text;
    std::string port;
    std::shared_ptr<proc::Child> server;
    const auto ca_key = sandbox / "ca.key";
    const auto ca_cert = sandbox / "ca.pem";
    const auto csr = sandbox / "leaf.csr";
    const auto ext = sandbox / "ext.cnf";
    std::ofstream(ext) << "subjectAltName=IP:127.0.0.1\nbasicConstraints=CA:FALSE\nkeyUsage=digitalSignature\nextendedKeyUsage=serverAuth\n";
    const auto ca_made = proc::run({"openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes", "-keyout", ca_key.string(), "-out", ca_cert.string(), "-days", "1", "-subj", "/CN=gm-fetch-test-ca", "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign"}, sandbox, {}, 60000);
    const auto leaf_csr = proc::run({"openssl", "req", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes", "-keyout", key.string(), "-out", csr.string(), "-subj", "/CN=127.0.0.1"}, sandbox, {}, 60000);
    const auto leaf_made = proc::run({"openssl", "x509", "-req", "-in", csr.string(), "-CA", ca_cert.string(), "-CAkey", ca_key.string(), "-CAcreateserial", "-days", "1", "-extfile", ext.string(), "-out", cert.string()}, sandbox, {}, 60000);
    if (!ca_made.started || ca_made.exit_code != 0 || !leaf_csr.started || leaf_csr.exit_code != 0 || !leaf_made.started || leaf_made.exit_code != 0) result.failures.push_back("openssl could not make the test certificate: " + ca_made.err.substr(0, 150) + leaf_csr.err.substr(0, 150) + leaf_made.err.substr(0, 150));
    if (result.failures.empty()) {
        if (auto spawned = proc::Child::spawn({"node", script.string(), key.string(), cert.string(), port_file.string()}, proc::SpawnOptions(sandbox))) server = *spawned;
    }
    const auto began = std::chrono::steady_clock::now();
    while (server && port.empty() && std::chrono::steady_clock::now() - began < std::chrono::seconds(10)) {
        std::ifstream in(port_file);
        in >> port;
        if (port.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (result.failures.empty() && port.empty()) result.failures.push_back("the local https server did not write its port: node with its https module is needed on PATH");
    if (!port.empty()) {
        Session session(binary, workspace, sandbox, 240000, true, {}, std::vector<std::pair<std::string, std::string>>{{"CURL_CA_BUNDLE", ca_cert.string()}});
        if (!session.started()) result.failures.push_back("gm serve did not start from " + binary);
        if (session.started()) {
            initialize_session(session, "gm-tool");
            session.rpc("resources/read", json::Object{{"uri", "skill://gm/SKILL.md"}});
            session.rpc("tools/call", json::Object{{"name", "next_context"}, {"arguments", json::Object{}}});
            text = session.body(transport_body("https://127.0.0.1:" + port));
        }
        session.stop();
    }
    if (server) server->kill();
    auto expect = [&](bool condition, const std::string& what) {
        if (!condition) result.failures.push_back(what + ": " + text.substr(0, 400));
    };
    expect(contains(text, "secure over https") && contains(text, "\"status\":200"), "an https URL was not fetched from the local https server with its certificate taken from CURL_CA_BUNDLE");
    expect(contains(text, "landed after 3") && contains(text, "\"redirects\":3"), "a three-hop redirect chain was not followed to its end with redirects reported as 3");
    expect(contains(text, "\"code\":\"ETOOMANYREDIRECTS\""), "a redirect loop longer than the 30-redirect limit was not refused with ETOOMANYREDIRECTS");
    expect(contains(text, "\"bytes\":16777216") && contains(text, "\"ok\":true"), "a body of exactly 16777216 bytes was not accepted");
    expect(contains(text, "\"code\":\"EFBIG\""), "a body of 17825792 bytes, over the 16 MiB cap, was not refused with EFBIG");
    expect(contains(text, "17825792 bytes, over the 16777216-byte cap") && contains(text, "saveTo"), "the EFBIG refusal did not give the body size, the cap and the way to get the file");
    std::error_code sized;
    expect(std::filesystem::file_size(workspace / "dl" / "big.bin", sized) == 17825792 && !sized && contains(text, "\"savedTo\""), "saveTo did not write the whole over-cap body to the file");
    expect(contains(text, "HTTP status 404: nothing was saved") && !std::filesystem::exists(workspace / "dl" / "none.bin") && !std::filesystem::exists(workspace / "dl" / "none.bin.gm-part"), "saveTo on a 404 left a file or did not say so");
    expect(contains(text, "takes no maxBytes"), "saveTo with maxBytes was not refused");
    expect(contains(text, "url must be an http, https or data URL"), "a file: URL was not refused as a scheme that is not fetched");
    std::error_code ignored;
    std::filesystem::remove_all(sandbox, ignored);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    result.summary = "over https with a local certificate a three-hop redirect chain is followed, a 31-hop loop is refused as ETOOMANYREDIRECTS, a 16777216-byte body is accepted, a 17825792-byte body is refused as EFBIG, and file: is refused (wall " + std::to_string(wall) + " s)";
    return result;
#endif
}

}
