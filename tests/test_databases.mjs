// PostgreSQL and MySQL or MariaDB as the database of an app, with everything of Lyn that has tables. What needs no server runs
// always, on SQLite; the rest needs a server:
//   LYN_TEST_PGSQL=postgres://user:password@127.0.0.1:5432/postgres  LYN_TEST_MYSQL=mysql://user:password@127.0.0.1:3306/mysql
// Each run makes databases whose names begin with lyn_blood_ there, and drops them at the end.
import fs from 'node:fs';
import path from 'node:path';
import { TMP, app, ask, open, check, same, serve, run, sleep, freePort, done } from './lib.mjs';

const at = (url, change) => { const u = new URL(url); change(u); return u.href; };

// ---------------- The app: every kind of value, transactions, and a door for the tests ----------------

const files = {
  'app/values.lynb': `struct Num { u: u64, i: i64, small: i16, f: f64, yes: bool }
struct Text { t: str, n: Option<str>, o: Option<i64> }
struct File { id: u64, name: str, data: Vec<u8>, more: Option<Vec<u8>> }
struct Day { day: str, at: str, clock: str, price: str }

@public
fn num(u: u64, i: i64, small: i16, f: f64, yes: bool) -> Option<Num> {
    Db.run("DELETE FROM nums", ())
    Db.run("INSERT INTO nums (u, i, small, f, yes) VALUES (?, ?, ?, ?, ?)", (u, i, small, f, yes))
    Db.first("SELECT * FROM nums WHERE i = ? AND small = ? AND yes = ?", (i, small, yes))
}
@public
fn all_nums() -> Vec<Num> { Db.all("SELECT * FROM nums", ()) }
@public
fn text(t: str, n: Option<str>, o: Option<i64>) -> Vec<Text> {
    Db.run("DELETE FROM texts", ())
    Db.run("INSERT INTO texts (t, n, o) VALUES (?, ?, ?)", (t, n, o))
    Db.all("SELECT t, n, o FROM texts WHERE t = ?", t)
}
@public
fn large(many: u64) -> str {
    let t = ""
    for i in 0..many { t.push("žluťoučký \\"$i\\"\\n") }
    Db.run("DELETE FROM texts", ())
    Db.run("INSERT INTO texts (t) VALUES (?)", t.clone())
    let back = Db.value<str>("SELECT t FROM texts", ()) ?? ""
    if back == t { back } else { "another one" }
}
@public
fn nul() -> str {
    let r = Db.run("INSERT INTO texts (t) VALUES (?)", "a\\0b") catch { lyn.DbError { text } => return "refused" }
    let back = Db.value<str>("SELECT t FROM texts WHERE t = ?", "a\\0b") ?? "nothing"
    "\${r.changes} \${back.len()}"
}
/// What is wrong with the bytes that came back, or ""
@public
fn bytes(many: u64) -> str {
    let data: Vec<u8> = Vec.filled(many, 0)
    for i in 0..many { data[i] = ((i * 7 + i / 256) % 256).to_u8() }
    let none: Option<Vec<u8>> = .None
    let some: Option<Vec<u8>> = .Some(data.clone())
    let id = Db.run("INSERT INTO files (name, data, more) VALUES (?, ?, ?)", ("many", data.clone(), none)).id
    Db.run("INSERT INTO files (name, data, more) VALUES (?, ?, ?)", ("none", Vec.filled(0, 0u8), some))
    let back: Option<File> = Db.first("SELECT id, name, data, more FROM files WHERE id = ?", id)
    let f = back ?? return "no row"
    if f.data.len() != many { return "\${f.data.len()} bytes came back" }
    for i in 0..many { if f.data[i] != data[i] { return "byte $i is \${f.data[i]}" } }
    if f.more.is_some() { return "a NULL isn't one" }
    let more: Option<Vec<u8>> = Db.value("SELECT more FROM files WHERE name = ? ORDER BY id DESC", "none")
    if (more ?? []).len() != many { return "the optional ones" }
    let empty: Option<Vec<u8>> = Db.value("SELECT data FROM files WHERE name = ? ORDER BY id DESC", "none")
    if (empty ?? [1]).len() != 0 { return "no bytes at all" }
    let found = Db.value<u64>("SELECT count(*) FROM files WHERE data = ?", data) ?? 0
    if found == 0 { return "not found by its bytes" }
    ""
}
@public
fn day(day: str, at: str, clock: str, price: str) -> Option<Day> {
    Db.run("DELETE FROM days", ())
    Db.run("INSERT INTO days (day, at, clock, price) VALUES (?, ?, ?, ?)", (day, at, clock, price))
    Db.first("SELECT * FROM days WHERE day = ? AND at = ?", (day, at))
}
@public
fn price() -> f64 { Db.value<f64>("SELECT price FROM days", ()) ?? 0.0 }
@public
fn year() -> i32 {
    let day = Db.value<str>("SELECT day FROM days", ()) ?? ""
    let d = std.time.parse_date(day) catch { _ => return 0 }
    d.year
}
`,
  'app/teas.lynb': `struct Tea { id: u64, name: str, stock: i64, note: Option<str> }

@public
fn teas() -> Vec<Tea> { Db.all("SELECT id, name, stock, note FROM teas ORDER BY id", ()) }
@public
fn part(most: u64, skip: u64, more: i64) -> Vec<str> { Db.all("SELECT name FROM teas WHERE stock + ? >= ? ORDER BY id LIMIT ? OFFSET ?", (more, 1, most, skip)) }
@public
fn plus(a: i64, b: f64) -> str { let x = Db.value<i64>("SELECT 2 + ?", a) ?? 0; let y = Db.value<f64>("SELECT 0.5 + ?", b) ?? 0.0; "$x $y" }
@public
fn names() -> Vec<str> { Db.all("SELECT name FROM teas ORDER BY id", ()) }
@public
fn add(name: str) -> i64 fails { Refused } {
    let r = Db.run("INSERT INTO teas (name) VALUES (?)", name) catch { _ => fail Refused { text: "There is a $name already", status: 409 } }
    if r.changes != 1 { fail Refused { text: "\${r.changes} rows" } }
    r.id
}
@public
fn ids() -> Vec<i64> {
    Db.begin()
    let a = Db.run("INSERT INTO teas (name) VALUES (?), (?)", ("two-a", "two-b"))
    let b = Db.run("UPDATE teas SET stock = stock WHERE name LIKE 'two-%'", ())
    let c = Db.run("DELETE FROM teas WHERE name LIKE 'two-%'", ())
    let d = Db.run("INSERT INTO plain (k) VALUES (?)", 5)
    Db.commit()
    [a.changes.to_i64(), if a.id > 0 { 1 } else { 0 }, b.changes.to_i64(), b.id, c.changes.to_i64(), d.changes.to_i64()]
}
/// Stops half-way: 1 a trap, 2 a failure for the visitor, 3 a return, 4 a statement that the database doesn't take, 5 none of them
@public
fn half(how: u64, name: str) -> str fails { Refused } {
    Db.begin()
    Db.run("INSERT INTO teas (name) VALUES (?)", name)
    let l: Vec<u64> = [1, 2]
    if how == 1 { return "\${l[how + 1]}" }
    if how == 2 { fail Refused { text: "no more" } }
    if how == 3 { return "left open" }
    if how == 4 { Db.run("INSERT INTO nowhere (x) VALUES (?)", "secret value") }
    Db.commit()
    "kept"
}
@public
fn caught(name: str) -> str {
    Db.begin()
    Db.run("INSERT INTO teas (name) VALUES (?)", name)
    Db.run("INSERT INTO nowhere (x) VALUES (1)", ()) catch { _ => lyn.Ran { changes: 0, id: 0 } }
    Db.commit() catch { lyn.DbError { text } => { Db.rollback() catch { _ => {} }; return "not kept: $text" } }
    "kept"
}
/// What may fail stands in a transaction of its own inside
@public
fn guarded(name: str) -> bool {
    Db.begin()
    Db.run("INSERT INTO teas (name) VALUES (?)", name)
    Db.begin()
    let fine = (try Db.run("INSERT INTO nowhere (x) VALUES (1)", ())).is_ok()
    if fine { Db.commit() } else { Db.rollback() }
    Db.commit()
    let there = Db.value<u64>("SELECT count(*) FROM teas WHERE name = ?", name) ?? 0
    Db.run("DELETE FROM teas WHERE name = ?", name)
    !fine && there == 1
}
@public
fn joined() -> Option<str> { Db.value("SELECT \\"name\\" || ': ' || 'it''s' FROM teas WHERE name = ?", "Mint") }
@public
fn sum() -> bool { let n: Option<f64> = Db.value("SELECT sum(stock) FROM teas WHERE id < 0", ()); let none: Option<str> = Db.value("SELECT name FROM teas WHERE id < 0", ()); n.is_none() && none.is_none() }
@public
fn inside(outer: bool, inner: bool) -> Vec<str> {
    Db.begin()
    Db.run("INSERT INTO teas (name) VALUES ('outer')", ())
    Db.begin()
    Db.run("INSERT INTO teas (name) VALUES ('inner')", ())
    if inner { Db.commit() } else { Db.rollback() }
    if outer { Db.commit() } else { Db.rollback() }
    let l = names()
    Db.run("DELETE FROM teas WHERE name IN ('outer', 'inner')", ())
    l
}
/// Two rows, one after the other: two that begin at different ends wait for each other
@public
fn cross(first: str, then: str, goes_on: bool) -> str {
    Db.begin()
    Db.run("UPDATE teas SET stock = stock + 1 WHERE name = ?", first)
    std.sys.Clock.sleep(std.time.millis(700))
    if !goes_on { Db.run("UPDATE teas SET stock = stock + 1 WHERE name = ?", then); Db.commit(); return "both" }
    let failed = (try Db.run("UPDATE teas SET stock = stock + 1 WHERE name = ?", then)).is_err()
    let _ = try Db.run("INSERT INTO plain (k) VALUES (99)", ())
    Db.commit() catch { _ => { Db.rollback() catch { _ => {} }; return "nothing" } }
    if failed { "one" } else { "both" }
}
@public
fn sell(name: str) -> bool { Db.run("UPDATE teas SET stock = stock - 1 WHERE name = ? AND stock > 0", name).changes == 1 }
@public
fn wrong() -> u64 { Db.value<u64>("SELECT count(*) FROM nowhere WHERE x = ?", "secret value") ?? 0 }
/// Any statement, for the tests
@public
fn sql(text: str) -> str {
    let r = Db.run(text, ()) catch { lyn.DbError { text } => return "error: $text" }
    "\${r.changes}"
}
@public
fn ask(text: str) -> Option<str> { let v: Option<Option<str>> = Db.value(text, ()) catch { lyn.DbError { text } => return .Some("error: $text") }; v ?? .None }
@public
fn both(first: str, then: str) -> Option<str> { Db.run(first, ()); ask(then) }
`,
  'app/office.lynb': `struct Count { tea: str }
struct Account { id: u64, email: str, role: str }

@boot
fn office() {
    Auth.permission("teas.edit", "Teas", "Edit teas")
    Auth.role("editor", "teas.edit")
    Live.allow("teas", "public")
    let first = Env.get("ON_START")
    if first != "" { Db.run(first, ()) }
}
@job("count")
fn count(c: Count) { Db.run("UPDATE teas SET stock = stock + 1 WHERE name = ?", c.tea) }
@job("broken")
fn broken(c: Count) {
    Db.begin()
    Db.run("UPDATE teas SET stock = 1000 WHERE name = ?", c.tea)
    let l: Vec<u64> = []
    Log.write("\${l[0]}")
}
@public
fn jobs(tea: str, many: u64) { for _ in 0..many { Queue.add("count", app.Count { tea: tea.clone() }) } }
@public
fn bad_job(tea: str) { Queue.add("broken", app.Count { tea }) }
@public
fn sign_up(email: str) -> u64 {
    let id = Db.run("INSERT INTO users (email, password, role) VALUES (?, ?, 'editor')", (email, Auth.hash("correct horse"))).id.to_u64()
    Auth.login(id)
    Session.set("seen", 3u64)
    id
}
@public
fn me() -> str { let a: Option<Account> = Auth.user(); match a { .Some(u) => "\${u.email} \${Session.get<u64>("seen") ?? 0}", .None => "nobody" } }
@permission("teas.edit")
fn edit() -> bool { true }
@permission("teas.burn")
fn burn() -> bool { true }
`,
  'ui/pages/Index.lynb': `fn Index() -> Node {
    let list = live("teas", app.names())
    let name = state("")
    return (
        <main>
            <input value={name} onInput={(e) => name = e.target.value} />
            <button onClick={() => { app.add(name); tell() }}>add</button>
            <ul>{for n in list { <li key={n}>{n}</li> }}</ul>
        </main>
    )
}
fn tell() { Live.send("teas") }
`,
  'database/migrations/001_start.sql': `-- INTEGER PRIMARY KEY AUTOINCREMENT is an id that counts up by itself, on each of the three
CREATE TABLE teas (id INTEGER PRIMARY KEY AUTOINCREMENT, name VARCHAR(190) NOT NULL UNIQUE, stock BIGINT NOT NULL DEFAULT 0, note TEXT);
CREATE TABLE users (
    id integer  primary key
        autoincrement,
    email VARCHAR(190) NOT NULL UNIQUE, password TEXT NOT NULL, role VARCHAR(40) NOT NULL DEFAULT 'user', note VARCHAR(100) NOT NULL DEFAULT 'INTEGER PRIMARY KEY AUTOINCREMENT'
);
CREATE TABLE plain (k INTEGER);
-- down
DROP TABLE plain;
DROP TABLE users;
DROP TABLE teas;
`,
};
// Each function gets an address, and is called with its parameters by their names
const takes = {};
for (const f of Object.keys(files)) files[f] = files[f].replace(/^(@public|@permission\(.*\))\nfn (\w+)\((.*?)\)/gm, (all, guard, name, list) => {
  takes[name] = list.split(', ').filter(Boolean).map(p => p.split(':')[0]);
  return `@route("POST", "/api/${name}")\n${all}`;
});
const post = (s, fn, args = [], cookie = '') => ask(s, `/api/${fn}`, { method: 'POST', cookie, headers: { 'Content-Type': 'application/json', Origin: s.base }, body: JSON.stringify(Object.fromEntries(takes[fn].map((n, i) => [n, args[i]]))) });
/** What a function gives, or { status, text } when it didn't go well */
const caller = s => async (fn, ...args) => { const r = await post(s, fn, args); return r.status === 200 ? r.json : { status: r.status, text: r.text }; };

