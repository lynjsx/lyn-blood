// One connection for many requests: which stay open and which don't, who gives a place to whom, and that nothing of one
// visitor reaches the next one on the same connection.   node tests/test_keep_alive.mjs
import fs from 'node:fs';
import net from 'node:net';
import path from 'node:path';
import { app, ask, check, done, run, same, serve, sleep } from './lib.mjs';

const home = text => `fn Index() -> Node { let n = state(0u64); return <p>${text}<button onClick={() => n += 1}>{n}</button></p> }\n`;
const files = {
  'database/migrations/001.sql': "CREATE TABLE notes (n INTEGER);\nCREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, role TEXT);\nINSERT INTO users VALUES (7, 'Ann', 'user');",
  'ui/pages/Index.lynb': home('home'),
  'ui/pages/Mine.lynb': 'fn Mine() -> Node {\n    Page.title("Of Ann")\n    Page.description("ann")\n    return <p>hers</p>\n}\n',
  // A page that ends while markup is drawn that the browser draws again
  'ui/pages/Half.lynb': `fn Few(v: u64) -> Node {
    let few: Vec<u64> = [7]
    return <i>{few[v + 5]}</i>
}
fn Half() -> Node {
    let n = state(0u64)
    return <main><button onClick={() => n += 1}>{n}</button><Few v={n} /></main>
}
`,
  'app/api.lynb': `@boot
fn rules() { Live.allow("news", "public") }

@route("GET", "/api/n") @public
fn n(n: str) -> str { n }
@route("POST", "/api/echo") @public
fn echo(x: str) -> str { x }
@route("POST", "/api/blind") @public
fn blind() -> str { "blind" }

/// Everything that belongs to one visitor, and a transaction that nobody ends
fn hers() {
    Auth.login(7)
    Session.set("tea", "Ann's")
    Page.status(201)
    Db.run("CREATE TEMP TABLE hers (n INTEGER)", ())
    Db.run("PRAGMA foreign_keys = OFF", ())
    Db.begin()
    Db.run("INSERT INTO notes (n) VALUES (1)", ())
}
@route("GET", "/api/ann") @public
fn ann() -> str { hers(); "Ann" }
@route("GET", "/api/throws") @public
fn throws() -> str fails { Refused } { hers(); fail Refused { text: "Ann is wrong" } }
@route("GET", "/api/crashes") @public
fn crashes(n: u64 = 9) -> u64 { hers(); let few: Vec<u64> = [1]; few[n] }
@route("GET", "/api/deep") @public
fn deep_one() -> u64 { hers(); deep(1) }
fn deep(n: u64) -> u64 { if n == 0 { 0 } else { deep(n + 1) + 1 } }
@route("GET", "/api/leaves") @public
fn leaves() { hers(); Page.redirect("/api/n?n=ann") }

struct Account { id: u64, name: str }
struct See { user: str, session: str, ip: str, notes: u64, temp: u64, keys: u64 }
@route("GET", "/api/see") @public
fn see() -> See {
    let u: Option<Account> = Auth.user()
    let user = match u { .Some(a) => a.name.clone(), .None => "" }
    let session = Session.get<str>("tea") ?? ""
    See {
        user, session, ip: Request.ip(),
        notes: Db.value<u64>("SELECT COUNT(*) FROM notes", ()) ?? 9,
        temp: Db.value<u64>("SELECT COUNT(*) FROM sqlite_temp_master", ()) ?? 9,
        keys: Db.value<u64>("PRAGMA foreign_keys", ()) ?? 9,
    }
}
@route("GET", "/api/marks") @public
fn marks(n: u64 = 9) -> u64 { Db.begin(); let few: Vec<u64> = [1]; few[n] }
@route("GET", "/api/keeps") @public
fn keeps() -> u64 { Db.begin(); Db.run("INSERT INTO notes (n) VALUES (2)", ()); Db.commit(); 0 }
@route("GET", "/api/kept") @public
fn kept() -> u64 { Db.value<u64>("SELECT COUNT(*) FROM notes WHERE n = 2", ()) ?? 9 }
@route("GET", "/api/slow") @public
fn slow() -> str {
    let _: Option<u64> = Db.value("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < ?) SELECT max(i) FROM n", 10000000)
    "slow"
}
@route("GET", "/api/status") @public
fn status(s: u32) { Page.status(s) }
@route("GET", "/api/tell") @public
fn tell() -> str { Live.send("news"); "told" }
`,
};

