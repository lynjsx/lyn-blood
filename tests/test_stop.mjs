// Code that goes wrong ends its own request, never the server: a trap, an endless loop, endless recursion. And the thread that
// had it answers rightly afterwards.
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
done('stop');
