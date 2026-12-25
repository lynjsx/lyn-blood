// Pages with values from their address, returns that depend on state, and answers of the server in markup
import { app, ask, serve, open, run, check, same, done } from './lib.mjs';

const dir = app('pages', {
  'ui/pages/teas/[id].lynb': `fn Tea(id: u64) -> Node {
    let n = state(id)
    if id == 0 { Page.not_found() }
    Page.title("Tea $id")
    return <main><b>{id}</b><i>{n}</i><button onClick={() => n += 1}>+</button><u>{Request.param("id")}</u></main>
}
`,
  'ui/pages/by/[name]/[kind].lynb': `fn Kind(kind: str, name: str) -> Node { <p>{name}: {kind}</p> }
`,
  'ui/pages/Search.lynb': `struct Row { id: u64, name: str, price: f64 }
fn found(q: str, n: u64) -> Vec<Row> { let _ = Request.path(); if q == "none" { return [] }; [Row { id: n, name: "$q $n", price: 1.5 }, Row { id: n + 1, name: "<$q>", price: 2.0 }] }
@rate_limit("1000/60s")
fn count(q: str) -> u64 { q.len() }
fn half(n: u64) -> f64 { n.to_f64() / 2.0 }
fn fib(n: u64) -> u64 { if n < 2 { return n }; fib(n - 1) + fib(n - 2) }
fn even(n: u64) -> bool { if n == 0 { true } else { odd(n - 1) } }
fn odd(n: u64) -> bool { if n == 0 { false } else { even(n - 1) } }
fn total(rows: Vec<u64>, from: u64) -> u64 { let sum = from; for r in rows { if r == 3 { continue }; sum += r }; sum }
fn kind(n: u64) -> str { let i = 0u64; while i < 9 { if i * i >= n { break }; i += 1 }; match i { 0 | 1 => "small", 2 => "middle", x => "big $x" } }
fn quiet() -> str { "not for the browser" }
fn Search(who: str = "you") -> Node {
    let done = state(false)
    let q = state("a")
    let list = state([3, 10, 2])
    if who == "" { return <p>nobody</p> }
    if done { return <p id="end">Thanks, {who}: {q} <button id="back" onClick={() => done = false}>back</button></p> }
    let long = "$q!"
    return (
        <main>
            <button id="done" onClick={() => done = true}>+</button>
            <input value={q} onInput={(e) => q = e.target.value} />
            <b>{long}</b><i>{count(q)}</i>
            <ul>{for r in found(q, 3) { <li>{r.id} {r.name} {r.price}</li> }}</ul>
            <ol>{for x in list { <li>{half(x)}</li> }}</ol>
            <button id="sort" onClick={() => list.sort()}>sort</button>
            <s>{quiet()}</s>
            <em>{fib(list.len() + 7)} {if even(list[0]) { "even" } else { "odd" }} {total(list, 100)} {total(list, 1)} {kind(list[1])}</em>
        </main>
    )
}
`,
  'ui/pages/NotFound.lynb': `fn NotFound() -> Node { <h1>Nothing here</h1> }
`,
  'ui/pages/Maybe.lynb': `fn at(n: u64) -> Option<str> { if n == 1 { .Some("one") } else { .None } }
fn Maybe(n: u64 = 0) -> Node {
    let size = state(n)
    let .Some(word) = at(n) else { Page.status(410); return <p id="none">nothing at {n}</p> }
    return <main><b>{word} {size}</b><input onInput={(e) => size = std.text.parse_u64(e.target.value) catch { _ => 0 }} /></main>
}
`,
  'ui/pages/shop/Layout.lynb': `fn Layout(children: Node) -> Node {
    let cart = context("cart", [1u64])
    let open = state(false)
    return <div id="shop"><b>{cart.len()} in the cart</b><button id="menu" onClick={() => open = !open}>{if open { "-" } else { "+" }}</button>{children}</div>
}
`,
  'ui/pages/shop/Index.lynb': `fn Index() -> Node {
    let cart = context("cart", [1u64])
    let part = <em>of {2u64 + 3} teas</em>
    return <main>{part}{part}{for i in 0..3 { let k = i * 2; <i>{k}</i> }}<button id="add" onClick={() => cart.push(9)}>{cart.len()}</button></main>
}
`,
  'ui/pages/Plain.lynb': `fn twice(n: u64) -> u64 { if Request.path() == "" { 0 } else { n * 2 } }
fn Plain() -> Node { let n = state(4); return <main><b>{twice(n)}</b><button onClick={() => n += 1}>+</button></main> }
`,
});
const s = await serve(dir);
let p = await open(s, '/teas/12');
same([p.status, p.text('main'), p.window.document.title], [200, '1212+12', 'Tea 12'], 'a value of the address, as a number', s.log);
await p.click('button');
same(p.text('i'), '13', 'a state begins with it');
p.close();
for (const at of ['/teas/0', '/teas/x', '/teas/-1', '/teas/99999999999999999999', '/teas']) same((await fetch(s.base + at)).status, 404, `${at} isn't there`, s.log);
check((await (await fetch(s.base + '/by/ann%20%3Cb%3E/tea')).text()).includes('ann &lt;b&gt;: tea'), 'two values, by their names');

