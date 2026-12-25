// What isn't right is refused when the app is built, with the line of the .lynb file: also in a handler, which Blood would never see
import { app, run, check, same, done } from './lib.mjs';

const page = (handler, more = '') => `struct Item { name: str, n: u64 }
struct User { name: str, password: str }
fn save(name: str) -> u64 fails { std.NotFound } { let l: Vec<u64> = [1]; l.remove(0)?; name.len() }
fn plain(n: u64) -> str { "$n" }
fn user() -> User { User { name: "a", password: "b" } }
${more}
fn Index() -> Node {
    let count = state(1)
    let text = state("")
    let items: Vec<Item> = state([])
    let u = user()
    return (
        <main>
            <button onClick={() => ${handler}}>{count}{text}{items.len()}{u.name}</button>
        </main>
    )
}
`;
const LINE = 14;
const cases = [
  ['count += 1', ''],
  ['{ text = plain(count); items.push(Item { name: text, n: count }); text = items[0].name; text = text }', ''],
  ['{ let n = save(text); count = n; save(text) }', ''],
  ['{ for i in items { if i.n > 2 { text = i.name } }; items = [] }', ''],
  ['{ items.remove(0); let first = items.remove(0)?; text = first.name }', ''],
  ['count = text', /u64|str/],
  ['count += 1.5', /./],
  ['count = missing', /missing/],
  ['text = plain("a")', /./],
  ['text = plain(count, 2)', /takes 1/],
  ['items.push(text)', /./],
  ['items[0].nam = "a"', /nam/],
  ['{ let i: i64 = count }', /./],
  ['u.name = "x"', /value of the server/],
  ['{ let x = u }', /password would go to the browser/],
  ['{ let l = [1.5, 0.5]; l.sort_by_key { x => x } }', /texts and whole numbers/],
  ['count = std.time.now()', /matter of the server|know/],
];
let i = 0;
for (const [handler, want] of cases) {
  const dir = app(`refused${i++}`, { 'ui/pages/Index.lynb': page(handler) });
  const r = await run(['check', dir]);
  if (want === '') same(r.code, 0, `taken: ${handler}`, r.out);
  else { check(r.code === 1 && want.test(r.out) && r.out.includes(`Index.lynb:${LINE}`), `refused: ${handler}`, r.out); if (process.env.LYN_SHOW) console.log(r.out); }
}
done('refused');
