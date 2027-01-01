// What the tests in this folder share: an app in build/tmp, a server on a free port, requests, and a page in jsdom.
import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

export const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
export const LYNB = process.env.LYNB || path.join(ROOT, 'bin/lynb');
export const sleep = ms => new Promise(r => setTimeout(r, ms));

/** What the tests write; every test file has a folder of its own there, so that two can run at once */
export const TMP = path.join(ROOT, 'build/tmp', path.basename(process.argv[1] || 'repl', '.mjs'));
fs.mkdirSync(TMP, { recursive: true });

export function freePort() {
  return new Promise((done, fail) => {
    const s = net.createServer();
    s.on('error', fail);
    s.listen(0, '127.0.0.1', () => { const { port } = s.address(); s.close(() => done(port)); });
  });
}

/** A port of its own for a test that needs a number before the server begins */
export const PORT = await freePort();

/** Writes an app into build/tmp/<test>/<name>: { 'ui/pages/index.lynb': '...' } */
export function app(name, files, config = {}) {
  const dir = path.join(TMP, name);
  fs.rmSync(dir, { recursive: true, force: true });
  for (const [file, text] of Object.entries({ 'lyn.json': JSON.stringify({ name, ...config }), ...files })) {
    fs.mkdirSync(path.dirname(path.join(dir, file)), { recursive: true });
    fs.writeFileSync(path.join(dir, file), text);
  }
  return dir;
}

/** A copy of an example with an empty database */
export function example(name) {
  const dir = path.join(TMP, `demo-${name}`);
  fs.rmSync(dir, { recursive: true, force: true });
  fs.cpSync(path.join(ROOT, 'examples', name), dir, { recursive: true, filter: f => !/\/(data|storage|dist|\.lyn-cache)$/.test(f) });
  return dir;
}

// A test that stops half-way leaves no server behind
const running = new Set();
process.on('exit', () => running.forEach(p => p.kill('SIGKILL')));
for (const sig of ['SIGINT', 'SIGTERM', 'SIGHUP']) process.on(sig, () => process.exit(1));

const clean = env => {
  const e = { ...process.env, ...env };
  if (!env || !('APP_ENV' in env)) for (const k of ['APP_ENV', 'APP_KEY', 'APP_DEBUG', 'DATABASE_PATH']) if (!env || !(k in env)) delete e[k];
  return e;
};

export function run(args, options = {}) {
  return new Promise(done => {
    const p = spawn(options.bin || LYNB, args, { cwd: options.cwd || ROOT, env: clean(options.env), stdio: ['ignore', 'pipe', 'pipe'] });
    running.add(p);
    let out = '';
    const late = setTimeout(() => { out += '\n(stopped: too slow)'; p.kill('SIGKILL'); }, options.timeout || 180000);
    p.stdout.on('data', d => { out += d; });
    p.stderr.on('data', d => { out += d; });
    p.on('error', e => { out += e.message; });
    p.on('close', code => { clearTimeout(late); running.delete(p); done({ code, out }); });
  });
}

export async function serve(dir, options = {}) {
  const port = options.port || await freePort();
  const args = options.bin && !options.bin.endsWith('lynb') ? ['--port', String(port), ...(options.args || [])] : [options.command || 'serve', dir, '--port', String(port), ...(options.args || [])];
  const command = [options.bin || options.lynb || LYNB, ...args]; // files: how many may be open, as a shell says it
  const p = options.files ? spawn('/bin/sh', ['-c', `ulimit -S -n ${options.files}; exec "$@"`, 'sh', ...command], { cwd: options.cwd || ROOT, env: clean(options.env) })
    : spawn(command[0], command.slice(1), { cwd: options.cwd || ROOT, env: clean(options.env) });
  running.add(p);
  const s = { port, dir, base: `http://127.0.0.1:${port}`, log: '', process: p, ended: null };
  p.stdout.on('data', d => { s.log += d; });
  p.stderr.on('data', d => { s.log += d; });
  const closed = new Promise(r => p.on('close', (code, sig) => { s.ended = code ?? sig; running.delete(p); r(); }));
  s.stop = async () => {
    if (s.ended === null) p.kill('SIGTERM');
    const late = setTimeout(() => p.kill('SIGKILL'), 5000);
    await closed;
    clearTimeout(late);
  };
  for (const since = Date.now(); Date.now() - since < 180000;) {
    if (s.ended !== null) throw new Error(`the server of ${dir} ended with ${s.ended}:\n${s.log}`);
    try { await ask(s, '/_lyn/health'); return s; } catch { /* not yet */ }
    await sleep(50);
  }
  await s.stop();
  throw new Error(`the server of ${dir} doesn't answer:\n${s.log}`);
}