p = await open(s, '/shop');
same([p.text('#shop b'), p.text('main'), p.errors], ['1 in the cart', 'of 5 teasof 5 teas0241', []], 'a layout around a page, markup in a let', s.log);
await p.click('#add'); await p.click('#menu');
same([p.text('#shop b'), p.text('#add'), p.text('#menu')], ['2 in the cart', '2', '-'], 'context: one state for all of the page');
p.close();
check((await (await fetch(s.base + '/nothing')).text()).includes('>Nothing here</h1>'), 'NotFound');

p = await open(s, '/plain');
same([p.text('b'), p.errors], ['8', []], 'an answer of the server in markup', s.log);
await p.click('button');
await p.until(() => p.text('b') === '10', 'the next one is asked for');
p.close();
p = await open(s, '/search');
same([p.text('b'), p.text('i'), p.text('ul'), p.text('ol')], ['a!', '1', '3 a 3 1.54 <a> 2.0', '1.55.01.0'], 'drawn by the server', s.log);
const sums = p.text('em');
await p.type('input', 'bc');
await p.until(() => p.text('ul') === '3 bc 3 1.54 <bc> 2.0' && p.text('i') === '2', 'lists and values that follow what is typed');
await p.type('input', 'none');
await p.until(() => p.text('ul') === '' && p.text('i') === '4', 'nothing found');
await p.click('#sort');
same(p.text('ol'), '1.01.55.0', 'sorted by number');
same([sums, p.text('em')], ['55 odd 112 13 big 4', '55 even 112 13 middle'], 'functions that the browser runs itself give what the server gives');
await p.click('#done');
same([p.text('#end'), p.all('main').length], ['Thanks, you: none back', 0], 'a return that depends on state');
await p.click('#back');
same([p.all('#end').length, p.text('b'), p.errors], [0, 'none!', []], 'and back');
p.close();
await s.stop();
const list = await run(['list', dir]);
check(/count/.test(list.out) && /found/.test(list.out) && !/quiet|fib|half|total/.test(list.out), 'what the browser can call is said by list', list.out);

const one = async (name, body, want) => {
  const d = app(name, { 'ui/pages/Index.lynb': `@auth fn total(n: u64) -> u64 { n }
fn Index() -> Node {
    let n = state(1)
${body}
}
` });
  const r = await run(['check', d]);
  check(r.code === 1 && want.test(r.out), `refused: ${body.trim()}`, r.out);
};
await one('let', '    let t = total(n)\n    return <p>{t}</p>', /Index\.lynb:4.*total\(\.\.\.\) runs on the server/);
await one('sum', '    return <p>{total(n) + 1}</p>', /Index\.lynb:4.*total\(\.\.\.\) runs on the server/);
await one('line', '    if n == 2 { return <p>2</p> }\n    Page.title("x")\n    return <p>{n}</p>', /Index\.lynb:5.*only let and return/);
await one('name', '    let x = 1\n    if n == 2 { return <p>{x}</p> }\n    let x = 2\n    return <p>{x}</p>', /Index\.lynb:6.*name that isn't used above/);
await one('markup', '    let part = <b>{n}</b>\n    return <p>{part}</p>', /Index\.lynb:4.*Markup in a let is drawn once/);
await one('context', '    let x = context(n, 1)\n    return <p>{x}</p>', /Index\.lynb:4.*context\(\.\.\.\) takes a name/);
{
  const s = await serve(dir), p = await open(s, '/maybe?n=1'), none = await open(s, '/maybe');
  same([none.status, none.text('#none')], [410, 'nothing at 0'], 'let .Some(x) = .. else { return markup }');
  await p.type('input', '12'); const a = p.text('b'); await p.type('input', '12x');
  same([a, p.text('b'), p.errors], ['one 12', 'one 0', []], 'the text of a field as a number');
  p.close(); none.close(); s.stop();
}
// which component of a file is its page
const which = app('which', {
  'ui/pages/Half.lynb': 'fn Few(v: u64) -> Node { <i>few {v}</i> }\nfn Half() -> Node { <main>half <Few v={3} /></main> }\n',
  'ui/pages/about-us.lynb': 'fn Us() -> Node { <i>us</i> }\nfn AboutUs() -> Node { <main>about <Us /></main> }\n',
  'ui/pages/teas/[id].lynb': 'fn Leaf(n: u64) -> Node { <i>leaf {n}</i> }\nfn Tea(id: u64) -> Node { <main>tea <Leaf n={id} /></main> }\n',
  'ui/pages/One.lynb': 'fn Other() -> Node { <p>the only one</p> }\n',
});
const w = await serve(which);
const said = async at => (await ask(w, at)).text.replace(/<title>.*?<\/title>/s, '').replace(/<[^>]*>/g, '').trim();
same([await said('/half'), await said('/about-us'), await said('/teas/4'), await said('/one')], ['half few 3', 'about us', 'tea leaf 4', 'the only one'], 'the page of a file is the component with its name, or the only one', w.log);
w.stop();
for (const [at, code, want] of [
  ['ui/pages/Two.lynb', 'fn A() -> Node { <p>a</p> }\nfn B() -> Node { <p>b</p> }\n', /none has its name.*Two/],
  ['ui/pages/[id].lynb', 'fn A() -> Node { <p>a</p> }\nfn B() -> Node { <p>b</p> }\n', /in the brackets/],
]) { const r = await run(['check', app('which-wrong', { [at]: code })]); check(r.code !== 0 && want.test(r.out), `${at} with two others`, r.out); }
done('pages');
