// let find = call(find_teas): what a page shows while a question is on its way, and that the newest question counts
import { app, serve, open, check, same, done, run, rpc } from './lib.mjs';

const dir = app('call', {
  'ui/pages/Index.lynb': `@derive(Eq)
struct Tea { id: u64, name: str }
struct Found { word: str, teas: Vec<Tea> }

fn find_teas(word: str, most: u64) -> Vec<Tea> fails { Refused } {
    if word == "bad" { fail Refused { text: "No <b>such</b> word", status: 409 } }
    let l: Vec<Tea> = []
    for i in 0..most { l.push(Tea { id: 9007199254740993 + i, name: "$word $i" }) }
    l
}
fn found(word: str) -> Found { Found { word: word.clone(), teas: [] } }
fn save() { }
fn broken(n: u64) -> u64 { let l: Vec<u64> = []; l[n] }
fn hidden() -> str { "not for a browser" }

fn Index() -> Node {
    let word = state("")
    let find = call(find_teas)
    let one = call(found, Found { word: "none", teas: [] })
    let saved = call(save)
    let bad = call(broken)
    let most = 2u64
    let many = find.data.len()
    return (
        <main>
            <input value={word} onInput={(e) => { word = e.target.value; find.run(word, most) }} />
            <ul>{for t in find.data { <li key={t.id}>{t.id} {t.name}</li> }}</ul>
            {if find.loading { <i>...</i> }}
            {if find.error != "" { <p role="alert">{find.error} {find.code}</p> }}
            <b id="s">{find.status} {many}</b>
            <b id="one">{one.data.word}</b><button id="ask" onClick={() => one.run("green")}>one</button>
            <b id="saved">{saved.status}</b><button id="save" onClick={() => { saved.run(); word = saved.status }}>save</button>
            <b id="bad">{bad.status} {bad.data}</b><button id="break" onClick={() => bad.run(7)}>break</button>
            <u id="why">{bad.error}</u><u>{hidden()}</u>
        </main>
    )
}
`,
});
const s = await serve(dir, { env: { APP_ENV: 'production', APP_KEY: '0123456789'.repeat(4) } });
const p = await open(s, '/');
same([p.text('#s'), p.all('li').length, p.text('#one'), p.text('#bad')], ['idle 0', 0, 'none', 'idle 0'], 'the server draws it before the first question', s.log);
await p.type('input', 'a');
await p.until(() => p.text('#s') === 'success 2', 'the answer');
same(p.all('li').map(e => e.textContent), ['9007199254740993 a 0', '9007199254740994 a 1'], 'it is shown, with its exact numbers');

// the first answer comes last
const real = p.window.fetch;
const held = [];
p.window.fetch = (...a) => { const r = real(...a); return new Promise(done => held.push(() => done(r))); };
await p.type('input', 'old');
await p.until(() => held.length === 1, 'the first question');
check(p.find('i') && p.text('#s') === 'loading 2', 'loading, with what was there before');
await p.type('input', 'new');
await p.until(() => held.length === 2, 'the second question');
held[1]();
await p.until(() => p.text('#s') === 'success 2', 'the second answer');
held[0]();
await p.idle(200);
same([p.all('li').map(e => e.textContent.split(' ')[1]), !!p.find('i')], [['new', 'new'], false], 'an answer to an older question is dropped');
p.window.fetch = real;

await p.type('input', 'bad');
await p.until(() => p.find('[role=alert]'), 'the failure');
same([p.text('[role=alert]'), p.all('li').length, p.text('#s')], ['No <b>such</b> word 409', 2, 'error 2'], 'what the server refuses is its error, as text');
await p.type('input', 'c');
await p.until(() => p.text('#s') === 'success 2' && !p.find('[role=alert]'), 'the error goes away');
await p.click('#ask');
await p.until(() => p.text('#one') === 'green', 'a struct');
await p.click('#save');
await p.until(() => p.text('#saved') === 'success' && p.find('input').value === 'success', 'a function without an answer, and the handler goes on when it is there');
await p.click('#break');
await p.until(() => p.text('#bad') === 'error 0', 'a function that stops');
check(p.text('#why').length > 5 && !/bounds|index/i.test(p.text('#why')), 'why it stopped stays on the server', p.text('#why'));
same((await rpc(s, 'ui.pages.hidden')).status, 404, 'a function that no call and no handler asks for stays closed');
p.close();
await s.stop();

