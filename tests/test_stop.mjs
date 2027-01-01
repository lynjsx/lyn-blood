// Code that goes wrong ends its own request, never the server: a trap, an endless loop, endless recursion. And the thread that
// had it answers rightly afterwards.
import { execFileSync } from 'node:child_process';
import { app, serve, ask, check, same, done, rpc } from './lib.mjs';

const dir = app('stop', {
  '.env': 'LYN_TIMEOUT=1\n',
  'ui/pages/Index.lynb': `struct Tree { id: u64, name: str }

fn deep(n: u64) -> u64 { if n == std.u64.MAX { 0 } else { deep(n + 1) + 1 } }

fn deep_text(s: str, n: u64) -> str {
    let t: str = "$s$n"
    if n == std.u64.MAX { return t }
    let r = deep_text(t[..(t.len() % 8)].clone(), n + 1)
    r.push(t)
    r
}

fn deep_list(l: Vec<Tree>, n: u64) -> u64 {
    let m = l.clone()
    if m.len() > 3 { m.clear() }
    m.push(Tree { id: n, name: "tree $n" })
    if n == std.u64.MAX { return 0 }
    deep_list(m, n + 1) + m.len()
}

fn endless(kind: u64) -> str {
    if kind == 1 { return "\${deep(0)}" }
    if kind == 2 { return deep_text("a", 0) }
    if kind == 3 { return "\${deep_list([], 0)}" }
    let n: u64 = 0
    while n != 1 { n = (n + 2) % 1000000 }
    "never"
}

fn at(i: u64) -> str { let l = ["a", "b"]; l[i].clone() }
fn less(n: u64) -> u64 { n - 5 }
fn good(n: u64) -> str { "good $n" }

fn Index() -> Node {
    let a = state("")
    let b = state(0u64)
    return (
        <main>
            {a}{b}
            <button onClick={() => { a = endless(b); a = at(b); b = less(b); a = good(b) }}>go</button>
        </main>
    )
}
` });
const s = await serve(dir);
const pid = s.process.pid;
const good = async (n, why) => same((await rpc(s, 'ui.pages.good', [n])).json, { ok: true, result: `good ${n}` }, why);

await good(1, 'it answers');
for (let i = 0; i < 8; i++) {
  same((await rpc(s, 'ui.pages.at', [9])).status, 500, 'an index that is not there');
  await good(i, 'and the next call is right');
}
same((await rpc(s, 'ui.pages.less', [1])).status, 500, 'an overflow is no other number');
same((await rpc(s, 'ui.pages.less', [6])).json.result, 1, 'and without one the number is right');

const since = Date.now();
const spun = await rpc(s, 'ui.pages.endless', [0]);
same(spun.status, 500, 'an endless loop ends after LYN_TIMEOUT');
check(Date.now() - since < 4000, 'in its time', Date.now() - since);
await good(2, 'the server goes on after it');

for (const kind of [1, 2, 3]) {
  // more of them than there are threads, at once: afterwards every thread has had one
  for (let round = 0; round < 3; round++) {
    const all = await Promise.all(Array.from({ length: 24 }, () => rpc(s, 'ui.pages.endless', [kind]).catch(e => ({ status: String(e) }))));
    same([...new Set(all.map(x => x.status))], [500], `endless recursion, kind ${kind}, is an error of its request`);
    const after = await Promise.all(Array.from({ length: 24 }, (_, i) => rpc(s, 'ui.pages.good', [i]).catch(e => ({ json: String(e) }))));
    same(after.map(x => x.json), Array.from({ length: 24 }, (_, i) => ({ ok: true, result: `good ${i}` })), 'and all threads answer rightly');
    const traps = await Promise.all(Array.from({ length: 24 }, () => rpc(s, 'ui.pages.at', [9]).catch(e => ({ status: String(e) }))));
    same([...new Set(traps.map(x => x.status))], [500], 'a trap after it is one of its own');
  }
}
same((await ask(s, '/')).status, 200, 'the page is still there');
same(s.ended, null, 'the server never ended');
check(!/ended|starts again|restart/i.test(s.log), 'nor did a part of it have to begin anew', s.log.slice(-1500));
await s.stop();

