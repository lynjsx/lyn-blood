// What nobody has to write in a function of a .lynb file; `lynb build`, and a process for each service
import fs from 'node:fs';
import path from 'node:path';
import { TMP, app, serve, ask, open, run, check, same, done } from './lib.mjs';

const dir = app('functions', {
  'app/shop/shop.lynb': `enum Kind { Tea, Mug, Other }
struct Row { id: u64, name: str, kind: Kind, tags: Vec<str> }
struct Page_ { title: str, rows: Vec<Row>, first: Option<Row> }

fn row(id: u64, name: str, tags: Vec<str>) -> Row { Row { id, name, kind: if name == "Mug" { .Mug } else { .Tea }, tags } }
fn page(title: str, rows: Vec<Row>) -> Page_ { Page_ { title, rows, first: if rows.is_empty() { .None } else { .Some(rows[0]) } } }
fn named(rows: Vec<Row>, part: str) -> Vec<Row> {
    let out: Vec<Row> = []
    for r in rows { if r.name.contains(part) { out.push(r) } }
    out
}
fn names(rows: Vec<Row>) -> Vec<str> { rows.map { r => r.name } }
fn first_tag(r: Row) -> str { if r.tags.len() > 0 { r.tags[0] } else { r.name } }
fn same_(x: str) -> str { x }
fn by_id(rows: Vec<Row>, id: u64) -> Option<Row> { for r in rows { if r.id == id { return .Some(r) } }; .None }
fn or_other(r: Option<Row>, other: str) -> str { match r { .Some(x) => x.name, .None => other } }
fn longest(a: str, b: str) -> str { let best: str = ""; if a.len() > b.len() { best = a } else { best = b }; best }
fn pair(a: str, b: str) -> (str, str) { (b, a) }

test "values are kept without a word about it" {
    let rows: Vec<Row> = [row(1, "Green tea", ["a", "b"]), row(2, "Mug", [])]
    assert rows[1].kind == .Mug
    let p = page("All", rows)
    assert p.title == "All" && p.rows.len() == 2
    assert named(rows, "tea").len() == 1
    assert names(rows)[1] == "Mug"
    assert first_tag(rows[0]) == "a" && first_tag(rows[1]) == "Mug"
    assert same_("x") == "x"
    assert or_other(by_id(rows, 2), "none") == "Mug" && or_other(by_id(rows, 3), "none") == "none"
    assert longest("ab", "a") == "ab"
    assert pair("a", "b").0 == "b"
}
`,
  'app/pay/pay.lynb': `@service("billing")
fn charge(cents: u64) -> str { "charged $cents by \${Env.get("LYN_SERVICE")}" }
`,
  'ui/pages/Index.lynb': `fn Index() -> Node {
    let said = state("")
    return <main><p>{said}</p><button onClick={() => said = app.pay.charge(5)}>pay</button></main>
}
`,
}, { sources: ['app', 'ui'] });
let r = await run(['test', dir]);
check(r.code === 0 && /1 passed, 0 failed/.test(r.out), 'functions without .clone()', r.out);

r = await run(['build', dir]);
check(r.code === 0, 'lynb build', r.out);
const dist = path.join(dir, 'dist'), files = fs.readdirSync(dist, { recursive: true }).map(String);
check(!files.some(f => /\.(lynb|blood)$/.test(f)), 'the folder has no source', files.join(' '));
const moved = path.join(TMP, 'moved');
fs.rmSync(moved, { recursive: true, force: true });
fs.cpSync(dist, moved, { recursive: true });
let s = await serve(moved, { env: { PATH: '/usr/bin:/bin', LYN_BLOOD: '/nowhere', APP_ENV: 'production', APP_KEY: 'zq8f3nVx0LwT7pRk2HsYb5JcEu9GmDa1' } });
let p = await open(s, '/');
await p.click('button');
await p.until(() => p.text('p').startsWith('charged 5'), 'the folder runs without Blood');
same(p.errors, [], 'without a mistake', s.log);
p.close();
same((await ask(s, '/_lyn/studio')).status, 404, 'and without Lyn Studio');
await s.stop();

r = await run(['split:plan', dir]);
check(r.code === 0 && r.out.includes('billing'), 'split:plan', r.out);
s = await serve(dir, { args: ['--split'] });
p = await open(s, '/');
await p.click('button');
await p.until(() => p.text('p') !== '', 'serve --split');
same([p.text('p'), p.errors], ['charged 5 by billing', []], 'the service has a process of its own', s.log);
p.close();
await s.stop();
done('functions');