/** GitHub as a test says it: a program named curl, in front of the real one, gives the answers of tell({ url: [status, text, after how many ms] });
 *  every other URL is a 404, and status 0 is no answer. env is for the server */
export function hub(name) {
  const bin = path.join(TMP, `${name}-bin`), answers = `${bin}.json`;
  const tell = world => fs.writeFileSync(answers, JSON.stringify(world));
  fs.mkdirSync(bin, { recursive: true });
  tell({});
  fs.writeFileSync(path.join(bin, 'package.json'), '{}'); // (node takes the program for a CommonJS one)
  fs.writeFileSync(path.join(bin, 'curl'), `#!${process.execPath}
const url = process.argv[process.argv.length - 1], world = JSON.parse(require('fs').readFileSync(${JSON.stringify(answers)}));
const [status, text, ms = 0] = world[url] ?? [404, '{"message":"Not Found"}'];
if (status === 0 || process.argv[2] !== '-q') process.exit(7); // (without -q curl would read ~/.curlrc)
setTimeout(() => process.stdout.write(text + '\\n' + status), ms);
`, { mode: 0o755 });
  return { tell, env: { PATH: `${bin}:${process.env.PATH}` } };
}

/** What is wrong with the scripts of a page, or '' (as node --check says it) */
export function scripts(html) {
  const all = [...html.matchAll(/<script(?![^>]*(?:src=|application\/json))[^>]*>([^]*?)<\/script>/g)].map(m => m[1]);
  if (!all.length) return 'there is no script';
  for (const text of all) try { new vm.Script(text); } catch (e) { return String(e.stack).slice(0, 600); }
  return '';
}

/** A request with any header, also Host, which fetch() doesn't let through */
export function ask(s, url, { method = 'GET', headers = {}, body, cookie = '', from = '127.0.0.1' } = {}) {
  return new Promise((done, fail) => {
    if (body !== undefined && !Object.keys(headers).some(k => /^(content-length|transfer-encoding)$/i.test(k))) headers = { ...headers, 'Content-Length': Buffer.byteLength(body) };
    if (cookie) headers = { ...headers, Cookie: cookie };
    const r = http.request({ host: from, port: s.port, path: url, method, headers, agent: false, timeout: 30000 }, res => {
      if (/event-stream/.test(res.headers['content-type'])) { done({ status: res.statusCode, headers: res.headers, text: '', cookie: '' }); r.destroy(); return; } // it wouldn't end
      const parts = [];
      res.on('data', d => parts.push(d));
      res.on('error', fail);
      res.on('end', () => {
        const text = Buffer.concat(parts).toString();
        let json; try { json = JSON.parse(text); } catch { /* not JSON */ }
        done({ status: res.statusCode, headers: res.headers, text, json, cookie: (res.headers['set-cookie'] || []).map(c => c.split(';')[0]).join('; ') });
      });
    });
    r.on('error', fail);
    r.on('timeout', () => r.destroy(new Error('no answer within 30 s')));
    r.end(body);
  });
}

