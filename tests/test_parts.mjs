// What a page is made of: components, lists, enums, values of the server in the browser's code, numbers, and what stays on the server
import { app, serve, ask, open, check, same, done, rpc } from './lib.mjs';

const dir = app('parts', {
  'ui/components/Panel.lynb': `fn Panel(title: str, big: bool = false, children: Node) -> Node {
    let shown = state(true)
    return (
        <section class={if big { "big" } else { "small" }}>
            <h2>{title}</h2>
            <button class="fold" onClick={() => shown = !shown}>fold</button>
            {if shown { <i>open</i> } else { <i>shut</i> }}
            {children}
        </section>
    )
}
`,
  'ui/pages/Index.lynb': `enum Way { Bus, Car { seats: u64 }, Other(str, f64) }
struct Person { id: u64, name: str, email: str, password: str, tags: Vec<str> }
struct Line { text: str, done: bool, n: u64 }

fn people() -> Vec<Person> {
    let l: Vec<Person> = [
        Person { id: 1, name: "Ann </script> & Co", email: "ann@example.com", password: "pw-ann", tags: ["a", "b"] },
        Person { id: 2, name: "Bob", email: "bob@example.com", password: "pw-bob", tags: [] },
    ]
    l
}
fn is_admin() -> bool { false }
fn salary() -> str { "SECRET-SALARY" }
fn hello(id: u64, way: Way, lines: Vec<Line>) -> str {
    let w: str = match way { .Bus => "bus", .Car { seats } => "car $seats", .Other(s, f) => "$s $f" }
    let t: str = ""
    for l in lines { t.push(" \${l.text}:\${l.done}:\${l.n}") }
    "$id $w$t"
}
fn next_way(n: u64) -> Way { if n == 0 { .Bus } else if n == 1 { .Car { seats: 18446744073709551615 } } else { .Other("x\\"y", 2.0) } }

fn Index() -> Node {
    let picked = state(0u64)
    let open = state(false)
    let way: Way = state(.Bus)
    let lines: Vec<Line> = state([])
    let text = state("")
    let said = state("")
    let big = state(9007199254740990u64)
    let part = state(0.1)
    let all = people()
    let admin = is_admin()
    let limit: u64 = 2
    let best: Option<str> = .Some("best")
    let left = limit - lines.len()

    return (
        <main>
            <ul id="people">
                {for p in all {
                    <li key={p.id} class={if picked == p.id { "on" } else { "" }}>
                        {p.name} {p.tags.len()}
                        <button onClick={() => picked = p.id}>pick</button>
                        {if admin { <em>{p.email}</em> }}
                    </li>
                }}
            </ul>
            <p id="picked">{picked}</p>
            <button id="open" onClick={() => open = !open}>open</button>
            {if open && admin { <b id="salary">{salary()}</b> }}
            {if open { <b id="best">{if best is .Some(b) { b } else { "none" }}</b> }}

            <button id="way" onClick={() => way = match way { .Bus => .Car { seats: 4 }, .Car { .. } => .Other("t", 1.5), .Other(_, _) => .Bus }}>way</button>
            <p id="shows">{match way {
                .Bus => <b>bus</b>
                .Car { seats } => <b>car {seats}</b>
                .Other(s, f) => <b>{s} {f}</b>
            }}</p>
            <button id="ask" onClick={() => { let w = next_way(picked); way = w; said = hello(picked, w, lines) }}>ask</button>
            <p id="said">{said}</p>

            <input value={text} onInput={(e) => text = e.target.value} />
            <button id="add" disabled={text == "" || lines.len() >= limit} onClick={() => { lines.push(Line { text: text, done: false, n: big }); text = "" }}>add</button>
            <ol>{for l in lines { <li class={if l.done { "done" } else { "" }}>{l.text}</li> }}</ol>
            <button id="tick" onClick={() => { for i in 0..lines.len() { lines[i].done = !lines[i].done } }}>tick</button>
            <button id="drop" onClick={() => lines.remove(0)}>drop</button>
            <p id="left">{left} left</p>

            <p id="big">{big}</p>
            <button id="up" onClick={() => big += 1}>up</button>
            <button id="huge" onClick={() => big = big * 3000}>huge</button>
            <p id="part">{part} {part * 3.0}</p>
            <button id="grow" onClick={() => part = part + 0.2}>grow</button>
            <Panel title="Inside" big={true}><u>kids</u><Panel title="Deep"><s>deep</s></Panel></Panel>
        </main>
    )
}
`,
});
const s = await serve(dir);
const p = await open(s, '/');
same(p.status, 200, 'the page is there', s.log);
const raw = (await ask(s, '/')).text;