// ---- a call of the app inside of a call of the app: middleware, and what is further in ----
// where it goes wrong, and how, is said by the request: "outer-before,page" and "trap", "loop" or "deep"
const around = app('stop_around', {
  '.env': 'LYN_TIMEOUT=1\n',
  'app/doors.lynb': `fn deep(n: u64) -> u64 { if n == std.u64.MAX { 0 } else { deep(n + 1) + 1 } }

fn bad(at: str) {
    let here = false
    for x in Request.header("X-Bad").split(",") { if x == at { here = true } }
    if !here { return }
    let how = Request.header("X-How")
    let l: Vec<str> = ["a"]
    if how == "trap" { Log.write(l[7]) }
    if how == "deep" { Log.write("\${deep(0)}") }
    let n: u64 = 0
    while n != 1 { n = (n + 2) % 1000000 }
}

@middleware
fn outer(next: Next) {
    let kept: Vec<str> = []
    for i in 0..50 { kept.push("something of its own, number $i") }
    bad("outer-before")
    next.run()
    Response.set_header("X-Outer", "\${Response.status()} \${kept.len()} \${kept[49]}")
    bad("outer-after")
}
fn inner(next: Next) {
    let own = "inner \${Request.path()}"
    bad("inner-before")
    if Request.header("X-Bad") == "forgets" { return }
    next.run()
    Response.set_header("X-Inner", "\${Response.status()} $own")
    bad("inner-after")
}
`,
  'ui/pages/Index.lynb': `@middleware("inner")
fn call(n: u64) -> str { app.bad("page"); "secret $n" }
@route("GET", "/api/it") @middleware("inner", "outer")
fn it() -> str { app.bad("page"); "secret \${Request.query("n")}" }
@middleware("inner")
fn Index(n: u64 = 0) -> Node {
    let a = state("")
    app.bad("page")
    return <main><b>secret {n}</b><button onClick={() => a = call(1)}>{a}</button></main>
}
` });
const t = await serve(around), me = t.process.pid;
const ways = {
  page: (n, headers) => ask(t, `/?n=${n}`, { headers }),
  route: (n, headers) => ask(t, `/api/it?n=${n}`, { headers }),
  call: (n, headers) => rpc(t, 'ui.pages.call', [n], { headers }),
};
const fine = async why => {
  const all = await Promise.all(Array.from({ length: 24 }, (_, i) => Object.values(ways)[i % 3](i, {}).catch(e => ({ status: String(e), text: '' }))));
  same(all.map((r, i) => [r.status, r.text.replace(/<[^>]*>/g, '').includes(`secret ${i}`), r.headers?.['x-outer']]), all.map(() => [200, true, '200 50 something of its own, number 49']), why);
};
await fine('middleware around a page, a route and a call');
const size = () => Number(execFileSync('ps', ['-o', 'rss=', '-p', String(workers()[0] || me)]).toString());
const workers = () => { try { return execFileSync('pgrep', ['-P', String(me)]).toString().trim().split('\n').map(Number); } catch { return []; } };
const began = workers().join();
const places = ['outer-before', 'inner-before', 'page', 'inner-after', 'outer-after', 'page,inner-after', 'page,outer-after', 'inner-after,outer-after', 'page,inner-after,outer-after'];
let level = 0;
for (const how of ['trap', 'deep', 'loop']) {
  for (const at of places) {
    const all = await Promise.all(Array.from({ length: how === 'loop' ? 9 : 24 }, (_, i) => Object.values(ways)[i % 3](i, { 'X-Bad': at, 'X-How': how }).catch(e => ({ status: String(e), text: '' }))));
    same([...new Set(all.map(r => r.status))], [500], `${how} in ${at}: an error of its request`);
    check(!all.some(r => /secret \d/.test(r.text)), `${how} in ${at}: nothing of the answer goes out`);
  }
  await fine(`after every ${how}, all threads answer rightly`);
}
const no = await Promise.all(Object.values(ways).map((w, i) => w(i, { 'X-Bad': 'forgets' })));
same(no.map(r => [r.status, /secret \d/.test(r.text)]), no.map(() => [403, false]), 'a middleware that forgets next.run() lets nothing through');
for (let round = 0; round < 8; round++) {
  for (const how of ['trap', 'deep']) await Promise.all(Array.from({ length: 48 }, (_, i) => Object.values(ways)[i % 3](i, { 'X-Bad': places[(i + round) % places.length], 'X-How': how }).catch(() => {})));
  if (round === 3) level = size();
}
await fine('after a thousand of them, too');
check(size() < level * 1.25 + 4096, 'and the memory stays level', `${level} KB, then ${size()} KB`);
same([t.ended, workers().join()], [null, began], 'it is the same process');
check(!/ended|starts again|restart/i.test(t.log), 'no part of it had to begin anew', t.log.slice(-1500));
await t.stop();
done('stop');
