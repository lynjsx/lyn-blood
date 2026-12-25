// Work for later and at set times, the cache, files, mail, and what @admin shows
import fs from 'node:fs';
import path from 'node:path';
import { app, serve, ask, rpc, run, scripts, check, same, done } from './lib.mjs';

const dir = app('later', {
  'database/migrations/001_start.sql': `CREATE TABLE notes (id INTEGER PRIMARY KEY, text TEXT NOT NULL);`,
  'app/work/work.lynb': `struct Letter { to: str, times: u64 }
struct Note { id: u64, text: str }

@job("letters")
fn deliver(l: Letter) {
    for i in 0..l.times { Mail.send(l.to, "Letter $i", "Hello \${l.to}") }
    Db.run("INSERT INTO notes (text) VALUES (?)", "sent to \${l.to}")
}
@job
fn fails_always(n: u64) fails { Refused } { fail Refused { text: "not today $n" } }

@schedule("* * * * *")
fn each_minute() { Db.run("INSERT INTO notes (text) VALUES ('a minute')", ()) }

fn notes() -> Vec<Note> { Db.all("SELECT * FROM notes ORDER BY id", ()) }

@admin(title: "Notes", type: "table", group: "Desk")
fn all_notes(search: str) -> Vec<Note> { Db.all("SELECT * FROM notes WHERE text LIKE ? ORDER BY id", "%$search%") }
`,
  'ui/pages/Index.lynb': `fn send(to: str, times: u64) -> i64 { Queue.add("letters", app.work.Letter { to, times }) }
fn fail_later() -> i64 { Queue.add("fails_always", 3u64) }
fn visits() -> i64 { Cache.increment("visits", 1, 60) }
fn slow() -> u64 {
    if Cache.get<u64>("slow") is .Some(n) { return n }
    Cache.set("slow", 41u64, 60)
    1
}
fn keep(name: str, text: str) -> str { if !Storage.put(name, text) { return "no" }; Storage.get(name) ?? "nothing" }
fn gone(name: str) -> bool { Storage.remove(name); Storage.get(name) is .None }
fn remember(x: str) -> str { let was = Session.get<str>("x") ?? "-"; Session.set("x", x); was }
fn Index() -> Node {
    let a = state(0i64)
    let b = state("")
    let c = state(false)
    let n = state(0u64)
    return <main><button onClick={() => { a = send("ann@example.com", 2); a = fail_later(); a = visits(); n = slow(); b = keep("a.txt", "x"); b = remember("x"); c = gone("a.txt") }}>{a}{b}{n}{if c { "!" }}</button>
        {for x in app.work.notes() { <p>{x.text}</p> }}</main>
}
`,
}, { database: 'database/app.sqlite', sources: ['ui', 'app'] });
let r = await run(['migrate', dir]);
same(r.code, 0, 'its tables', r.out);
const s = await serve(dir, { env: { LYN_JOBS: 'off' } });
const f = 'ui.pages.';
const say = async (fn, ...args) => { const r = await rpc(s, f + fn, args, { cookie: say.cookie || '' }); if (r.cookie) say.cookie = r.cookie; return r.json?.ok ? r.json.result : [r.status, r.json?.error]; };
check(await say('send', 'ann@example.com', 2) > 0, 'a job is put into the queue', s.log);
check(await say('fail_later') > 0, 'and one that will fail');
same([await say('visits'), await say('visits')], [1, 2], 'counting in the cache');
same([await say('slow'), await say('slow')], [1, 41], 'a value of the cache');
same([await say('keep', 'letters/a.txt', 'Tea \u{1F375}'), await say('gone', 'letters/a.txt')], ['Tea \u{1F375}', true], 'files', s.log);
same(await say('keep', '../a.txt', 'x'), 'no', 'no file outside of storage', s.log);
same([await say('remember', 'one'), await say('remember', 'two')], ['-', 'one'], 'the session', s.log);
r = await run(['queue:work', dir, '--once']);
for (let i = 0; i < 3 && !/letters/.test(r.out); i++) r = await run(['queue:work', dir, '--once']);
r = await run(['queue:stats', dir]);
check((await ask(s, '/')).text.includes('sent to ann@example.com'), 'the job ran', r.out + s.log);
r = await run(['schedule:list', dir]);
check(/each_minute/.test(r.out) && r.out.includes('* * * * *'), 'schedule:list', r.out);
r = await run(['schedule:run', dir]);
check((await ask(s, '/')).text.includes('a minute'), 'schedule:run', r.out);
r = await run(['list', dir]);
check(!/deliver|each_minute|all_notes/.test(r.out.split('Functions the browser calls')[1]?.split('Admin views')[0] ?? 'x'), 'none of these can be called from a page', r.out);
for (const fn of ['app.work.deliver', 'app.work.each_minute', 'app.work.all_notes', 'app.work.notes']) check([403, 404].includes((await rpc(s, fn, [])).status), `${fn} neither`, (await rpc(s, fn, [])).text);

// Lyn Admin
const X = { 'X-Lyn-Admin': '1', 'Content-Type': 'application/json' }, OTHER = /@\(|\bproc\b|:: |\blyn\.[a-z_]+\(|\bdb\.[a-z]+\(|Odin|LynVal|lynod/;
const admin = await ask(s, '/_lyn/admin');
same([admin.status, scripts(admin.text)], [200, ''], 'the page of Lyn Admin');
const schema = (await ask(s, '/_lyn/admin/api/schema', { headers: X })).json;
const notes = schema.items.find(i => i.title === 'Notes');
same([notes?.group, notes?.type], ['Desk', 'table'], 'the function is a table in its group', JSON.stringify(schema.items));
const shown = await ask(s, '/_lyn/admin/api/invoke', { method: 'POST', headers: X, body: JSON.stringify({ id: notes?.id, args: { search: 'minute' } }) });
same(shown.json?.result, [{ id: 2, text: 'a minute' }], 'and shows what it gives', shown.text);
check(!OTHER.test(JSON.stringify(schema)), 'Lyn Admin speaks of Blood', JSON.stringify(schema).match(new RegExp(`.{60}(${OTHER.source}).{60}`))?.[0]);

// Lyn Studio
const Y = { 'X-Lyn-Studio': '1' }, window = await ask(s, '/_lyn/studio');
same([window.status, scripts(window.text)], [200, ''], 'the page of Lyn Studio');
for (const a of ['overview', 'routes', 'middlewares', 'db/tables', 'migrations', 'queue', 'cache', 'profiler', 'services', 'schedules', 'mail', 'diagnostics', 'graph']) {
  const r = await ask(s, `/_lyn/studio/api/${a}`, { headers: Y });
  check(r.status === 200 && !OTHER.test(r.text), `Lyn Studio: ${a}`, `${r.status} ${r.text.match(new RegExp(`.{0,60}(${OTHER.source}).{0,60}`))?.[0] ?? r.text.slice(0, 200)}`);
}
same((await ask(s, '/_lyn/studio/api/ui/catalog', { headers: Y })).status, 404, 'what this port has not is unknown');
await s.stop();
done('later');