// what stays on the server
for (const w of ['pw-ann', 'ann@example.com', 'SECRET-SALARY']) check(!raw.includes(w), `${w} is not in the page: only code that can't run now reads it`);
const state = JSON.parse(raw.match(/data-pe-state="c1">([^]*?)<\/script>/)?.[1] ?? '{}');
check(!JSON.stringify(state).includes('tags'), 'of a list only what is read goes along', JSON.stringify(state));
check(!raw.includes('Ann </script>'), 'a value can end no script');

same(p.text('#people li b, #people li').replace(/\s+/g, ' ').trim(), 'Ann </script> & Co 2pick', 'a list of the server');
await p.click('#people li:nth-child(2) button');
same(p.text('#picked'), '2', 'a handler in a list has its own line');
same(p.find('#people li:nth-child(2)').className, 'on', 'an attribute follows');
await p.click('#open');
check(!p.find('#salary'), "what the server's condition rules out isn't drawn");
same(p.text('#best'), 'best', 'an Option of the server');

await p.click('#way');
same(p.text('#shows'), 'car 4', 'match on an enum');
await p.click('#way');
same(p.text('#shows'), 't 1.5', 'an enum with values');
await p.click('#way');
same(p.text('#shows'), 'bus', 'and back');

check(p.find('#add').disabled, 'disabled follows');
for (const t of ['one', 'two']) { await p.type('input', t); await p.click('#add'); }
same(p.text('ol'), 'onetwo', 'a list that is state');
check(p.find('#add').disabled, 'the limit of the server counts');
same(p.text('#left'), '0 left', 'what is computed of it');
await p.click('#tick');
same(p.find('ol li').className, 'done', 'a field of a line');
await p.click('#drop');
same(p.text('ol'), 'two', 'remove');

await p.click('#ask');
same(p.text('#said'), '2 x"y 2.0 two:true:9007199254740990', 'structs, enums and lists go to the server, and come back');
await p.click('#people li:nth-child(1) button'); await p.click('#ask');
same(p.text('#shows'), 'car 18446744073709551615', 'the largest u64 comes exactly');
same(p.text('#said'), '1 car 18446744073709551615 two:true:9007199254740990', 'and goes back exactly');

await p.click('#up'); await p.click('#up'); await p.click('#up');
same(p.text('#big'), '9007199254740993', 'beyond 2^53 every number is there');
same(p.errors, [], 'no errors so far');
await p.click('#huge');
check(p.errors.length === 1 && /Overflow/.test(p.errors[0]), 'an overflow is an error, not another number', p.errors);
same(p.text('#big'), '9007199254740993', 'and the state stays');
same(p.text('#part'), '0.1 0.30000000000000004', 'an f64 as Blood writes it');
await p.click('#grow');
same(p.text('#part'), '0.30000000000000004 0.9000000000000001', 'the same in the browser');

same([...p.window.document.querySelectorAll('section')].map(x => x.className), ['big', 'small'], 'components, one in the other');
await p.click('section section .fold');
same([...p.window.document.querySelectorAll('section > i')].map(x => x.textContent), ['open', 'shut'], 'each has a state of its own');
same(p.text('section section s'), 'deep', 'what stands between the tags');
p.close();
same((await rpc(s, 'ui.pages.salary', [])).status, 404, 'a function that only markup of the server uses is not reachable');
await s.stop();
done('parts');