/** Bytes as they are; what comes back until the server closes, or after ms */
export function raw(s, bytes, ms = 5000) {
  return new Promise(done => {
    const parts = [];
    const c = net.connect(s.port, '127.0.0.1', () => c.write(bytes));
    const end = closed => { clearTimeout(late); c.destroy(); done({ closed, text: Buffer.concat(parts).toString('latin1') }); };
    const late = setTimeout(() => end(false), ms);
    c.on('data', d => parts.push(d));
    c.on('error', () => end(true));
    c.on('close', () => end(true));
  });
}

export const rpc = (s, fn, args = [], { cookie = '', headers = {} } = {}) => ask(s, '/_lyn/rpc', {
  method: 'POST', body: JSON.stringify({ fn, args }), cookie, headers: { 'Content-Type': 'application/json', 'X-Lyn-Rpc': '1', ...headers },
});

/** EventSource, which jsdom hasn't: it connects again as a browser does, while its page is open */
const streams = (s, open, w) => class {
  constructor(at) { this.at = at; this.readyState = 0; open.add(w); this.connect(); }
  connect() {
    let rest = '';
    this.asked = http.get(s.base + this.at, { agent: false }, r => r.setEncoding('utf8').on('error', () => {}).on('data', d => {
      const lines = (rest + d).split('\n');
      rest = lines.pop();
      for (const line of lines) if (line.startsWith('data: ') && this.readyState < 2) this.onmessage?.({ data: line.slice(6) });
    })).on('error', () => {}).on('close', () => { if (this.readyState < 2 && open.has(w)) setTimeout(() => this.connect(), 300); });
  }
  addEventListener() {}
  close() { this.readyState = 2; this.asked.destroy(); }
};

