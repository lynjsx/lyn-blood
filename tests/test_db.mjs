// What the server has for an app: the database, accounts, sessions, guards. And who can call what from outside
import { app, serve, ask, open, check, same, done, rpc, run } from './lib.mjs';

const dir = app('db', {
  'database/migrations/001_start.sql': `CREATE TABLE users (id INTEGER PRIMARY KEY, email TEXT UNIQUE, password TEXT, role TEXT DEFAULT 'user', name TEXT);
INSERT INTO users (id, email, role) VALUES (71, 'clerk@example.com', 'clerk'), (72, 'other@example.com', 'user');
CREATE TABLE tickets (id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, price REAL, sold INTEGER NOT NULL DEFAULT 0, note TEXT);
INSERT INTO tickets (name, price, note) VALUES ('Rock', 12.5, NULL), ('Jazz', 9, 'late');`,
  'ui/pages/Index.lynb': `struct Ticket { id: u64, name: str, price: f64, sold: bool, note: Option<str> }

/// All of them, by name
fn tickets() -> Vec<Ticket> { Db.all("SELECT * FROM tickets ORDER BY name", ()) }

fn count() -> u64 { Db.value<u64>("SELECT count(*) FROM tickets", ()) ?? 0 }

fn add(name: str, price: f64) -> Vec<Ticket> fails { Refused } {
    if name.trim() == "" { fail Refused { text: "A ticket needs a name" } }
    Db.run("INSERT INTO tickets (name, price) VALUES (?, ?)", (name, price)) catch { _ => fail Refused { text: "There is a $name already", status: 409 } }
    tickets()
}
fn one(name: str) -> Option<Ticket> { Db.first("SELECT * FROM tickets WHERE name = ? AND id < ?", (name, 1000)) }
fn note_of(name: str) -> str {
    let t = one(name) ?? return "none"
    t.note ?? "no note"
}
fn sell(id: u64) -> u64 { let r = Db.run("UPDATE tickets SET sold = 1 WHERE id = ?", id); r.changes }
fn broken() -> u64 {
    let n: Option<u64> = Db.value("SELECT count(*) FROM nothing_here", ())
    n ?? 0
}
fn wrong_form() -> Vec<u64> { Db.all("SELECT id, name FROM tickets", ()) }
fn back() -> u64 {
    Db.begin()
    Db.run("DELETE FROM tickets", ())
    Db.rollback()
    count()
}
fn never_called() -> str { "SECRET" }

fn Index() -> Node {
    let list = state(tickets())
    let name = state("")
    let said = state("")
    Page.title("Tickets")
    return (
        <main>
            <h1>{count()} kinds</h1>
            <input id="name" value={name} onInput={(e) => name = e.target.value} />
            <button id="add" onClick={() => { list = add(name, 3.0); name = "" }}>add</button>
            <button id="note" onClick={() => said = note_of(name)}>note</button>
            <button id="sell" onClick={() => said = "\${sell(1)}"}>sell</button>
            <button id="broken" onClick={() => said = "\${broken()}"}>broken</button>
            <button id="form" onClick={() => said = "\${wrong_form().len()}"}>form</button>
            <button id="back" onClick={() => said = "\${back()}"}>back</button>
            <p id="said">{said}</p>
            <ul>{for t in list { <li key={t.id}>{t.name} {t.price}{if t.sold { " sold" }}</li> }}</ul>
        </main>
    )
}
`,
  'ui/pages/Login.lynb': `struct Account { id: u64, email: str, name: Option<str>, role: str }
struct Row { id: u64, password: str }

fn sign_up(email: str, password: str) -> bool {
    let r = Db.run("INSERT INTO users (email, password, name) VALUES (?, ?, 'New')", (email, Auth.hash(password)))
    Auth.login(r.id.to_u64())
    true
}
@rate_limit("5/60s")
fn sign_in(email: str, password: str) -> bool {
    let row: Option<Row> = Db.first("SELECT id, password FROM users WHERE email = ?", email)
    let hash = match row { .Some(r) => r.password.clone(), .None => "" }
    if !Auth.verify(password, hash) { return false }
    match row { .Some(r) => { Auth.login(r.id); true }, .None => false }
}
fn sign_out() { Auth.logout() }
@auth
fn my_name() -> str { let u: Option<Account> = Auth.user(); match u { .Some(a) => a.email.clone(), .None => "nobody" } }
@auth("admin")
fn admins_only() -> str { "for admins" }
@route("GET", "/api/tickets")
@public
fn api() -> u64 { Db.value<u64>("SELECT count(*) FROM tickets", ()) ?? 0 }
fn visits() -> u64 { let n: u64 = (Session.get<u64>("visits") ?? 0) + 1; Session.set("visits", n); n }

fn Login() -> Node {
    let said = state("")
    return (
        <main>
            <button id="up" onClick={() => said = if sign_up("a@example.com", "correct horse") { "up" } else { "no" }}>up</button>
            <button id="bad" onClick={() => said = if sign_in("a@example.com", "wrong") { "in" } else { "refused" }}>bad</button>
            <button id="in" onClick={() => said = if sign_in("a@example.com", "correct horse") { "in" } else { "refused" }}>in</button>
            <button id="out" onClick={() => { sign_out(); said = "out" }}>out</button>
            <button id="me" onClick={() => said = my_name()}>me</button>
            <button id="admin" onClick={() => said = admins_only()}>admin</button>
            <button id="visits" onClick={() => said = "\${visits()}"}>visits</button>
            <p id="said">{said}</p>
        </main>
    )
}
`,
  'ui/pages/Secret.lynb': `@auth
fn Secret() -> Node { <p>only for accounts</p> }
`,
  'app/office.lynb': `@boot
fn office() {
    Auth.permission("orders.pay", "Orders", "Mark an order as paid")
    Auth.role("clerk", "orders.*")
    Auth.deny("clerk", "orders.refund")
}
@route("GET", "/api/pay") @permission("orders.pay")
fn pay() -> bool { Auth.can("orders.see") && !Auth.can("orders.refund") }
@route("GET", "/api/refund") @permission("orders.refund")
fn refund() -> bool { true }
struct One { id: u64 }
@route("GET", "/api/forms") @public
fn forms() -> str {
    let ids: Vec<u64> = Db.all("SELECT id FROM users WHERE id > 70 ORDER BY id", ())
    let same: Vec<One> = Db.all("SELECT id FROM users WHERE id > 70 ORDER BY id", ())
    let names: Vec<Option<str>> = Db.all("SELECT name FROM users WHERE id > 70 ORDER BY id", ())
    let none: Vec<str> = Db.all("SELECT email FROM users WHERE id > 700", ())
    let first: Option<str> = Db.first("SELECT email FROM users WHERE id = 71", ())
    let line: Option<str> = Db.first("SELECT 'a' || char(10) || '1[' AS x", ())
    "\${ids[1]} \${same[1].id} \${names[0].is_none()} \${none.len()} \${first ?? "-"} \${line ?? "-"}"
}
@route("GET", "/api/as/{id}") @public
fn as_other(id: u64) { Auth.login(id) }
`,
  'ui/pages/Gone.lynb': `fn Gone() -> Node {
    if Request.query("to") != "" { Page.redirect(Request.query("to")) }
    Page.not_found()
    <p>never drawn</p>
}
`,
}, { database: 'database/app.sqlite', auth: { table: 'users' }, sources: ['ui', 'app'] });
const mig = await run(['migrate', dir]);
same(mig.code, 0, 'lynb migrate', mig.out);
const s = await serve(dir);
const p = await open(s, '/');
same(p.status, 200, 'the page is there', s.log);
same(p.window.document.title, 'Tickets', 'Page.title');
same(p.text('h1'), '2 kinds', 'Db.value');
same(p.text('ul'), 'Jazz 9.0Rock 12.5', 'Db.all, as structs');
await p.type('#name', "Blues '); DROP TABLE tickets; --");
await p.click('#add');
same(p.all('li').length, 3, 'a row more');
check(p.text('ul').includes("Blues '); DROP TABLE tickets; --"), 'a text stays a text', p.text('ul'));
await p.type('#name', 'Rock');
await p.click('#add');
check(p.errors.some(e => e.includes('There is a Rock already')), 'a Refused tells the visitor why', p.errors.join('\n'));
await p.click('#note');
same(p.text('#said'), 'no note', 'NULL is .None');
await p.click('#sell');
same(p.text('#said'), '1', 'Db.run says how many rows');
await p.click('#back');
same(p.text('#said'), '3', 'a transaction that was taken back');
for (const id of ['broken', 'form']) {
  const n = p.errors.length;
  await p.click(`#${id}`);
  same(p.errors.length, n + 1, `${id}: the call ends`);
}
check(/Index\.lynb:20: no such table/.test(s.log), 'and the terminal says where and why', s.log);
const call = JSON.parse(p.calls.at(-1).body);
check(JSON.stringify(call).includes('wrong_form'), 'the form of a call', JSON.stringify(call));
for (const name of ['never_called', 'tickets', 'one', 'count', 'Index']) check((await rpc(s, `ui.pages.${name}`)).status >= 400, `${name} can't be called from outside`);
p.close();