/** A visitor who sends one request after another over one connection */
class Visitor {
  constructor(port = s.port) {
    this.got = Buffer.alloc(0);
    this.closed = false;
    this.c = net.connect(port, '127.0.0.1');
    this.c.on('data', d => { this.got = Buffer.concat([this.got, d]); this.wake?.(); });
    this.c.on('error', () => {});
    this.c.on('close', () => { this.closed = true; this.wake?.(); });
  }
  send(text) { this.c.write(text); return this; }
  async until(f, ms) { for (const end = Date.now() + ms; !f() && !this.closed && Date.now() < end;) await new Promise(r => { this.wake = r; setTimeout(r, 20); }); return f(); }
  /** The next answer: {status, head, body, stays}, or null when the connection ended */
  async answer(noBody = false, ms = 20000) {
    if (!await this.until(() => this.got.indexOf('\r\n\r\n') >= 0, ms)) return null;
    const at = this.got.indexOf('\r\n\r\n') + 4, head = this.got.subarray(0, at).toString();
    const length = noBody ? 0 : Number(/\r\ncontent-length: (\d+)/i.exec(head)?.[1] || 0);
    if (!await this.until(() => this.got.length >= at + length, ms)) return null;
    const body = this.got.subarray(at, at + length).toString();
    this.got = this.got.subarray(at + length);
    return { status: Number(head.slice(9, 12)), head, body, stays: /\r\nConnection: keep-alive\r\nKeep-Alive: timeout=\d+\r\n/.test(head) };
  }
  ask(text) { return this.send(text).answer(text.startsWith('HEAD')); }
  async ended(ms = 8000) { await this.until(() => this.closed, ms); return this.closed; }
  end() { this.c.destroy(); }
}
const get = (url, more = '') => `GET ${url} HTTP/1.1\r\nHost: localhost\r\n${more}\r\n`;
const post = (url, body, more = '') => `POST ${url} HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nContent-Length: ${body.length}\r\n${more}\r\n${body}`;
const chunked = (body, more = '') => `POST /api/echo HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\n${more}\r\n${body}`;
const X = '{"x":"tea"}', PROD = { APP_ENV: 'production', APP_KEY: '0123456789'.repeat(4), TRUSTED_PROXIES: '127.0.0.1' };

const dir = app('keep-alive', files, { database: 'database/app.sqlite', auth: { table: 'users' }, sources: ['ui', 'app'] });
const made = await run(['migrate', dir]);
same(made.code, 0, 'its tables', made.out);
let s = await serve(dir, { env: PROD });

// --- One after another, and several at once ---
{
  const v = new Visitor();
  const said = [];
  for (let i = 0; i < 30; i++) said.push((await v.ask(get(`/api/n?n=${i}`)))?.body);
  same(said, Array.from({ length: 30 }, (_, i) => `"${i}"`), 'thirty requests over one connection, each with its own answer');
  const first = await v.ask(get('/'));
  check(first?.stays && first.head.includes('Keep-Alive: timeout=5') && first.body.includes('home'), 'a page says that the connection stays open for five seconds', first);
  same((await v.ask(post('/api/echo', X)))?.body, '"tea"', 'a body');
  same((await v.ask(post('/api/blind', JSON.stringify({ x: get('/api/ann') }))))?.body, '"blind"', 'a body that the app does not look at, with a request in it');
  same((await v.ask(chunked(`5\r\n${X.slice(0, 5)}\r\n6\r\n${X.slice(5)}\r\n0\r\n\r\n`)))?.body, '"tea"', 'a body in chunks');
  same([(await v.ask('HEAD / HTTP/1.1\r\nHost: localhost\r\n\r\n'))?.status, (await v.ask(get('/api/n?n=h')))?.body], [200, '"h"'], 'HEAD has no body, and the next answer comes right behind it');
  for (const st of [204, 304]) {
    const r = await v.ask(get(`/api/status?s=${st}`)), next = await v.ask(get('/api/n?n=x'));
    same([r?.status, /content-length/i.test(r?.head), r?.stays, next?.body], [st, false, true, '"x"'], `${st} has no body and no length`);
  }
  same([(await v.ask(get('/none')))?.status, (await v.ask(get('/_lyn/health')))?.body, (await v.ask(`\r\n${get('/api/n?n=e')}`))?.body], [404, '{"ok":true}', '"e"'], 'after a 404; and an empty line before a request');
  v.send(Array.from({ length: 20 }, (_, i) => get(`/api/n?n=${i}`)).join('') + post('/api/echo', X) + chunked(`b\r\n${X}\r\n0\r\n\r\n`) + get('/api/n?n=last'));
  const all = [];
  for (let i = 0; i < 23; i++) all.push((await v.answer())?.body);
  same(all, [...Array.from({ length: 20 }, (_, i) => `"${i}"`), '"tea"', '"tea"', '"last"'], 'requests that come at once are answered in their order');
  for (const c of get('/api/n?n=slowly')) { v.send(c); if (c === '\r') await sleep(5); }
  same((await v.answer())?.body, '"slowly"', 'a request that comes byte by byte');
  v.end();
}

