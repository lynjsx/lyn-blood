// Middleware: a function that gets `next: Next` runs around every request, around an address, or around what names it
import { app, ask, check, done, open, rpc, run, same, serve } from './lib.mjs';

const doors = `/// around every request
@middleware
fn timing(next: Next) {
    Request.set("who", "Ada")
    next.run()
    let n = Request.get<u64>("asked") ?? 0
    Response.set_header("X-Took", "\${Response.status()} after $n")
}
@middleware("/staff/*")
fn shop_only(next: Next) fails { Refused } {
    if Request.header("X-Shop") != "tea" { fail Refused { text: "This shop is closed", status: 403 } }
    next.run()
}
@middleware("/staff/deep")
fn deeper(next: Next) { next.run(); Response.set_header("X-Order", "\${Response.header("X-Order")}deeper,") }
fn away(next: Next) { Page.redirect("/hello") }
fn nowhere(next: Next) { Page.not_found() }
fn silent(next: Next) { }
fn sold_out(next: Next) { Response.send("gone", "text/plain", 410) }
fn twice(next: Next) { next.run(); next.run(); Response.set_header("X-Order", "\${Response.header("X-Order")},twice") }
fn last(next: Next) { next.run(); Response.set_header("X-Order", "last"); Response.set_header("X-Length", "\${Response.body().len()}") }
fn all_or_none(next: Next) {
    Db.begin()
    next.run()
    if Response.status() < 400 { Db.commit() } else { Db.rollback() }
}
`;
const page = (name, what, notes = '') => `${notes}fn ${name}() -> Node { <main>${what}</main> }\n`;
const pages = {
  'lyn.json': JSON.stringify({ database: 'database/app.sqlite', auth: { table: 'users' } }),
  'database/migrations/001_start.sql': "CREATE TABLE users (id INTEGER PRIMARY KEY, email TEXT UNIQUE, password TEXT, role TEXT DEFAULT 'user');\nINSERT INTO users (id, email) VALUES (1, 'a@example.com');\nCREATE TABLE sold (what TEXT);",
  'app/doors.lynb': doors,
  'public/site.css': 'body{}',
  'ui/pages/Index.lynb': 'fn Index() -> Node { Request.set("asked", 7u64); return <main>{Request.get<str>("who") ?? "nobody"}</main> }\n',
  'ui/pages/Hello.lynb': page('Hello', 'Hello'),
  'ui/pages/staff/Index.lynb': page('Index', 'Staff room'),
  'ui/pages/staff/Deep.lynb': page('Deep', 'Deep room', '@middleware("last")\n'),
  'ui/pages/Staffing.lynb': page('Staffing', 'Staffing'),
  'ui/pages/Tea.lynb': page('Tea', 'Tea room', '@middleware("shop_only")\n'),
  'ui/pages/Away.lynb': page('Away', 'Never', '@middleware("away")\n'),
  'ui/pages/Nowhere.lynb': page('Nowhere', 'Never', '@middleware("nowhere")\n'),
  'ui/pages/Silent.lynb': page('Silent', 'Never', '@middleware("silent")\n'),
  'ui/pages/Gone.lynb': page('Gone', 'Never', '@middleware("sold_out")\n'),
  // a layout: what stands above it holds for every page in it
  'ui/pages/club/Layout.lynb': '@middleware("last")\nfn Layout(children: Node) -> Node { <div>Club: {children}</div> }\n',
  'ui/pages/club/Index.lynb': page('Index', 'Members', '@middleware("shop_only")\n'),
  'ui/pages/inside/Layout.lynb': '@auth\nfn Layout(children: Node) -> Node { <div>Inside: {children}</div> }\n',
  'ui/pages/inside/Index.lynb': 'fn Index() -> Node { Log.write("the page inside was made"); return <main>Members</main> }\n',
  'ui/pages/Order.lynb': `@middleware("shop_only")
fn price(what: str) -> str { "$what 4.50" }
fn open_price() -> str { Auth.login(1); "free" }
@middleware("all_or_none")
fn sell(what: str) -> u64 fails { Refused } {
    Db.run("INSERT INTO sold (what) VALUES (?)", what)
    if what == "nothing" { fail Refused { text: "There is nothing left" } }
    if what == "broken" { let l: Vec<u64> = []; return l[3] }
    Db.value<u64>("SELECT count(*) FROM sold", ()) ?? 0
}
@route("GET", "/api/price") @middleware("shop_only", "app.last")
fn api_price() -> str { price("api") }
@route("GET", "/api/gone") @middleware("sold_out")
fn api_gone() -> str { "never" }
@route("GET", "/api/away") @middleware("away")
fn api_away() -> str { "never" }
@route("GET", "/api/sent")
fn api_sent() -> str { Response.send("a,b\\n1,2\\n", "text/csv", 201); "never" }
@middleware("twice", "last")
fn Order() -> Node {
    let n = state("")
    return <button onClick={() => { n = price("a"); n = open_price(); n = "\${sell(n)}" }}>{n}</button>
}
`,
};