/** Opens a page of the server in jsdom, which has no layout but a browser's rules for HTML, events and scripts */
export async function open(s, url, { jar = {}, wait = true, events = false } = {}) { // events: with the server's own events, for hot reloading
  const { JSDOM, VirtualConsole } = await import('jsdom');
  const errors = [], calls = [], open = new Set();
  let busy = 0;
  const cookies = () => Object.entries(jar).map(([k, v]) => `${k}=${v}`).join('; ');
  const keep = res => { for (const c of res.headers['set-cookie'] || []) { const [k, ...v] = c.split(';')[0].split('='); jar[k] = v.join('='); } };
  const get = async (u, options = {}) => { const r = await ask(s, u, { ...options, cookie: cookies() }); keep(r); return r; };
  const res = await get(url);
  const say = new VirtualConsole();
  say.on('jsdomError', e => { if (!/Not implemented/.test(e.message)) errors.push(String(e.detail?.stack || e.detail || e)); });
  say.on('error', (...a) => errors.push(a.map(x => x?.stack || String(x)).join(' ')));
  // jsdom loads no scripts by their address: they stand in the page, at the same places
  let html = res.text;
  for (const [tag, src, rest] of html.matchAll(/<script[^>]* src="(\/[^"]*)"([^>]*)><\/script>/g)) {
    const r = await get(src);
    if (r.status !== 200) errors.push(`${src}: ${r.status}`);
    html = html.replace(tag, () => `<script data-at="${src}"${rest}>${r.text.replace(/<\/script/gi, '<\\/script')}</script>`);
  }
  const { window } = new JSDOM(html, {
    url: s.base + url, runScripts: 'dangerously', pretendToBeVisual: true, virtualConsole: say,
    beforeParse(w) {
      w.TextEncoder = TextEncoder; w.TextDecoder = TextDecoder;
      w.matchMedia = () => ({ matches: false, addEventListener() {}, removeEventListener() {} });
      w.scrollTo = () => {};
      w.structuredClone = structuredClone;
      w.EventSource = class { static all = []; constructor(at) { this.at = at; w.EventSource.all.push(this); } addEventListener() {} close() {} }; // a test says what comes
      if (events) w.EventSource = streams(s, open, w);
      const begin = w.XMLHttpRequest.prototype.open; // (jsdom's own, with the cookies that fetch has)
      w.XMLHttpRequest.prototype.open = function (...a) { for (const [k, v] of Object.entries(jar)) w.document.cookie = `${k}=${v}; path=/`; return begin.apply(this, a); };
      w.fetch = async (u, options = {}) => {
        busy++;
        try {
          const to = new URL(String(u), s.base + url);
          if (to.origin !== s.base) { // another server: no cookies, and no Origin of ours to check
            const r = await fetch(to, { method: options.method, headers: options.headers, body: options.body, signal: AbortSignal.timeout(20000) });
            const said = await r.text();
            return { status: r.status, ok: r.ok, redirected: false, url: to.href, headers: r.headers, text: async () => said, json: async () => JSON.parse(said) };
          }
          const headers = Object.fromEntries(options.headers instanceof w.Headers ? options.headers : Object.entries(options.headers || {}));
          const seen = { url: to.pathname + to.search, method: options.method || 'GET', body: options.body };
          calls.push(seen);
          const r = await get(to.pathname + to.search, { method: options.method || 'GET', headers: { Origin: s.base, ...headers }, body: options.body });
          seen.status = r.status;
          return { status: r.status, ok: r.status >= 200 && r.status < 300, redirected: false, url: to.href, headers: { get: k => r.headers[k.toLowerCase()] ?? null }, text: async () => r.text, json: async () => JSON.parse(r.text) };
        } finally { busy--; }
      };
      w.addEventListener('unhandledrejection', e => errors.push(String(e.reason?.stack || e.reason)));
    },
  });
  // (they have run; nav.js looks for what the page has already by its address)
  window.document.querySelectorAll('script[data-at]').forEach(e => { e.setAttribute('src', e.getAttribute('data-at')); e.removeAttribute('data-at'); });
  const failed = e => errors.push(String(e?.stack || e));
  process.setMaxListeners(0);
  process.on('unhandledRejection', failed);
  const document = window.document;
  open.add(window);
  const p = {
    window, document, errors, calls, jar, status: res.status, html: res.text, headers: res.headers,
    find: q => document.querySelector(q),
    all: q => [...document.querySelectorAll(q)],
    text: q => { const e = document.querySelector(q); if (!e) throw new Error(`not on the page: ${q}`); return e.textContent; },
    async idle(ms = 0) { if (ms) await sleep(ms); for (let quiet = 0; quiet < 4; quiet = busy ? 0 : quiet + 1) await sleep(1); },
    async click(q) { const e = typeof q === 'string' ? document.querySelector(q) : q; if (!e) throw new Error(`not on the page: ${q}`); e.click(); await p.idle(); },
    async type(q, value) {
      const e = typeof q === 'string' ? document.querySelector(q) : q;
      if (!e) throw new Error(`not on the page: ${q}`);
      e.value = value;
      e.dispatchEvent(new window.Event('input', { bubbles: true }));
      e.dispatchEvent(new window.Event('change', { bubbles: true }));
      await p.idle();
    },
    /** An event that nobody prevents is a mistake here: the browser would send the form itself, and load another page */
    async submit(q) { if (document.querySelector(q).dispatchEvent(new window.Event('submit', { bubbles: true, cancelable: true }))) errors.push(`the browser sends the form ${q} too`); await p.idle(); },
    async until(f, what) { for (const since = Date.now(); Date.now() - since < 10000;) { if (f()) return; await sleep(5); } throw new Error(`never came true: ${what || f}`); },
    /** Markup without the marks by which the browser finds its places, and with what is in the fields */
    bare(e) {
      const c = e.cloneNode(true);
      const live = [...e.querySelectorAll('input, option, textarea')];
      [...c.querySelectorAll('input, option, textarea')].forEach((x, i) => {
        if (x.localName === 'textarea') { x.textContent = live[i].value; return; }
        const on = x.localName === 'option' ? 'selected' : 'checked';
        if (x.localName === 'option' || /^(checkbox|radio)$/.test(x.type)) x.toggleAttribute(on, live[i][on]);
        else { x.removeAttribute('value'); if (live[i].value !== '') x.setAttribute('value', live[i].value); }
      });
      c.querySelectorAll('script, template').forEach(x => x.remove());
      return c.innerHTML.replace(/<!--.*?-->/gs, '').replace(/ data-(pe|lyn-k)[a-z-]*(="[^"]*")?/g, '');
    },
    close() { process.off('unhandledRejection', failed); open.delete(window); window.close(); },
  };
  if (wait) await p.idle();
  return p;
}