const config = { auth: { table: 'users' }, sources: ['ui', 'app'] };
const types = {
  sqlite: { u: 'TEXT', f: 'REAL', yes: 'INTEGER', text: 'TEXT', bytes: 'BLOB', day: 'TEXT', at: 'TEXT', clock: 'TEXT', price: 'TEXT' },
  pgsql: { u: 'NUMERIC(20)', f: 'DOUBLE PRECISION', yes: 'BOOLEAN', text: 'TEXT', bytes: 'BYTEA', day: 'DATE', at: 'TIMESTAMP', clock: 'TIME', price: 'NUMERIC(12,2)' },
  mysql: { u: 'BIGINT UNSIGNED', f: 'DOUBLE', yes: 'BOOLEAN', text: 'LONGTEXT', bytes: 'LONGBLOB', day: 'DATE', at: 'DATETIME', clock: 'TIME', price: 'DECIMAL(12,2)' },
};
const tables = t => `CREATE TABLE nums (u ${t.u}, i BIGINT, small SMALLINT, f ${t.f}, yes ${t.yes});
CREATE TABLE texts (t ${t.text}, n ${t.text}, o BIGINT);
CREATE TABLE files (id INTEGER PRIMARY KEY AUTOINCREMENT, name VARCHAR(100), data ${t.bytes}, more ${t.bytes});
CREATE TABLE days (day ${t.day}, at ${t.at}, clock ${t.clock}, price ${t.price});
-- down
DROP TABLE nums; DROP TABLE texts; DROP TABLE files; DROP TABLE days;
`;
const make = (name, kind) => app(name, { ...files, 'database/migrations/002_values.sql': tables(types[kind]) }, kind === 'sqlite' ? { ...config, database: 'database/app.sqlite' } : config);

