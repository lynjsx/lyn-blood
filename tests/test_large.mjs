// What an app itself makes may be large: only what a visitor sends has a limit
import { app, serve, ask, open, check, same, done } from './lib.mjs';

const dir = app('large', {
  'ui/pages/Index.lynb': `struct Item { id: u64, name: str }

fn items(many: u64) -> Vec<Item> {
    let l: Vec<Item> = []
    for i in 0..many { l.push(Item { id: i, name: "a name that is long enough to fill a line of its own, number $i" }) }
    l
}
fn length(l: Vec<Item>) -> u64 { l.len() }
fn Index() -> Node {
    let l = state(items(40000))
    let said = state("")
    return (
        <main>
            <h1>{l.len()}</h1>
            <button id="more" onClick={() => l = items(50000)}>more</button>
            <button id="send" onClick={() => said = "\${length(l)}"}>send</button>
            <p id="said">{said}</p>
            <Last items={l} />
        </main>
    )
}
fn Last(items: Vec<Item>) -> Node {
    let n = state(0)
    <p id="last" onClick={() => n += 1}>{items[items.len() - 1].name} {n}</p>
}
`,
  'app/keep.lynb': `struct Big { text: str }
fn big() -> str { "0123456789".repeat(200000) }

@route("GET", "/api/cache") @public
fn cache() -> u64 { Cache.set("big", big(), 60); (Cache.get<str>("big") ?? "").len() }
@route("GET", "/api/session") @public
fn session() -> u64 { let had = (Session.get<str>("big") ?? "").len(); Session.set("big", big()); had }
@route("GET", "/api/file") @public
fn file() -> u64 { Storage.put("big.txt", big()); (Storage.get("big.txt") ?? "").len() }
@job("big")
fn count(b: Big) { Cache.set("counted", b.text.len(), 60) }
@route("GET", "/api/job") @public
fn job() -> bool { Queue.add("big", app.Big { text: big() }); true }
@route("GET", "/api/counted") @public
fn counted() -> u64 { Cache.get<u64>("counted") ?? 0 }
@route("GET", "/api/text") @public
fn text() -> str { big() }
`,
}, { database: 'database/app.sqlite', sources: ['ui', 'app'] });
const s = await serve(dir);
const p = await open(s, '/');
same(p.text('h1'), '40000', 'a state of 4 MB in the page', s.log);
check(p.text('#last').includes('number 39999'), 'and as a property', p.text('#last'));
await p.click('#more');
same(p.text('h1'), '50000', 'the answer of a function', p.errors.join() + s.log);
check(p.text('#last').includes('number 49999'), 'the part that shows it', p.text('#last'));
await p.click('#send');
same([p.text('#said'), p.errors.some(e => /413/.test(e))], ['', true], 'a visitor sends 1 MB at most', p.errors.join() + s.log);
p.close();
const get = async (u, cookie = '') => ask(s, u, { cookie });
same((await get('/api/cache')).json, 2000000, 'Cache');
const first = await get('/api/session');
same((await get('/api/session', first.cookie)).json, 2000000, 'Session', s.log);
same((await get('/api/file')).json, 2000000, 'Storage');
same((await get('/api/text')).json?.length, 2000000, 'a text for an address');
await get('/api/job');
let n = 0;
for (let i = 0; i < 100 && !(n = (await get('/api/counted')).json); i++) await new Promise(r => setTimeout(r, 100));
same(n, 2000000, 'a job', s.log);
await s.stop();
done('large');