for (const env of [{}, { APP_ENV: 'production', APP_KEY: 'x'.repeat(40) }]) {
  const mode = env.APP_ENV || 'development', dir = app('middleware', pages);
  await run(['migrate', dir]);
  const s = await serve(dir, { env });
  let r = await ask(s, '/');
  check(r.status === 200 && r.text.includes('Ada'), `${mode}: a middleware hands a value on to the page`, r.text.slice(0, 300));
  same(r.headers['x-took'], '200 after 7', `${mode}: it adds a header when the answer is made, and reads what the page said`);
  r = await ask(s, '/nothing-here');
  same(r.headers['x-took'], '404 after 0', `${mode}: it runs around an address that isn't there`);
  check(!('x-took' in (await ask(s, '/site.css')).headers) && !('x-took' in (await ask(s, '/_lyn/health')).headers), `${mode}: not around files and /_lyn/health`);

  for (const at of ['/staff', '/staff/', '/staff/nobody', '//staff', '/%73taff', '/staff?a=1']) {
    r = await ask(s, at);
    check(r.status === 403 && !r.text.includes('Staff room') && r.text.includes('This shop is closed'), `${mode}: ${at} is refused by the middleware of /staff`, `${r.status} ${r.text.slice(0, 200)}`);
    same([/text\/html/.test(r.headers['content-type']), r.headers['x-took']], [true, '403 after 0'], `${mode}: ${at} is refused with a page, and what is further out sees it`);
  }
  const tea = { headers: { 'X-Shop': 'tea' } };
  check((await ask(s, '/staff', tea)).text.includes('Staff room'), `${mode}: /staff with what it asks for`);
  r = await ask(s, '/staff/deep', tea);
  same([r.status, r.headers['x-order']], [200, 'lastdeeper,'], `${mode}: the one of the longer address is further in, and the one that the page names innermost`);
  same((await ask(s, '/staffing')).status, 200, `${mode}: /staffing isn't below /staff`);

  same((await ask(s, '/tea')).status, 403, `${mode}: @middleware on a page refuses`);
  check((await ask(s, '/tea', tea)).text.includes('Tea room'), `${mode}: and lets through`);
  r = await ask(s, '/away');
  same([r.status, r.headers.location], [302, '/hello'], `${mode}: a middleware sends somewhere else`);
  r = await ask(s, '/nowhere');
  check(r.status === 404 && !r.text.includes('Never'), `${mode}: a middleware says that there is no such page`, `${r.status} ${r.text.slice(0, 200)}`);
  r = await ask(s, '/silent');
  check(r.status === 403 && !r.text.includes('Never'), `${mode}: one that doesn't go on and says nothing is a no`, r.status);
  r = await ask(s, '/gone');
  same([r.status, r.text, r.headers['content-type']], [410, 'gone', 'text/plain'], `${mode}: a middleware with an answer of its own`);
  r = await ask(s, '/order');
  same([r.status, r.headers['x-order']], [200, 'last,twice'], `${mode}: the first name is the outermost`);
  check(Number(r.headers['x-length']) > 100, `${mode}: a middleware reads the answer`, r.headers['x-length']);
  check(s.log.includes('called next.run() twice'), `${mode}: the log names a second next.run()`, s.log);

  r = await ask(s, '/club', tea);
  check(r.text.includes('Club: ') && r.text.includes('Members') && r.headers['x-order'] === 'last', `${mode}: a layout's middleware runs around the pages in it`, r.text.slice(0, 300));
  r = await ask(s, '/club');
  same([r.status, r.text.includes('Members')], [403, false], `${mode}: and the page's own inside of it`);
  r = await ask(s, '/inside');
  same([r.status, r.text.includes('Members'), s.log.includes('the page inside was made')], [401, false, false], `${mode}: @auth above a layout guards the pages in it, before they are made`);

  r = await rpc(s, 'ui.pages.price', ['tea']);
  check(r.text.includes('This shop is closed') && !r.text.includes('4.50'), `${mode}: @middleware on a function refuses`, r.text);
  check((await rpc(s, 'ui.pages.price', ['tea'], tea)).text.includes('tea 4.50'), `${mode}: and lets through`);
  r = await ask(s, '/_lyn/rpc', { method: 'POST', body: JSON.stringify({ batch: [{ fn: 'ui.pages.price', args: ['x'] }, { fn: 'ui.pages.open_price', args: [] }] }), headers: { 'Content-Type': 'application/json', 'X-Lyn-Rpc': '1' } });
  check(r.text.includes('free') && !r.text.includes('4.50'), `${mode}: of two calls in one request only its own is refused`, r.text);
  const sold = async what => { const x = (await rpc(s, 'ui.pages.sell', [what])).json; return x.ok ? x.result : x.error; };
  const all = []; for (const what of ['a', 'nothing', 'b', 'broken', 'c']) all.push(await sold(what));
  same([all[0], all[1], all[2], all[4]], [1, 'There is nothing left', 2, 3], `${mode}: a transaction around a function: what failed isn't kept`);
  same((await rpc(s, 'app.silent', [])).status, 404, `${mode}: a middleware can't be called from outside`);

  r = await ask(s, '/api/price');
  check(r.status === 403 && r.json?.error === 'This shop is closed', `${mode}: @middleware on an endpoint answers with JSON`, r.text);
  r = await ask(s, '/api/price', tea);
  same([r.status, r.json, r.headers['x-order']], [200, 'api 4.50', 'last'], `${mode}: and lets through`);
  same([(await ask(s, '/api/gone')).text, (await ask(s, '/api/away')).headers.location], ['gone', '/hello'], `${mode}: an endpoint's middleware with its own answer`);
  r = await ask(s, '/api/sent');
  same([r.status, r.text, r.headers['content-type']], [201, 'a,b\n1,2\n', 'text/csv'], `${mode}: Response.send in an endpoint`);
  const many = await Promise.all(Array.from({ length: 20 }, (_, i) => ask(s, '/tea', i % 2 ? tea : {})));
  same(many.map(m => m.status), many.map((_, i) => i % 2 ? 200 : 403), `${mode}: twenty at once don't mix`);

  const p = await open(s, '/order');
  await p.click('button');
  check(p.errors.join().includes('This shop is closed'), `${mode}: a refusal ends the handler in the browser, with its text`, p.errors);
  p.close();
  const shown = (await ask(s, '/_lyn/studio/api/middlewares', { headers: { 'X-Lyn-Studio': '1' } })).json;
  if (mode === 'production') check(!shown?.global, 'production: Studio tells nobody');
  else {
    same(shown.global, ['app.timing', 'app.shop_only for /staff', 'app.deeper for /staff/deep'], 'Studio lists those around every request');
    check(shown.builtin.some(b => b.name === 'app.sold_out' && b.usage === '@middleware("app.sold_out")'), 'and all that have a name', shown.builtin);
  }
  await s.stop();
}