// --- Who closes, and when ---
const alone = async (text, status, what, port) => {
  const v = new Visitor(port), r = await v.send(text + get('/api/n?n=second')).answer(text.startsWith('HEAD'));
  const ended = await v.ended();
  same([r?.status, r?.stays, /\r\nConnection: close\r\n/.test(r?.head), ended, v.got.length], [status, false, true, true, 0], what);
  v.end();
};
await alone(get('/', 'Connection: close\r\n'), 200, 'Connection: close is done');
await alone(get('/', 'Connection: keep-alive, Close\r\n'), 200, 'also in a list');
await alone('GET / HTTP/1.0\r\nHost: localhost\r\n\r\n', 200, 'HTTP/1.0 is closed');
await alone(chunked(`b;x=1\r\n${X}\r\n0\r\n\r\n`), 200, 'an extension of a chunk is answered, and closed');
await alone(chunked(`b\r\n${X}\r\n0\r\nX-More: 1\r\n\r\n`), 200, 'so are headers behind the body');
await alone(chunked(`b \r\n${X}\r\n0\r\n\r\n`), 200, 'and a blank behind a length');
await alone(post('/api/echo', X, 'Transfer-Encoding: chunked\r\n'), 400, 'two lengths are refused');
await alone(post('/api/echo', X, 'Content-Length: 11\r\n'), 400, 'the same one twice too');
await alone('GET / HTTP/1.1\nHost: localhost\r\n\r\n', 400, 'a line that ends in LF alone');
await alone('GET / HTTP/1.1\r\nHost: localhost\r\nX-A: 1\nX-B: 2\r\n\r\n', 400, 'a header that does');
await alone('GET / HTTP/1.1\r\nHost: localhost\r\nX-A: 1\r\n more\r\n\r\n', 400, 'a header that goes on in the next line');
await alone('GET  / HTTP/1.1\r\nHost: localhost\r\n\r\n', 400, 'two blanks in the request line');
await alone('get / HTTP/1.1\r\nHost: localhost\r\n\r\n', 400, 'a method in small letters');
await alone(chunked(`b\n${X}\r\n0\r\n\r\n`), 400, 'a chunk whose length ends in LF alone');
await alone(`POST /api/echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 9000000\r\n\r\n`, 413, 'a body that is too long');
await alone(`GET /${'x'.repeat(40000)} HTTP/1.1\r\nHost: localhost\r\n\r\n`, 431, 'a head that is');
{
  const old = new Visitor();
  same([(await old.ask('GET /api/n?n=1 HTTP/1.0\r\nConnection: keep-alive\r\n\r\n'))?.stays, (await old.ask('GET /api/n?n=2 HTTP/1.0\r\nConnection: Keep-Alive\r\n\r\n'))?.body], [true, '"2"'], 'HTTP/1.0 stays when it asks for it');
  old.end();
}
{ // a later request has the limits of the first
  const v = new Visitor();
  await v.ask(get('/'));
  same((await v.ask(`GET /${'x'.repeat(40000)} HTTP/1.1\r\nHost: localhost\r\n\r\n`))?.status, 431, 'the limit of a head counts for the second request too');
  const w = new Visitor();
  await w.ask(get('/'));
  same([(await w.ask('POST /api/echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 9000000\r\n\r\n'))?.status, await w.ended()], [413, true], 'and that of a body');
  v.end(); w.end();
}

// --- Two visitors behind one proxy ---
for (const url of ['/api/ann', '/api/throws', '/api/crashes', '/api/deep', '/api/leaves', '/mine', '/half']) {
  const v = new Visitor();
  const hers = await v.ask(get(url, 'X-Forwarded-For: 203.0.113.7\r\nX-Forwarded-Proto: https\r\nCookie: a=1\r\n'));
  check(url === '/mine' ? hers.body.includes('Of Ann') : url === '/half' ? hers.status === 500 : /\r\nSet-Cookie: /.test(hers.head), `${url} is hers`, hers);
  const next = await v.ask(get('/api/see', 'X-Forwarded-For: 203.0.113.8\r\n'));
  same([next.status, JSON.parse(next.body), /\r\n(set-cookie|location):/i.test(next.head)], [200, { user: '', session: '', ip: '203.0.113.8', notes: 0, temp: 0, keys: 1 }, false], `nothing of ${url} is in the next answer on its connection`);
  const home = await v.ask(get('/'));
  check(home.status === 200 && home.body.includes('data-pe-e=') && !/ann/i.test(home.head + home.body), `nor in a page`, home);
  v.end();
}

{ // transactions, after many requests that ended in the middle of one
  const v = new Visitor();
  for (let i = 0; i < 70; i++) await v.ask(get('/api/marks'));
  same([(await v.ask(get('/api/keeps')))?.body, (await v.ask(get('/api/kept')))?.body], ['0', '1'], 'a transaction commits after 70 that ended in a trap');
  v.end();
}