// both in components that the browser draws
const cart = await serve(app('call_cart', {
  'ui/pages/Index.lynb': `struct Line { id: u64, count: u64 }
fn price(id: u64) -> u64 { id * 10 }

fn Row(id: u64, onGone: u64 -> ()) -> Node {
    let cart: Vec<Line> = context("cart", [])
    let ask = call(price)
    let n = cart.filter({ x => x.id == id }).len()
    return (
        <li>
            <b>{id} {n} {ask.data}</b>
            <button class="add" onClick={() => cart.push(Line { id, count: 1 })}>add</button>
            <button class="ask" onClick={() => ask.run(id)}>ask</button>
            <button class="gone" onClick={() => onGone(id)}>x</button>
        </li>
    )
}
fn Total() -> Node { let cart: Vec<Line> = context("cart", []); return <u>{cart.len()}</u> }
fn Index() -> Node {
    let ids: Vec<u64> = state([1, 2])
    return (
        <main>
            <ul>{for i in ids { <Row key={i} id={i} onGone={(g) => ids = ids.filter({ x => x != g })} /> }}</ul>
            <button id="more" onClick={() => ids.push(ids.len() + 1)}>more</button>
            <Total />
        </main>
    )
}
`,
}));
const c = await open(cart, '/'), rows = () => c.all('li b').map(e => e.textContent);
same(rows(), ['1 0 0', '2 0 0'], 'the server draws the rows', cart.log);
await c.click('li:nth-child(2) .add');
await c.click('#more');
await c.click('li:nth-child(3) .add');
await c.until(() => c.text('u') === '2', 'the cart of all of them');
same(rows(), ['1 0 0', '2 1 0', '3 1 0'], 'components in a list share a context, a new one too');
await c.click('li:nth-child(2) .ask');
await c.until(() => rows()[1] === '2 1 20', 'an answer');
same(rows(), ['1 0 0', '2 1 20', '3 1 0'], 'and each has a call of its own');
await c.click('li:nth-child(1) .gone');
same(rows(), ['2 1 20', '3 1 0'], 'which stays with its row');
same(c.errors, [], 'nothing went wrong');
c.close();
await cart.stop();

const wrong = async (body, text, what) => {
  const r = await run(['check', app('call_wrong', { 'ui/pages/Index.lynb': `struct Tea { id: u64 }
fn tea(id: u64) -> Tea { Tea { id } }
fn one() -> u64 { 1 }
fn Index() -> Node {
${body}
}
` })]);
  check(r.code !== 0 && r.out.includes(text), what, r.out);
};
await wrong('    let t = call(tea)\n    return <p>{t.data.id}</p>', 'Write what t.data is before the first answer', 'a struct needs a first value');
await wrong('    let t = call(one())\n    return <p>{t.data}</p>', 'call(...) takes the name of a server function', 'it takes a name');
await wrong('    let t = call(one)\n    t.run()\n    return <p>{t.data}</p>', 'that is for a handler', 'a component can\'t ask while it is drawn');
await wrong('    let t = call(one)\n    return <p onClick={() => t.run("x")}>{t.data}</p>', 'takes 0 values', 'too many values');
await wrong('    let t = call(tea, Tea { id: 0 })\n    return <p onClick={() => t.run("x")}>{t.data.id}</p>', 'Index.lynb:6', 'Blood checks the values');
done('call');
