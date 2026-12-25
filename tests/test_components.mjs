// Components in a part of the page that the browser draws: with state, handlers, values and markup of their own
import { app, serve, open, run, check, same, done } from './lib.mjs';

const dir = app('components', {
  'ui/components/Card.lynb': `struct Item { id: u64, name: str, price: f64 }

fn Card(title: str, n: u64 = 7, note: Option<str>, onPick: u64 -> (), onClose: () -> (), children: Node) -> Node {
    let open = state(false)
    let clicks = state(n)
    let double = clicks * 2
    return (
        <div class={if open { "card open" } else { "card" }}>
            <b>{title}</b>
            <button class="toggle" onClick={() => open = !open}>{double}</button>
            <button class="count" onClick={() => clicks += 1}>+</button>
            <button class="pick" onClick={() => onPick(clicks)}>pick</button>
            <button class="close" onClick={() => onClose()}>x</button>
            {if open { <i>open</i> }}
            {if note is .Some(t) { <u>{t}</u> }}
            {children}
        </div>
    )
}
/// One without a state, which leaves early
fn Tag(text: str) -> Node {
    if text == "" { return <s>none</s> }
    let long = "$text!"
    return <em>{long}</em>
}
/// One that draws itself
fn Tree(depth: u64) -> Node { <ul><li>{depth}</li>{if depth > 0 { <Tree depth={depth - 1} /> }}</ul> }
/// Of the server alone
fn Total() -> Node { <strong>{secret_total()}</strong> }
fn secret_total() -> u64 { 42 }
`,
  'ui/pages/Index.lynb': `fn items() -> Vec<ui.components.Item> { [ui.components.Item { id: 1, name: "Tea & <b>", price: 2.5 }, ui.components.Item { id: 2, name: "Milk", price: 1.0 }] }
fn double(n: u64) -> u64 { n * 2 }

fn Index() -> Node {
    let list = state(items())
    let picked = state(0)
    let depth = state(1u64)
    let label = "from the server"
    return (
        <main>
            <button id="add" onClick={() => list.push(ui.components.Item { id: 3, name: "Rice", price: 3.0 })}>add</button>
            <button id="turn" onClick={() => list.reverse()}>turn</button>
            <button id="deeper" onClick={() => depth += 1}>deeper</button>
            <p id="picked">{picked}</p>
            <section>{for t in list { <Card key={t.id} title={t.name} note={label} onPick={(n) => picked = double(n)} onClose={() => { for i in 0..list.len() { if list[i].id == t.id { list.remove(i)?; break } } }}><small>{t.price} {label}</small></Card> }}</section>
            <div id="tags"><Tag text={if picked > 0 { "$picked" } else { "" }} /></div>
            <div id="tree"><Tree depth={depth} /></div>
            <div id="total"><Total /></div>
        </main>
    )
}
`,
});
const s = await serve(dir);
const p = await open(s, '/');
same(p.status, 200, 'the page is there', s.log);
const before = p.bare(p.find('main'));
same(p.all('.card').length, 2, 'drawn by the server', s.log);
same([p.text('.card b'), p.text('.toggle'), p.text('.card u'), p.text('small')], ['Tea & <b>', '14', 'from the server', '2.5 from the server'], 'with what they get');
same(p.text('#tags'), 'none', 'one that leaves early');
same(p.errors, [], 'and taken over without a mistake');
await p.click('.toggle'); await p.click('.count');
same([p.all('.card.open').length, p.text('.toggle'), p.all('i').length], [1, '16', 1], 'each has a state of its own');
await p.click('#turn');
same([p.all('.card b').map(e => e.textContent), p.all('.card')[1].className], [['Milk', 'Tea & <b>'], 'card open'], 'which goes along when the list is turned');
await p.click(p.all('.pick')[1]);
await p.until(() => p.text('#picked') === '16', 'onPick with an answer of the server');
same(p.text('#tags'), '16!', 'a component that follows the state');
await p.click('#add');
same(p.all('.card b').map(e => e.textContent), ['Milk', 'Tea & <b>', 'Rice'], 'a new one');
await p.click(p.all('.toggle')[2]);
same(p.all('.card')[2].className, 'card open', 'works as well');
await p.click(p.all('.close')[0]);
same(p.all('.card b').map(e => e.textContent), ['Tea & <b>', 'Rice'], 'a handler without a value');
await p.click('#deeper');
same(p.text('#tree'), '210', 'one that draws itself');
same(p.text('#total strong'), '42', 'one of the server');
same(p.errors, [], 'no mistakes');
check(before.includes('Tea &amp; &lt;b&gt;'), 'the text of a visitor stays text', before);
p.close();
await s.stop();

const one = async (name, body, want) => {
  const d = app(name, { 'ui/pages/Index.lynb': `@auth fn total() -> u64 { 42 }
fn Total(n: u64) -> Node { <b>{total()} {n}</b> }
fn Pick(onPick: u64 -> ()) -> Node { <button onClick={() => onPick(1)}>x</button> }
fn Index() -> Node {
    let n = state(1)
    let text = state("")
    return <main>${body}{n}{text}</main>
}
` });
  const r = await run(['check', d]);
  check(r.code === 1 && want.test(r.out) && r.out.includes('Index.lynb:7'), `refused: ${body}`, r.out);
};
await one('server', '<Total n={n} />', /draws <Total> here.*runs on the server.*Index\.lynb:2/);
await one('noarrow', '<Pick onPick={n} />', /takes a handler/);
await one('type', '<Pick onPick={(v) => text = v} />', /expected `str`, found `u64`/);
await one('missing', '{if n > 1 { <Total /> }}', /needs n=/);
const names = app('names', { 'ui/pages/Index.lynb': `fn Pick(pick: u64 -> ()) -> Node { <button onClick={() => pick(1)}>x</button> }
fn Index() -> Node { let n = state(1); return <main>{n}<Pick pick={(v) => n = v} /></main> }
` });
const named = await run(['check', names]);
check(named.code === 1 && /onPick/.test(named.out) && named.out.includes('Index.lynb:1'), 'the name of a handler begins with on', named.out);
{ // <>..</> where the browser draws
  const s = await serve(app('fragments', { 'ui/pages/Index.lynb': `fn Box(on: bool) -> Node { if !on { return <></> }; return <><b>one</b>two<><i>three</i></></> }
fn Index() -> Node {
    let on = state(true)
    let n = state(1u64)
    return <main><button onClick={() => on = !on}>x</button><Box on={on} />{if on { <p>a<>b{n}</><><u>c</u></></p> }}</main>
}
` }));
  const p = await open(s, '/'), first = p.bare(p.find('main'));
  await p.click('button'); const off = p.bare(p.find('main')); await p.click('button');
  check(/<b>one<\/b>two<i>three<\/i>/.test(first) && /<p>ab1<u>c<\/u><\/p>/.test(first) && !/one|<p>/.test(off), 'fragments, drawn by the server and gone', `${first}\n${off}`);
  same([p.bare(p.find('main')), p.errors], [first, []], 'and the same again from the browser');
  p.close(); s.stop();
}
done('components');