// --- Full: 256 have a place ---
{
  const all = Array.from({ length: 255 }, () => new Visitor());
  const first = await all[0].ask(get('/api/n?n=0'));
  await sleep(30);
  const stays = await Promise.all(all.slice(1).map(v => v.ask(get('/api/n?n=1')).then(r => r?.stays)));
  same([first?.stays, stays.every(Boolean)], [true, true], '255 connections stay open');
  await sleep(100);
  const last = new Visitor(), r = await last.ask(get('/api/n?n=2'));
  same([r?.body, r?.stays], ['"2"', false], 'who takes the last place gets an answer, and is closed');
  await last.ended();
  const more = [new Visitor()]; // it says nothing yet, and has the last place
  await sleep(100);
  for (let i = 0; i < 12; i++) { const v = new Visitor(); more.push(v); same((await v.ask(get('/api/n?n=new')))?.body, '"new"', 'a new visitor gets in while others only wait'); }
  check(all[0].closed && !all[254].closed, 'the one that has waited longest has gone, the last one is still here', all.map(v => +v.closed).join(''));
  same((await all[254].ask(get('/api/n?n=still')))?.body, '"still"', 'and is answered');
  [...all, ...more].forEach(v => v.end());
  await sleep(300);
  // busy ones keep their places: a slow request, and those who wait behind it
  const busy = Array.from({ length: 256 }, () => new Visitor().send(get('/api/slow', 'Connection: close\r\n')));
  await sleep(700);
  const v = new Visitor(), refused = await v.send(get('/')).answer(false, 3000);
  same([refused?.status, refused?.stays, /Retry-After/.test(refused?.head)], [503, false, true], 'with 256 busy ones the next visitor is told to come back');
  busy.forEach(b => b.end()); v.end();
}
await s.stop();

// --- Waiting has an end, live events, and a server that stops ---
s = await serve(dir, { env: { ...PROD, LYN_KEEP_ALIVE_SECONDS: '1' } });
{
  const v = new Visitor(), r = await v.ask(get('/')), from = Date.now();
  const ended = await v.ended(), took = Date.now() - from;
  check(r.head.includes('Keep-Alive: timeout=1\r\n') && ended && took > 1000 && took < 5000, 'LYN_KEEP_ALIVE_SECONDS=1: closed after one second and a little more', took);
  const w = new Visitor();
  await w.ask(get('/'));
  const stream = await w.send(get('/_lyn/live?channels=news&stream=1&since=0', 'Accept: text/event-stream\r\n')).answer();
  await ask(s, '/api/tell');
  same([stream?.status, stream?.stays, await w.until(() => w.got.includes('data:'), 5000)], [200, false, true], 'a stream of live events on a connection that was used before');
  const idle = new Visitor();
  await idle.ask(get('/_lyn/health'));
  const stopped = Date.now();
  s.process.kill('SIGTERM');
  const gone = await idle.ended(), after = Date.now() - stopped;
  check(gone && after < 900, 'told to stop, the server ends those that wait at once', after);
  await s.stop();
  check(Date.now() - stopped < 8000, 'and ends', Date.now() - stopped);
  [v, w, idle].forEach(x => x.end());
}
s = await serve(dir, { env: { ...PROD, LYN_KEEP_ALIVE_SECONDS: '0' } });
await alone(get('/'), 200, 'LYN_KEEP_ALIVE_SECONDS=0: closed after each answer');
await s.stop();
s = await serve(dir, { env: { ...PROD, LYN_KEEP_ALIVE_SECONDS: 'soon' } });
same([(await new Visitor().ask(get('/')))?.head.includes('timeout=5'), /LYN_KEEP_ALIVE_SECONDS is "soon"/.test(s.log)], [true, true], 'a mistake in it is said, and 5 counts');
{
  const v = new Visitor();
  await v.ask(get('/'));
  v.send(get('/api/slow'));
  await sleep(200);
  s.process.kill('SIGTERM');
  same([(await v.answer())?.body, await v.ended()], ['"slow"', true], 'told to stop during a request, it finishes that one and ends the connection');
}
await s.stop();

// --- A changed file, while a browser has its connection open ---
s = await serve(dir, { env: { APP_ENV: 'development' } });
{
  const v = new Visitor();
  await v.ask(get('/'));
  fs.writeFileSync(path.join(dir, 'ui/pages/Index.lynb'), home('changed'));
  let body = '', w;
  for (const end = Date.now() + 40000; !body.includes('changed') && Date.now() < end;) { w?.end(); w = new Visitor(); body = (await w.ask(get('/')))?.body || ''; await sleep(100); }
  same([body.includes('changed'), await v.ended(9000)], [true, true], 'the new code answers, and the old connection has ended');
  v.end(); w?.end();
}
await s.stop();
done('keep-alive');