// ---- what is wrong is said when the app is built ----
const wrong = async (files, text, what) => { const r = await run(['check', app('middleware_wrong', { ...pages, ...files })]); check(r.code !== 0 && text.test(r.out), what, r.out); };
await wrong({ 'ui/pages/Typo.lynb': page('Typo', 'x', '@middleware("shop_onyl")\n') }, /Typo\.lynb:1: There is no middleware "shop_onyl"/, 'a name that is nobody\'s: the app doesn\'t start');
await wrong({ 'ui/pages/Typo.lynb': page('Typo', 'x', '@middleware\n') }, /Typo\.lynb:1: @middleware takes the names/, 'no name');
await wrong({ 'ui/pages/Typo.lynb': page('Typo', 'x', '@middleware("price")\n') }, /There is no middleware "price"/, 'a function that isn\'t one');
await wrong({ 'app/more.lynb': '@middleware("staff")\nfn more(next: Next) { next.run() }\n' }, /more\.lynb:1: more is a middleware. Write @middleware to have it around every request/, 'an address without its /');
await wrong({ 'app/more.lynb': 'fn more(next: Next) -> bool { next.run(); true }\n', 'ui/pages/Typo.lynb': page('Typo', 'x', '@middleware("more")\n') }, /more is a middleware: it gives nothing back|There is no middleware "more"/, 'one that gives something back');
await wrong({ 'ui/pages/Part.lynb': 'fn Part() -> Node { <main><Piece /></main> }\n@middleware("shop_only")\nfn Piece() -> Node { <b>x</b> }\n' }, /Part\.lynb:[23]: @middleware runs around pages/, 'a component inside of a page');
await wrong({ 'app/other/doors.lynb': 'fn silent(next: Next) { }\n', 'ui/pages/Typo.lynb': page('Typo', 'x', '@middleware("silent")\n') }, /There is no middleware "silent".*namespace/, 'a name that is there twice');
await wrong({ 'ui/pages/Typo.lynb': page('Typo', 'x', '@middleware("away") @middleware("last")\n') }, /stands here twice/, 'two marks');
done('middleware');