// ---------------- What holds on each of them ----------------

async function values(s, kind, ok, is) {
  const call = caller(s);
  const num = async (u, i, small, f, yes, what) => is(await call('num', u, i, small, f, yes), { u, i, small, f, yes }, what);
  await num(7, -7, -5, 0.1, true, 'numbers and a yes, there and back');
  await num('18446744073709551615', '-9223372036854775808', -32768, 1.7976931348623157e308, false, 'the largest and the smallest');
  await num('9223372036854775808', '9223372036854775807', 32767, 5e-324, true, 'one more than an i64 takes');
  await num(0, 0, 0, 0, false, 'zeros');
  await num(9007199254740991, -9007199254740991, 1, 123456789.123456789, true, 'the last ones that a page has as numbers');
  is((await call('all_nums')).length, 1, 'rows, also without values in the statement');
  const text = async (t, n, o, what) => is(await call('text', t, n, o), [{ t, n, o }], what);
  for (const t of ["'; DROP TABLE teas; --", 'a\\', "\\'", '\\\\n', '"q" `b`', '\u{1F600} \u{1D4B3} 日本語 العربية', '?', '$1 $$ $x$', ':name', '%_', 'line\nline\r\n\ttab', ' spaces ', '\u0001\u001f\u007f']) await text(t, t, 1, `the text ${JSON.stringify(t)}`);
  await text('', '', 0, 'an empty text and 0');
  await text('x', null, null, 'NULL is .None');
  await text('ž'.repeat(150000), null, null, 'a long one');
  const large = await call('large', 100000);
  is([large.length > 1500000, large.slice(-18)], [true, 'žluťoučký "99999"\n'], 'a text of more than 2 MB, there and back, and out to who asks');
  is(await call('nul'), kind === 'pgsql' ? 'refused' : '1 3', kind === 'pgsql' ? 'PostgreSQL has no NUL in a text: refused, not cut off' : 'a NUL in a text');
  for (const n of [256, 3, 0, 1, 70000]) is(await call('bytes', n), '', `${n} bytes, there and back`);
  is(await call('day', '2026-12-25', '2026-12-25 07:08:09', '23:59:58', '1234567.80'), { day: '2026-12-25', at: '2026-12-25 07:08:09', clock: '23:59:58', price: '1234567.80' }, 'a date, a time, and money to the cent');
  is(await call('price'), 1234567.8, 'which is a number, too, for whom wants it');
  is(await call('year'), 2026, 'std.time reads the date');
}

