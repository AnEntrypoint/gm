#include "engine.hpp"

namespace gm::engine {
namespace {

constexpr std::string_view kRunner = R"JS('use strict';
const bridge = globalThis.__gm;
delete globalThis.__gm;
bridge.start();

const call = (name, args) => {
  const reply = bridge.call(name, args);
  if (reply.charCodeAt(0) === 49) throw new Error(reply.slice(1));
  return reply.slice(1);
};
const config = JSON.parse(call('config', ''));

let settled = false;
const exitCode = () => (typeof process.exitCode === 'number' ? process.exitCode : 0);
const done = (text) => {
  if (settled) return;
  settled = true;
  bridge.done(text, exitCode());
};
const fail = (text) => {
  if (settled) return;
  settled = true;
  bridge.fail(text, exitCode());
};

const isError = (value) => Object.prototype.toString.call(value) === '[object Error]';
const messageOf = (error) => (isError(error) ? error.message : String(error));
const describe = (error) => {
  const message = messageOf(error);
  if (!isError(error) || typeof error.stack !== 'string') return message;
  const line = error.stack.split('\n').map((text) => text.trim()).find((text) => text.length > 0);
  return line === undefined ? message : `${message}\n    ${line}`;
};

const show = (value) => {
  if (typeof value === 'string') return value;
  if (value !== null && typeof value === 'object') {
    try {
      return JSON.stringify(value) ?? String(value);
    } catch {
      return String(value);
    }
  }
  return String(value);
};
const write = (...args) => {
  call('console', args.map(show).join(' '));
};
globalThis.console = { log: write, info: write, debug: write, warn: write, error: write };
const { Writable } = require('node:stream');
for (const name of ['stdout', 'stderr']) {
  const stream = new Writable({ write(chunk, encoding, callback) { write(String(chunk)); callback(); } });
  Object.defineProperty(process, name, { value: stream, configurable: true });
}
process.exit = (code) => {
  if (code !== undefined) process.exitCode = code;
  fail('the body called process.exit');
};
process.on('uncaughtException', (error) => fail(describe(error)));
process.on('unhandledRejection', (error) => fail(describe(error)));

const jsonOf = (value) => {
  const text = JSON.stringify(value);
  return text === undefined ? 'null' : text;
};

const makeGm = () => {
  const gm = {};
  for (const verb of config.verbs) {
    gm[verb.name] = (args) => {
      let text = '{}';
      try {
        const encoded = JSON.stringify(args);
        if (encoded !== undefined && encoded !== 'null') text = encoded;
      } catch {
        text = '{}';
      }
      return Promise.resolve(JSON.parse(call('verb:' + verb.name, text)));
    };
  }
  gm.project = config.root;
  const shape = 'gm.verbs() takes { name: <verb name> } or { names: true }';
  const failed = (error) => ({ ok: false, error });
  const all = () => config.verbs.map((verb) => ({ ...verb }));
  gm.verbs = (options) => {
    if (options === undefined) return all();
    if (options === null || typeof options !== 'object' || Array.isArray(options)) return failed(shape);
    const keys = Object.keys(options);
    const unknown = keys.find((key) => key !== 'name' && key !== 'names');
    if (unknown !== undefined) return failed(`gm.verbs() does not take ${unknown}`);
    if (keys.includes('names') && options.names !== true) return failed('gm.verbs() takes { names: true }');
    if (keys.length === 0) return all();
    if (keys.length === 1 && options.names === true) return config.verbs.map((verb) => verb.name);
    if (keys.length === 1 && typeof options.name === 'string') {
      const found = config.verbs.find((verb) => verb.name === options.name);
      if (found === undefined) throw new Error(`unknown verb: ${options.name}`);
      return { ...found };
    }
    return failed(shape);
  };
  gm.try = async (fn) => {
    try {
      return await fn();
    } catch (err) {
      return { ok: false, error: err instanceof Error ? err.message : String(err) };
    }
  };
  return gm;
};

const runBody = async () => {
  const projectRequire = require('node:module').createRequire(config.root + '/gm-run-code.js');
  let body;
  try {
    if (config.module !== undefined) {
      const namespace = await import(require('node:url').pathToFileURL(config.module).href);
      body = namespace.default;
    } else {
      body = require('node:vm').runInThisContext('(async function body(gm, require, data) {\n' + config.body + '\n})', { filename: '<body>' });
    }
  } catch (error) {
    return { ok: false, text: 'LOAD:' + describe(error) };
  }
  const value = await body(makeGm(), projectRequire, config.data);
  try {
    return { ok: true, text: jsonOf(value) };
  } catch (error) {
    return { ok: false, text: 'JSON:' + messageOf(error) };
  }
};

const runQuery = () => {
  const cap = 20000;
  try {
    const events = JSON.parse(config.events);
    const js = config.js;
    if (typeof js === 'string' && js.startsWith('GM_FIELD_PAGE:')) {
      const spec = JSON.parse(js.slice(14));
      const event = events.find((e) => e.seq === spec.seq);
      if (!event) return { ok: true, text: JSON.stringify({ ok: false, error: 'no event at seq ' + spec.seq }) };
      const text = spec.field.split('.').reduce((v, k) => v && v[k], event);
      const value = typeof text === 'string' ? text : JSON.stringify(text ?? '');
      const offset = spec.offset || 0;
      const limit = spec.limit || 20000;
      const end = Math.min(offset + limit, value.length);
      return { ok: true, text: JSON.stringify({ ok: true, output: value.slice(offset, end), total: value.length, next: end < value.length ? end : null, truncated: end < value.length }) };
    }
    let filter;
    try {
      filter = new Function('events', `return (${js});`);
    } catch {
      filter = new Function('events', js);
    }
    const text = JSON.stringify(filter(events)) ?? 'undefined';
    const output = text.length <= cap ? text : `${text.slice(0, cap)} ...[cut at ${cap} chars, narrow the filter]`;
    return { ok: true, text: JSON.stringify({ ok: true, output }) };
  } catch (err) {
    return { ok: true, text: JSON.stringify({ ok: false, error: err.message }) };
  }
};

const runStringify = () => {
  try {
    let evaluate;
    try {
      evaluate = new Function(config.parameter, `return (${config.source});`);
    } catch {
      evaluate = new Function(config.parameter, config.source);
    }
    return { ok: true, text: JSON.stringify(evaluate(JSON.parse(config.argument))) ?? 'undefined' };
  } catch (error) {
    return { ok: false, text: messageOf(error) };
  }
};

const installHost = () => {
  const data = {
    workspace: config.workspace,
    runDir: config.runDir,
    deadlineCall: (budget, fn) => {
      const start = Date.now();
      const result = fn();
      if (Date.now() - start > budget) throw new Error('the bounded call passed its deadline');
      return result;
    },
  };
  let functions = null;
  const known = () => {
    if (functions === null) {
      functions = new Map();
      for (const name of config.hostNames) {
        if (!Object.hasOwn(data, name) && !functions.has(name)) {
          functions.set(name, (args) => {
            let text = '{}';
            if (args !== undefined) {
              const encoded = JSON.stringify(args);
              if (encoded !== undefined && encoded !== 'null') text = encoded;
            }
            return JSON.parse(call('host:' + name, text));
          });
        }
      }
    }
    return functions;
  };
  const has = (name) => typeof name === 'string' && (Object.hasOwn(data, name) || known().has(name));
  globalThis.host = new Proxy({}, {
    get(target, name) {
      if (typeof name !== 'string') return undefined;
      if (Object.hasOwn(data, name)) return data[name];
      return known().get(name);
    },
    has(target, name) {
      return has(name);
    },
    ownKeys() {
      return [...Object.keys(data), ...known().keys()];
    },
    getOwnPropertyDescriptor(target, name) {
      if (!has(name)) return undefined;
      const value = Object.hasOwn(data, name) ? data[name] : known().get(name);
      return { value, writable: false, enumerable: true, configurable: true };
    },
    set() {
      return false;
    },
    defineProperty() {
      return false;
    },
    deleteProperty() {
      return false;
    },
  });
};

const runLeaf = async () => {
  installHost();
  let verbs;
  try {
    const namespace = await import(require('node:url').pathToFileURL(config.file).href);
    verbs = namespace.verbs === undefined ? [] : namespace.verbs;
  } catch (error) {
    return { ok: false, text: messageOf(error) };
  }
  if (!Array.isArray(verbs)) return { ok: false, text: 'the leaf does not export a verbs array' };
  if (config.op === 'metadata') {
    const out = [];
    for (let index = 0; index < verbs.length; index += 1) {
      const verb = verbs[index];
      if (typeof verb?.name !== 'string' || verb.name === '') return { ok: false, text: 'verb ' + index + ' has no name' };
      out.push({ name: verb.name, description: typeof verb.description === 'string' ? verb.description : '', inputSchema: verb.inputSchema ?? {} });
    }
    return { ok: true, text: jsonOf(out) };
  }
  const verb = verbs.find((candidate) => candidate?.name === config.name);
  if (verb === undefined) return { ok: false, text: 'unknown verb: ' + config.name };
  if (typeof verb.call !== 'function') return { ok: false, text: 'verb ' + config.name + ' has no call function' };
  try {
    return { ok: true, text: jsonOf(await verb.call(JSON.parse(config.args))) };
  } catch (error) {
    return { ok: false, text: messageOf(error) };
  }
};

const kinds = { body: runBody, query: runQuery, stringify: runStringify, leaf: runLeaf };
Promise.resolve()
  .then(() => kinds[config.kind]())
  .then((result) => (result.ok ? done(result.text) : fail(result.text)), (error) => fail(describe(error)));
)JS";

}

std::string_view runner_source() { return kRunner; }

}
