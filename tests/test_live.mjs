// live("room:3", messages(3)): what one page changes, the others show, and only those who may follow
import { app, serve, open, ask, rpc, run, check, same, done, sleep } from './lib.mjs';

const dir = app('live', {
  'database/migrations/001_start.sql': `CREATE TABLE users (id INTEGER PRIMARY KEY, email TEXT UNIQUE, password TEXT, role TEXT DEFAULT 'user', name TEXT);
INSERT INTO users (id, email, name, role) VALUES (1, 'a@example.com', 'Ann', 'user'), (2, 'b@example.com', 'Ben', 'staff');
CREATE TABLE messages (id INTEGER PRIMARY KEY, room INTEGER NOT NULL, text TEXT NOT NULL);
INSERT INTO messages (id, room, text) VALUES (9007199254740993, 1, 'first');`,
  'app/boot.lynb': `@boot
fn rules() {
    Live.allow("room:*", "public")
    Live.allow("job:*", "owner")
    Live.allow("user:*", "owner")
    Live.allow("desk", "role:staff")
    Live.allow("members", "auth")
}
`,
  'ui/pages/rooms/[id].lynb': `struct Message { id: u64, text: str }
fn messages(room: u64) -> Vec<Message> { Db.all("SELECT id, text FROM messages WHERE room = ? ORDER BY rowid", room) }
fn say(room: u64, text: str) {
    Db.run("INSERT INTO messages (room, text) VALUES (?, ?)", (room, text))
    Live.send("room:$room")
}
fn total() -> u64 { Db.value<u64>("SELECT count(*) FROM messages", ()) ?? 0 }

fn Room(id: u64) -> Node {
    let list = live("room:$id", messages(id))
    let all: u64 = live("room:$id", total())
    let draft = state("")
    return (
        <main>
            <ul>{for m in list { <li key={m.id}>{m.id}: {m.text}</li> }}</ul>
            <b>{all}</b>
            <form onSubmit={(e) => { e.preventDefault(); say(id, draft); draft = "" }}><input value={draft} onInput={(e) => draft = e.target.value} /></form>
        </main>
    )
}
`,
  'ui/pages/Index.lynb': `fn enter(id: u64) { Auth.login(id) }
fn work(owner: u64) -> i64 { Queue.add_for(owner, "slow", 1u64) }
@job("slow")
fn slow(n: u64) { let _ = n }
fn Index() -> Node { let n = state(0i64); return <button onClick={() => { enter(1); n = work(1) }}>{n}</button> }
`,
}, { database: 'database/app.sqlite', auth: { table: 'users' }, sources: ['ui', 'app'] });
let r = await run(['migrate', dir]);
same(r.code, 0, 'its tables', r.out);
const s = await serve(dir, { env: { LYN_JOBS: 'off' } });

const one = await open(s, '/rooms/1'), two = await open(s, '/rooms/1'), other = await open(s, '/rooms/2');
same(two.all('li').map(e => e.textContent), ['9007199254740993: first'], 'the server draws the first value');
check(one.html.includes('live.js') && !(await ask(s, '/')).text.includes('live.js'), 'only a page that follows something loads the code for it');
for (const p of [one, two, other]) p.window.__lyn.live.setIntervalMs(200);
await one.type('input', 'hello <b>');
await one.submit('form');
await two.until(() => two.all('li').length === 2, 'the message in the other page');
same(two.all('li').map(e => e.textContent), ['9007199254740993: first', '9007199254740994: hello <b>'], 'the other page asks again, and has the exact numbers');
await two.until(() => two.text('b') === '2', 'the count');
await one.until(() => one.all('li').length === 2 && one.text('input') === '', 'its own page');
await other.idle(500);
same([other.all('li').length, other.text('b')], [0, '1'], 'a page of another room is left alone');
check(!other.calls.some(c => c.url === '/_lyn/rpc'), 'and it asks for nothing');
same([one.errors, two.errors, other.errors], [[], [], []], 'no mistakes');
for (const p of [one, two, other]) p.close();

const may = async (channel, cookie = '') => (await ask(s, `/_lyn/live?channels=${encodeURIComponent(channel)}&since=0`, { cookie })).status;
const ann = (await rpc(s, 'ui.pages.enter', [1])).cookie, ben = (await rpc(s, 'ui.pages.enter', [2])).cookie;
same([await may('room:7'), await may('rooms'), await may('nothing'), await may('')], [200, 403, 403, 400], 'a channel without a rule is closed');
same([await may('members'), await may('members', ann)], [403, 200], '"auth": who is signed in');
same([await may('desk'), await may('desk', ann), await may('desk', ben)], [403, 403, 200], '"role:staff": this role');
same([await may('user:1'), await may('user:1', ann), await may('user:1', ben), await may('user:11', ann)], [403, 200, 403, 403], '"owner": the account whose number stands in it');
r = await rpc(s, 'ui.pages.work', [1], { cookie: ann });
const job = r.json?.result;
check(job > 0, 'a job with an owner', r.text);
same([await may(`job:${job}`), await may(`job:${job}`, ann), await may(`job:${job}`, ben)], [403, 200, 403], 'only its owner may follow a job');
same(await may(`room:1,desk`, ann), 403, 'one closed channel closes the question');
s.stop();

const page = (line, more = '') => app('live-wrong', { 'ui/pages/Index.lynb': `struct P { id: u64 }
fn list(n: u64) -> Vec<u64> { [n] }
fn next(n: u64) -> u64 { n + 1 }
fn bad(n: u64) -> u64 fails { Refused } { if n > 9 { fail Refused { text: "no" } }; n }
fn Index() -> Node {
    let n = state(1u64)
    ${line}
    return <main onClick={() => n += 1}>{n}</main>
}
` });
for (const [line, want] of [
  ['let x = live("a", 3)', /takes a channel and a call of a server function/],
  ['let x = live(list(1))', /takes a channel and a call of a server function/],
  ['let x = live("a", list(next(1)))', /as names or fields/],
  ['let x = live("a", list(n))', /can't depend on state/],
  ['let x = live("a$n", list(1))', /can't depend on state/],
  ['let x = live("a", bad(1))', /that never fails/],
]) {
  r = await run(['check', page(line)]);
  check(r.code !== 0 && want.test(r.out) && /Index\.lynb:7/.test(r.out), line, r.out);
}
for (const line of ['Page.title("$n")', 'if n > 1 { Page.redirect("/x") }', 'let t = "$n"; Page.title(t)']) {
  r = await run(['check', page(line)]);
  check(r.code !== 0 && /the line runs once, on the server/.test(r.out) && /Index\.lynb:7/.test(r.out), `${line} would stay as it was`, r.out);
}
const titled = await serve(app('titled', { 'ui/pages/Index.lynb': 'fn Index() -> Node { let n = state(1u64); Page.title("One"); return <button onClick={() => { n += 1; Page.title("$n") }}>{n}</button> }\n' }));
const t = await open(titled, '/');
await t.click('button');
same([t.window.document.title, t.errors], ['2', []], 'in a handler, Page.title changes the title');
t.close(); titled.stop();
const wrong = app('live-rule', { 'app/boot.lynb': '@boot\nfn rules() { Live.allow("a", "everybody") }\n', 'ui/pages/Index.lynb': 'fn Index() -> Node { <p>x</p> }\n' }, { sources: ['ui', 'app'] });
const w = await serve(wrong);
await sleep(100);
check(/who may follow is/.test(w.log), 'a rule that says nothing is named when the server starts', w.log);
w.stop();
done('live');