async function changes(s, kind, ok, is) {
  const call = caller(s);
  const a = await call('add', 'Mint'), b = await call('add', 'Assam');
  ok(a > 0 && b > a, 'the id of a new row', [a, b]);
  is((await call('add', 'Mint')).status, 409, 'a second one of the name: the app says what it says');
  is((await call('teas')).map(t => [t.id, t.name, t.stock, t.note]), [[a, 'Mint', 0, null], [b, 'Assam', 0, null]], 'rows as structs');
  is([await call('part', 1, 1, 1), await call('part', 9, 0, 0), await call('plus', -5, 0.25)], [['Assam'], [], '-3 0.75'], 'values that are computed with, and for LIMIT');
  is(await call('ids'), [2, 1, 2, 0, 2, 1], 'how many rows changed; an id only where a row was added');
  is(await call('names'), ['Mint', 'Assam'], 'nothing of it stays');
  for (const [how, status] of [[1, 500], [2, 422], [3, 200], [4, 500]]) {
    const r = await post(s, 'half', [how, `Half ${how}`]);
    is(r.status, status, `a call that stops half-way (${how})`);
    is(await call('names'), ['Mint', 'Assam'], `what it had written is undone (${how})`);
  }
  is(await call('half', 5, 'Whole'), 'kept', 'and one that goes through is kept');
  is(await call('names'), ['Mint', 'Assam', 'Whole'], 'with its row');
  ok(!s.log.includes('secret value'), 'no value of a statement in the log', s.log);
  ok(s.log.includes('nowhere'), 'but what was wrong', s.log);
  const caught = await call('caught', 'Caught'), there = (await call('names')).includes('Caught');
  if (kind === 'pgsql') ok(caught.startsWith('not kept') && !there, 'PostgreSQL ends a transaction in which something failed, and the commit says so', [caught, there]);
  else ok(caught === 'kept' && there, 'a failure inside that the app catches', [caught, there]);
  await call('sql', "DELETE FROM teas WHERE name IN ('Caught', 'Whole')");
  is(await call('guarded', 'Guarded'), true, 'what may fail has a transaction of its own inside');
  is([await call('joined'), await call('sum')], ["Mint: it's", true], 'names and texts in quotes; a sum of nothing is .None');
  is(await call('inside', true, true), ['Mint', 'Assam', 'outer', 'inner'], 'a transaction inside of another');
  is(await call('inside', true, false), ['Mint', 'Assam', 'outer'], 'only the one inside is undone');
  is(await call('inside', false, true), ['Mint', 'Assam'], 'or both');
  await call('sql', "UPDATE teas SET stock = 20 WHERE name = 'Mint'");
  const sold = await Promise.all(Array.from({ length: 60 }, () => call('sell', 'Mint')));
  is([sold.filter(x => x === true).length, sold.filter(x => x === false).length], [20, 40], 'sixty want one of twenty at once');
  const many = await Promise.all(Array.from({ length: 40 }, (_, i) => i % 2 ? call('half', 1, `At once ${i}`) : call('add', `At once ${i}`)));
  is([many.filter(x => x > 0).length, many.filter(x => x.status === 500).length, (await call('names')).filter(n => n.startsWith('At once')).length], [20, 20, 20], 'traps between the others, all at once: each keeps or loses its own');
  await call('sql', "DELETE FROM teas WHERE name LIKE 'At once%'");
  return call;
}

