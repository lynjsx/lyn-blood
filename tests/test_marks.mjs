// A guard that is written wrongly would guard nothing: each such mark is a mistake at its line
import { app, run, serve, ask, check, same, done } from './lib.mjs';

const page = (mark, fn = 'fn f(n: u64) -> u64 { n + 1 }', name = 'marks', on = '') => app(name, { 'ui/pages/Index.lynb': `struct A { n: u64 }
${mark}
${fn}
${on}
fn Index() -> Node { let n = state(1u64); return <button onClick={() => n = f(n)}>{n}</button> }
` });
for (const m of ['@auth', '@auth("admin")', '@auth("admin", "staff")', '@permission("a.b")', '@rate_limit("5/60s")', '@rate_limit("5/2m")', '@public', '@route("GET", "/x")', '@route("/x")', '@job', '@job("f")', '@schedule("*/5 1-3,7 * 1 0")', '@service("billing")', '@auth @rate_limit("1/1h")', '@inline'])
  { const r = await run(['check', page(m)]); same(r.code, 0, m, r.out); }
for (const [m, want] of [
  ['@role("admin")', /write @auth\("admin"\)/], ['@authh', /doesn't know @authh/], ['@Auth', /doesn't know @Auth/],
  ['@auth(role: "admin")', /takes no names/], ['@auth(admin)', /in quotes/], ['@auth("")', /takes roles/], ['@auth(1)', /takes roles/], ['@auth @auth("admin")', /twice/],
  ['@permission', /takes one text/], ['@permission("a", "b")', /takes one text/], ['@permission(key: "a")', /takes no names/],
  ['@rate_limit', /how many/], ['@rate_limit(5)', /how many/], ['@rate_limit("5")', /how many/], ['@rate_limit("0/60s")', /how many/], ['@rate_limit("5/60")', /how many/], ['@rate_limit("ten/60s")', /how many/],
  ['@route("/x", "GET")', /a method and an address/], ['@route("get", "/x")', /a method and an address/], ['@route', /a method and an address/],
  ['@schedule("nonsense")', /minute, hour/], ['@schedule("61 * * * *")', /minute, hour/], ['@schedule("* * * *")', /minute, hour/], ['@schedule("* * 0 * *")', /minute, hour/],
  ['@job(5)', /name of the job/], ['@service', /name of the service/], ['@boot', /gets nothing/], ['@admin(titel: "x")', /doesn't know titel/], ['@admin("x")', /by name/], ['@admin(type: table)', /in quotes/],
  ['@gate("a")', /isn't there yet/], ['@middleware', /takes the names of functions/],
]) { const r = await run(['check', page(m)]); check(r.code !== 0 && want.test(r.out) && /Index\.lynb:2/.test(r.out), `${m} is refused`, r.out); }
let r = await run(['check', page('', undefined, 'marks', '@route("GET", "/x")')]);
check(r.code !== 0 && /Index is a component/.test(r.out), 'a component is no endpoint', r.out);
r = await run(['check', page('@auth', 'struct B { n: u64 }\nfn f(n: u64) -> u64 { n }')]);
check(r.code !== 0, '@auth above a struct', r.out);
r = await run(['check', app('marks-plain', { 'app/a.blood': 'namespace app\n@auth\npub fn a(n: u64) -> u64 { n }\n', 'ui/pages/Index.lynb': 'fn Index() -> Node { let n = state(1u64); return <button onClick={() => n = app.a(n)}>{n}</button> }\n' }, { sources: ['ui', 'app'] })]);
check(r.code !== 0, '@auth in a .blood file, where Lyn takes nothing away', r.out);

// the time of a limit counts, not only the number
const s = await serve(app('marks-rate', { 'ui/pages/Index.lynb': `@rate_limit("2/2s")
@route("GET", "/two")
fn two() -> u64 { 2 }
@rate_limit("2/1h")
@route("GET", "/hour")
fn hour() -> u64 { 2 }
fn Index() -> Node { <p>x</p> }
` }));
const get = async at => (await ask(s, at)).status;
same([await get('/two'), await get('/two'), await get('/two')], [200, 200, 429], 'two in two seconds');
r = await ask(s, '/hour'); await get('/hour'); r = await ask(s, '/hour');
check(r.status === 429 && +r.headers['retry-after'] > 3000, 'two in an hour: the wait is as long as the mark says', JSON.stringify(r.headers));
await new Promise(d => setTimeout(d, 2100));
same(await get('/two'), 200, 'and after them again');
s.stop();
done('marks');