let passed = 0;
const failures = [];
export function check(ok, what, detail = '') {
  if (ok) { passed++; return true; }
  failures.push(what);
  console.log(`  FAIL ${what}${detail === '' ? '' : `\n       ${typeof detail === 'string' ? detail : JSON.stringify(detail)}`}`);
  return false;
}
export const same = (got, want, what) => check(JSON.stringify(got) === JSON.stringify(want), what, `got  ${JSON.stringify(got)}\n       want ${JSON.stringify(want)}`);
/** Has the value this shape? 'string', 'number', 'boolean', 'object' (also a list), 'any'; [x]: a list of x with at least one in it; {k: x}: an object with at least these */
export function shape(value, want, what) {
  const wrong = [];
  const look = (v, w, at) => {
    if (w === 'any') { if (v === undefined) wrong.push(`${at} is missing`); return; }
    if (typeof w === 'string') { if (typeof v !== w || v === null) wrong.push(`${at} is ${v === null ? 'null' : typeof v}, not ${w}`); return; }
    if (Array.isArray(w)) { if (!Array.isArray(v) || !v.length) wrong.push(`${at} is no list with something in it`); else v.forEach((x, i) => look(x, w[0], `${at}[${i}]`)); return; }
    if (typeof v !== 'object' || v === null || Array.isArray(v)) { wrong.push(`${at} is no object`); return; }
    for (const k of Object.keys(w)) look(v[k], w[k], `${at}.${k}`);
  };
  look(value, want, what);
  return check(!wrong.length, `the shape of ${what}`, wrong.slice(0, 8).join('; '));
}
export function done(title) {
  console.log(`${title}: ${passed} passed, ${failures.length} failed`);
  process.exitCode = failures.length ? 1 : 0;
  setTimeout(() => process.exit(), 1000).unref(); // a page that a failed test left open doesn't keep the process
}

/** An authority of its own and a certificate for names, as files: {ca, key, cert}. Made with the program openssl. */
export function certificates(dir, names = ['DNS:localhost', 'IP:127.0.0.1']) {
  fs.mkdirSync(dir, { recursive: true });
  const at = f => path.join(dir, f), ssl = (...a) => { const r = spawnSync('openssl', a, { encoding: 'utf8' }); if (r.status) throw new Error(r.stderr); };
  fs.writeFileSync(at('ext'), `basicConstraints=CA:FALSE\nsubjectAltName=${names.join(',')}\nextendedKeyUsage=serverAuth\n`);
  fs.writeFileSync(at('cnf'), '[req]\ndistinguished_name=dn\nx509_extensions=v3\nprompt=no\n[dn]\nCN=Lyn test authority\n[v3]\nbasicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\nsubjectKeyIdentifier=hash\n');
  ssl('req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '2', '-config', at('cnf'), '-keyout', at('ca.key'), '-out', at('ca.pem'));
  ssl('req', '-new', '-newkey', 'rsa:2048', '-nodes', '-subj', '/CN=lyn-test', '-config', at('cnf'), '-keyout', at('key.pem'), '-out', at('csr'));
  ssl('x509', '-req', '-in', at('csr'), '-CA', at('ca.pem'), '-CAkey', at('ca.key'), '-CAcreateserial', '-days', '2', '-extfile', at('ext'), '-out', at('cert.pem'));
  return { ca: at('ca.pem'), key: at('key.pem'), cert: at('cert.pem') };
}