async function office(s, dir, env, ok, is) {
  const call = async (fn, args = [], cookie = '') => { const r = await post(s, fn, args, cookie); return r.status === 200 ? r.json : r.status; };
  const up = await post(s, 'sign_up', ['ann@example.com']);
  is(up.status, 200, 'an account'); 
  is(await call('me', [], up.cookie), 'ann@example.com 3', 'its session');
  is([await call('edit', [], up.cookie), await call('burn', [], up.cookie), await call('edit')], [true, 403, 401], 'and what its role may do');
  await call('sql', ["UPDATE teas SET stock = 0"]);
  await call('jobs', ['Assam', 30]);
  const workers = await Promise.all([1, 2].map(() => run(['queue:work', dir, '--once'], { env })));
  ok(workers.every(w => w.code === 0 && !w.out.includes('SQL')), 'two workers beside the server', workers.map(w => w.out).join('\n'));
  const open_jobs = "SELECT COUNT(*) FROM lyn_jobs WHERE status NOT IN ('completed', 'dead')", stock = "SELECT stock FROM teas WHERE name = 'Assam'";
  const one = async q => Number(await call('ask', [q.replace('SELECT COUNT(*)', 'SELECT CAST(COUNT(*) AS CHAR(20))').replace('SELECT stock', 'SELECT CAST(stock AS CHAR(20))')]));
  for (let i = 0; i < 100 && await one(open_jobs) > 0; i++) await sleep(100);
  is(await one(stock), 30, 'every job ran once');
  await call('bad_job', ['Assam']);
  for (let i = 0; i < 100 && !s.log.includes('broken'); i++) await sleep(100);
  ok(s.log.includes('broken'), 'a job with a trap', s.log.slice(-600));
  is(await one(stock), 30, 'leaves nothing behind');
  return { call, one, cookie: up.cookie };
}

{ // SQLite, which needs no server
  const dir = make('sqlite', 'sqlite'), m = await run(['migrate', dir]);
  same(m.code, 0, 'SQLite: migrate', m.out);
  const s = await serve(dir), ok = (c, what, more) => check(c, `SQLite: ${what}`, more), is = (a, b, what) => same(a, b, `SQLite: ${what}`, s.log.slice(-800));
  await values(s, 'sqlite', ok, is);
  await changes(s, 'sqlite', ok, is);
  await office(s, dir, {}, ok, is);
  await s.stop();
}

// ---------------- A server ----------------

