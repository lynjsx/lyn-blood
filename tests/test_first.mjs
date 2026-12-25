// The page of the introduction, from the source to clicks in the browser, with the server's answers
import fs from 'node:fs';
import { app, serve, open, check, same, done, rpc } from './lib.mjs';

const dir = app('first', { 'ui/pages/Tickets.lynb': `
struct Ticket { id: u64, name: str }

fn open_tickets() -> Vec<Ticket> {
    let l: Vec<Ticket> = [Ticket { id: 1, name: "Row 1 & 2" }, Ticket { id: 2, name: "Balcony" }]
    l
}

fn order_tickets(quantity: u64) -> str { "\$quantity tickets ordered" }

fn Tickets() -> Node {
    let quantity = state(2)
    let answer = state("")
    let label = if quantity > 1 { "tickets" } else { "ticket" }

    return (
        <main>
            <b>{quantity}</b> {label}
            <button id="more" onClick={() => quantity += 1}>more</button>
            <button id="less" onClick={() => quantity -= 1}>less</button>
            <input value={answer} onInput={(e) => answer = e.target.value} />
            <button id="order" onClick={() => answer = order_tickets(quantity)}>Order</button>
            {if answer != "" { <p>{answer}</p> }}
            <ul>{for t in open_tickets() { <li key={t.id}>{t.name}</li> }}</ul>
        </main>
    )
}
` });
const s = await serve(dir);
const p = await open(s, '/tickets');
same(p.status, 200, 'the page is there: its file is its address');
same(p.bare(p.find('main')).replace(/\s+/g, ' '), '<b>2</b> tickets<button id="more">more</button><button id="less">less</button><input><button id="order">Order</button><ul><li>Row 1 &amp; 2</li><li>Balcony</li></ul>', 'what the server draws');
await p.click('#more');
same(p.text('b'), '3', 'a click changes the state');
await p.click('#less'); await p.click('#less');
check(/^\s*1 ?ticket(?!s)/.test(p.text('main').trim()), 'what is made of the state follows it', p.text('main'));
check(!p.find('main p'), 'the paragraph is not there yet');
await p.type('input', 'typed');
same(p.text('main p'), 'typed', 'a field changes the state, and the if shows it');
await p.click('#order');
same(p.text('main p'), '1 tickets ordered', 'the answer of the server function');
same(p.find('input').value, '1 tickets ordered', 'the field follows');
await p.type('input', '');
check(!p.find('main p'), 'and it goes away');
same(p.errors, [], 'no errors so far');
p.close();

// only what the browser's code calls can be called
same((await rpc(s, 'ui.pages.order_tickets', [7])).json, { ok: true, result: '7 tickets ordered' }, 'the call as it is on the wire');
same((await rpc(s, 'ui.pages.open_tickets', [])).status, 404, 'a function that only the server calls is not there for others');
same((await rpc(s, 'ui.pages.Tickets', [])).status, 404, 'neither is a component');
for (const bad of ['x', -1, 1.5, null, [1], '18446744073709551616']) same((await rpc(s, 'ui.pages.order_tickets', [bad])).status, 422, `${JSON.stringify(bad)} is no u64`);
same((await rpc(s, 'ui.pages.order_tickets', ['18446744073709551615'])).json, { ok: true, result: '18446744073709551615 tickets ordered' }, 'the largest u64 arrives as it is');

// a mistake has its place in the .lynb file, whoever finds it
const mistakes = app('mistakes', { 'ui/pages/A.lynb': 'fn helper(n: u64) -> str { n.nope() }\n\nfn A() -> Node {\n    let n = state(1)\n    return (<p>{helper(2)}{n}</p>)\n}\n' });
const { run } = await import('./lib.mjs');
const r = await run(['check', mistakes]);
check(r.code !== 0 && /A\.lynb:1\b/.test(r.out) && /nope/.test(r.out), "Blood's own message at its place", r.out);
fs.writeFileSync(`${mistakes}/ui/pages/A.lynb`, 'fn A() -> Node {\n    let n = state(1)\n    return (<p>{n}</b>)\n}\n');
const q = await run(['check', mistakes]);
check(q.code !== 0 && /A\.lynb:3\b/.test(q.out) && /<\/b>/.test(q.out), "Lyn's message at its place", q.out);
await s.stop();
done('first');