const q = await open(s, '/login');
same(q.status, 200, 'the second page', s.log);
await q.click('#me');
same(q.text('#said'), '', '@auth: a guest gets nothing');
await q.click('#up');
same(q.text('#said'), 'up', 'a new account', s.log);
await q.click('#me');
same(q.text('#said'), 'a@example.com', 'Auth.user as a struct', s.log);
await q.click('#admin');
same(q.text('#said'), 'a@example.com', '@auth("admin") refuses an account without that role');
await q.click('#out');
await q.click('#bad');
same(q.text('#said'), 'refused', 'a wrong password');
await q.click('#in');
same(q.text('#said'), 'in', 'the right one');
await q.click('#visits');
await q.click('#visits');
same(q.text('#said'), '2', 'Session', s.log);
for (let i = 0; i < 6; i++) await q.click('#bad');
check(q.errors.some(e => /Too many|429/i.test(e)), '@rate_limit', q.errors.join('\n'));
q.close();
same((await ask(s, '/api/tickets')).text, '3', '@route');
check([302, 303, 401, 403].includes((await ask(s, '/secret')).status), 'a page with @auth');
check(!(await ask(s, '/secret')).text.includes('only for accounts'), 'says nothing to a guest');
same((await ask(s, '/gone')).status, 404, 'Page.not_found');
const to = await ask(s, '/gone?to=/login');
same([to.status, to.headers.location], [302, '/login'], 'Page.redirect');
const away = await ask(s, '/gone?to=https://example.com/');
check(!String(away.headers.location || '').includes('example.com'), 'but not to another site', `${away.status} ${away.headers.location}`);
const l = await run(['list', dir]);
check(l.out.includes('sign_in') && !l.out.includes('never_called'), 'lynb list says what can be reached', l.out);
{ // what a role may, said in @boot
  const as = async id => (await ask(s, `/api/as/${id}`)).cookie, clerk = await as(71), other = await as(72);
  const at = async (url, cookie) => { const r = await ask(s, url, { cookie }); return [r.status, r.json]; };
  same([await at('/api/pay', clerk), (await at('/api/refund', clerk))[0], (await at('/api/pay', other))[0], (await at('/api/pay', ''))[0]], [[200, true], 403, 403, 401], '@permission: what the role may, and nobody else');
  same((await ask(s, '/api/forms')).json, '72 72 true 0 clerk@example.com a\n1[', 'one column, as structs and as plain values');
}
await s.stop();
done('db');