async function against(kind, base) {
  const mysql = kind === 'mysql', is_called = mysql ? 'MySQL' : 'PostgreSQL', name = `lyn_blood_${mysql ? 'my' : 'pg'}_${process.pid}`;
  const logs = [], ok = (c, what, more) => check(c, `${is_called}: ${what}`, more), is = (a, b, what) => same(a, b, `${is_called}: ${what}`, logs.map(s => s.log.slice(-800)).join('\n'));
  const start = async (...args) => { const s = await serve(...args); logs.push(s); return s; };
  // The databases are made and dropped by an app that is on the one of the address
  const keeper = await start(app(`${kind}-keeper`, { 'app/sql.lynb': files['app/teas.lynb'], 'ui/pages/Index.lynb': 'fn Index() -> Node { <p>keeper</p> }\n' }, { sources: ['ui', 'app'] }), { env: { DATABASE_URL: base } });
  const root = async text => String(await caller(keeper)('sql', text)), look = async text => caller(keeper)('ask', text);
  const made = [], database = async n => { const said = await root(`CREATE DATABASE ${n}`); made.push(n); ok(!said.startsWith('error'), `the database ${n.slice(0, 12)}...`, said); return at(base, u => { u.pathname = `/${n}`; }); };
  const drop = n => root(mysql ? `DROP DATABASE IF EXISTS ${n}` : `DROP DATABASE IF EXISTS ${n} WITH (FORCE)`);
  const text_of = q => mysql ? `SELECT CAST((${q}) AS CHAR(100))` : `SELECT CAST((${q}) AS VARCHAR(100))`;
  let s, two;
  try {
    const [first, again] = mysql ? ['SET SESSION wait_timeout = 1234', 'SELECT CAST(@@SESSION.wait_timeout AS CHAR(9))'] : ['SET application_name = \'1234\'', 'SHOW application_name'];
    const url = await database(name), dir = make(kind, kind);
    const env = { DATABASE_URL: url, ON_START: first, APP_ENV: 'local', LYN_ADMIN_EMAIL: 'boss@example.com', LYN_ADMIN_PASSWORD: 'let me in please' };

    // Migrations
    ok((await run(['migrate:status', dir], { env })).out.includes('pending'), 'migrate:status before the first one');
    const m = await run(['migrate', dir], { env });
    ok(m.code === 0 && !m.out.includes('[lyn]'), 'migrate', m.out);
    const back = await run(['migrate:rollback', dir], { env });
    ok(back.code === 0 && back.out.includes('001_start.sql'), 'migrate:rollback', back.out);
    is((await run(['migrate', dir], { env })).code, 0, 'and again');

    s = await start(dir, { env });
    ok(!/SQL|error/i.test(s.log), 'the server starts without a word', s.log);
    await values(s, kind, ok, is);
    const call = await changes(s, kind, ok, is);
    is(await call('ask', text_of("SELECT COUNT(*) FROM users WHERE note LIKE 'INT%'")), '0', 'no account yet');
    const { one, cookie } = await office(s, dir, env, ok, is);
    is(await call('ask', 'SELECT note FROM users'), 'INTEGER PRIMARY KEY AUTOINCREMENT', 'a text in a migration stays as it is');
    is(await call('ask', text_of('SELECT COUNT(*) FROM lyn_sessions WHERE user_id IN (SELECT CAST(id AS CHAR(20)) FROM users)').replace('AS CHAR(20)', mysql ? 'AS CHAR(20)' : 'AS VARCHAR(20)')), '1', 'the session is a row there');

    // Lyn Studio and Lyn Admin
    const studio = async (u, body) => ask(s, `/_lyn/studio/api/${u}`, body ? { method: 'POST', body: JSON.stringify(body), headers: { 'Content-Type': 'application/json', Origin: s.base, 'X-Lyn-Studio': '1' } } : {});
    const list = (await studio('db/tables')).json, teas = list?.tables?.find(t => t.name === 'teas');
    ok(list?.driver === kind && teas?.rows === 2 && teas.columns[0].pk && !teas.columns[1].nullable && teas.columns.find(c => c.name === 'note').nullable, 'the tables in Studio', JSON.stringify(list).slice(0, 600));
    is((await studio('db/rows?table=teas&perPage=1&page=2')).json?.items.map(t => t.name), ['Assam'], 'the rows of one');
    is((await studio('db/rows?table=lyn_sessions')).status, 403, 'but not the sessions');
    is((await studio('db/query', { sql: 'SELECT name FROM teas ORDER BY id' })).json?.rows, [{ name: 'Mint' }, { name: 'Assam' }], 'a query');
    is((await studio('db/query', { sql: 'UPDATE teas SET stock = 1' })).status, 403, 'one that writes, without being allowed to');
    ok((await studio('migrations')).text.includes('001_start') && (await studio('queue')).status === 200, 'migrations and jobs');
    const door = { 'Content-Type': 'application/json', Origin: s.base, 'X-Lyn-Admin': '1' };
    const inside = await ask(s, '/_lyn/admin/api/login', { method: 'POST', headers: door, body: JSON.stringify({ email: 'boss@example.com', password: env.LYN_ADMIN_PASSWORD }) });
    const admin = async (u, body, method = 'POST') => (await ask(s, `/_lyn/admin/api/${u}`, { method, headers: { ...door, Cookie: inside.cookie }, body: body && JSON.stringify(body) })).json;
    const role = await admin('rbac/roles', { name: 'Tea Tester', permissions: ['teas.edit'] });
    ok(role?.ok && role.role.id > 0, 'a role made in Lyn Admin', JSON.stringify(role));
    is((await admin('rbac/groups', { name: 'Kitchen', roleIds: [role?.role?.id], memberIds: ['9'] }))?.group?.roleIds, [role?.role?.id], 'and a group with it');
    ok((await admin('rbac/roles', { id: role?.role?.id }, 'DELETE'))?.deleted, 'which goes again');

    // A page that lives, with a second server beside
    await s.stop();
    const live = { ...env, LIVE_STORE: 'database' };
    [s, two] = await Promise.all([start(dir, { env: live }), start(dir, { env: live })]);
    const here = await open(s, '/'), there = await open(two, '/');
    await here.type('input', 'Oolong');
    await here.click('button');
    for (let i = 0; i < 100 && !there.text('ul').includes('Oolong'); i++) await sleep(100);
    ok(there.text('ul').includes('Oolong'), 'a page of the other server follows', there.text('ul') + two.log);
    here.close(); there.close();
    is((await post(s, 'me', [], cookie)).json, 'ann@example.com 3', 'who was signed in still is, after a new start');
    // Two that wait for each other: the server ends one of them, and nothing of that one is kept
    for (const goes_on of [false, true]) {
      await post(s, 'sql', ["UPDATE teas SET stock = 0"]);
      const both = await Promise.all([post(s, 'cross', ['Mint', 'Assam', goes_on]), post(two, 'cross', ['Assam', 'Mint', goes_on])]), said = both.map(r => r.status === 200 ? r.json : r.status).sort();
      is(said, goes_on ? ['both', 'nothing'] : [500, 'both'], `a deadlock${goes_on ? ' that the app catches' : ''}: one gets through`);
      is((await post(s, 'teas')).json.filter(t => t.name !== 'Oolong').map(t => t.stock), [1, 1], 'and only what that one wrote is there');
    }
    is(await caller(s)('ask', text_of('SELECT COUNT(*) FROM plain WHERE k = 99')), '1', 'what comes after the failure isn\u2019t kept either');
    await two.stop();
    two = null;

    // What a request leaves on the connection is gone for the next one
    const c = caller(s);
    if (mysql) {
      is(await c('both', "SET @kept_by_me = 'x'", 'SELECT @kept_by_me'), 'x', 'a variable of a request');
      is(await c('ask', 'SELECT @kept_by_me'), null, 'is gone in the next');
      await c('sql', "SET SESSION sql_mode = ''");
      ok(String(await c('ask', 'SELECT @@SESSION.sql_mode')).includes('ANSI_QUOTES'), 'a setting, too');
      is(await c('both', `SELECT GET_LOCK('${name}', 0)`, `SELECT CAST(IS_FREE_LOCK('${name}') AS CHAR(5))`), '0', 'a lock by name');
      is(await look(`SELECT CAST(IS_FREE_LOCK('${name}') AS CHAR(5))`), '1', 'is let go');
    } else {
      is(await c('both', "SET search_path = pg_catalog", 'SHOW search_path'), 'pg_catalog', 'a setting of a request');
      ok(String(await c('ask', 'SHOW search_path')).includes('public'), 'is back in the next');
      is(await c('both', 'SELECT pg_advisory_lock(7)', "SELECT CAST(COUNT(*) AS VARCHAR(5)) FROM pg_locks WHERE locktype = 'advisory'"), '1', 'a lock by number');
      is(await c('ask', "SELECT CAST(COUNT(*) AS VARCHAR(5)) FROM pg_locks WHERE locktype = 'advisory'"), '0', 'is let go');
    }
    await c('sql', 'CREATE TEMPORARY TABLE mine (x INTEGER)');
    ok(String(await c('ask', 'SELECT COUNT(*) FROM mine')).startsWith('error'), 'and so is a temporary table');
    is(await c('ask', again), '1234', 'what @boot has set stays');
    is(await c('names'), ['Mint', 'Assam', 'Oolong'], 'the app goes on as before');

    // The server hangs up
    const kill = mysql ? `SELECT CAST(ID AS CHAR(20)) FROM information_schema.PROCESSLIST WHERE DB = '${name}' LIMIT 1` : `SELECT CAST(pid AS VARCHAR(20)) FROM pg_stat_activity WHERE datname = '${name}' LIMIT 1`;
    for (let i = 0; i < 2; i++) {
      const id = await look(kill);
      ok(/^\d+$/.test(id), 'the server hangs up', id);
      await (mysql ? root(`KILL ${id}`) : look(`SELECT CAST(pg_terminate_backend(${id}) AS VARCHAR(5))`));
      await sleep(150);
    }
    is(await c('names'), ['Mint', 'Assam', 'Oolong'], 'and the next request has a new one');
    is(await c('ask', again), '1234', 'with what @boot has set');

    // A statement that takes too long ends, on the server too: by the time of the address, and by that of a request
    const endless = mysql ? 'SELECT COUNT(*) AS given_up FROM information_schema.COLUMNS a, information_schema.COLUMNS b, information_schema.COLUMNS c'
      : 'SELECT COUNT(*) AS given_up FROM pg_attribute a, pg_attribute b, pg_attribute c, pg_attribute d';
    const working = mysql ? `SELECT CAST(COUNT(*) AS CHAR(5)) FROM information_schema.PROCESSLIST WHERE DB = '${name}' AND INFO LIKE '%given_up%'`
      : `SELECT CAST(COUNT(*) AS VARCHAR(5)) FROM pg_stat_activity WHERE datname = '${name}' AND state = 'active' AND query LIKE '%given_up%'`;
    const over = async () => { let left; for (let i = 0; i < 80 && (left = await look(working)) !== '0'; i++) await sleep(100); return left; };
    await s.stop();
    s = await start(dir, { env: { ...env, DATABASE_URL: `${url}?timeout=2` } });
    let from = Date.now();
    const late = await caller(s)('ask', endless);
    ok(/took too long/.test(late) && Date.now() - from < 8000, 'a statement that takes longer than ?timeout=', [late, Date.now() - from]);
    is(await over(), '0', 'isn\u2019t worked on any more');
    is((await caller(s)('names')).length, 3, 'and the next one runs');
    await s.stop();
    s = await start(dir, { env: { ...env, LYN_TIMEOUT: '2', DATABASE_URL: `${url}?timeout=6` } });
    from = Date.now();
    const slow = await post(s, 'ask', [endless]);
    ok(Date.now() - from < 12000, 'LYN_TIMEOUT while the database works', [slow.status, slow.text.slice(0, 300), Date.now() - from]);
    is(await over(), '0', 'that ends there as well');
    is((await caller(s)('names')).length, 3, 'and the next one runs then');

    // What the server says when it isn't to be had
    const wrong = await run(['migrate', dir], { env: { ...env, DATABASE_URL: at(url, u => { u.password = 'Tee%40wrong'; }) } });
    ok(wrong.code !== 0 && !wrong.out.includes('Tee'), 'a wrong password: says so without it', wrong.out);
    const gone = await run(['migrate', dir], { env: { ...env, DATABASE_URL: at(url, u => { u.port = '1'; }) } });
    ok(gone.code !== 0 && gone.out.includes("can't be reached"), 'no server at the address', gone.out);
    ok(!logs.some(l => l.log.includes(`${new URL(base).password}@`)), 'no password in a log');

    // `lynb new`
    for (const preset of ['default', 'api', 'saas']) {
      const fresh = path.join(TMP, `${kind}-new-${preset}`);
      fs.rmSync(fresh, { recursive: true, force: true });
      is((await run(['new', fresh, `--${preset}`])).code, 0, `lynb new --${preset}`);
      const env = { DATABASE_URL: await database(`${name}_${preset}`) }, m = await run(['migrate', fresh], { env });
      is(m.code, 0, `its tables (${m.out.trim().split('\n').at(-1)})`);
      if (preset === 'api') fs.writeFileSync(path.join(fresh, 'app/door.lynb'), '@route("POST", "/api/door")\n@public\nfn door() -> u64 { app.items.add("Tea").id }\n');
      const t = await run(['test', fresh], { env });
      ok(t.code === 0 && / 0 failed/.test(t.out), 'its tests, which run on SQLite in memory', t.out);
      const n = await start(fresh, { env });
      if (preset === 'api') {
        const sent = (method, at, body) => ask(n, at, { method, headers: { 'Content-Type': 'application/json' }, body: body && JSON.stringify(body) });
        is([(await sent('POST', '/api/items', { name: 'Tea' })).status, (await sent('POST', '/api/door')).json > 0], [401, true], 'an item more');
        is((await sent('GET', '/api/items')).json?.map(i => [i.name, i.done]), [['Tea', false]], 'is in the list');
      } else {
        const q = await open(n, '/register');
        await q.type('[name=name]', 'Ann'); await q.type('[name=email]', ' Ann@Example.com'); await q.type('[name=password]', 'correct horse');
        await q.submit('form');
        const d = await open(n, '/dashboard', { jar: q.jar });
        ok(d.text('main').includes('Ann'), 'who signed up sees the dashboard', d.text('main') + q.text('main') + n.log);
        q.close(); d.close();
        const again = await open(n, '/login');
        await again.type('[name=email]', 'ann@example.com'); await again.type('[name=password]', 'correct horse');
        await again.submit('form');
        is((await ask(n, '/dashboard', { cookie: Object.entries(again.jar).map(x => x.join('=')).join('; ') })).status, 200, 'and signs in, however the address is written');
        if (preset === 'saas') {
          const p = await open(n, '/projects', { jar: again.jar });
          await p.type('[name=name]', 'A garden');
          await p.submit('form');
          is(p.all('li').length, 1, 'a project');
          await p.click('li button');
          is(p.all('li').length, 0, 'deleted');
          p.close();
        }
        again.close();
      }
      await n.stop();
    }
  } finally {
    await s?.stop();
    await two?.stop();
    for (const n of made) await drop(n);
    const left = await look(mysql ? `SELECT CAST(COUNT(*) AS CHAR(5)) FROM information_schema.SCHEMATA WHERE SCHEMA_NAME LIKE '${name}%'` : `SELECT CAST(COUNT(*) AS VARCHAR(5)) FROM pg_database WHERE datname LIKE '${name}%'`);
    is(left, '0', 'its databases are dropped');
    await keeper.stop();
  }
}

for (const [kind, name] of [['pgsql', 'LYN_TEST_PGSQL'], ['mysql', 'LYN_TEST_MYSQL']]) {
  if (process.env[name]) { await against(kind, process.env[name]); console.log(`  ran on ${kind === 'pgsql' ? 'PostgreSQL' : 'MySQL'}`); }
  else console.log(`  ${name} isn't set: the tests with ${kind === 'pgsql' ? 'PostgreSQL' : 'MySQL'} were NOT RUN`);
}
done('databases');
