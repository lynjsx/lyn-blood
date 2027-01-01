// The HTML parser makes a <tbody> around rows that stand in a <table> without one, and ends a <p> before a <div>. A page is
// opened in jsdom, whose parser is a browser's, in each of six states and changed to the others: it must show what the server
// sends for that state.
import { app, ask, check, done, open, same, serve } from './lib.mjs';

const s = await serve(app('parser-changes', {
  'ui/pages/P.lynb': `fn Line(name: str) -> Node { <tr><td>{name}</td></tr> }
fn Cases(first: u64) -> Node {
    let at = state(first)
    let rows: Vec<str> = match at { 0 => ["a", "b", "c"], 1 => ["c", "b", "a"], 3 => ["b", "d"], 4 => ["d", "a", "b", "c"], _ => [] }
    let open = at % 2 == 0
    return (
        <main>
            <button id="s0" onClick={() => at = 0}>0</button>
            <button id="s1" onClick={() => at = 1}>1</button>
            <button id="s2" onClick={() => at = 2}>2</button>
            <button id="s3" onClick={() => at = 3}>3</button>
            <button id="s4" onClick={() => at = 4}>4</button>
            <button id="s5" onClick={() => at = 5}>5</button>
            <div id="cases">
            <table id="rows">{for r in rows { <tr key={r}><td>{r}</td></tr> }}</table>
            <table id="spaced">
              {for r in rows { <tr><td>{r}</td></tr> }}
            </table>
            <table id="components">{for r in rows { <Line name={r} /> }}</table>
            <table id="condition">{if open { <tr><td>x</td></tr> }}</table>
            <table id="condition-rows">{if open { <tr><td>x</td></tr> }}{for r in rows { <tr key={r}><td>{r}</td></tr> }}</table>
            <table id="head-row"><tr><th>H</th></tr>{for r in rows { <tr key={r}><td>{r}</td></tr> }}</table>
            <table id="last-row">{for r in rows { <tr key={r}><td>{r}</td></tr> }}<tr><td>L</td></tr></table>
            <table id="caption"><caption>C</caption>{for r in rows { <tr key={r}><td>{r}</td></tr> }}</table>
            <table id="condition-caption">{if open { <caption>C</caption> }}{for r in rows { <tr key={r}><td>{r}</td></tr> }}</table>
            <table id="thead">{if open { <thead><tr><th>H</th></tr></thead> }}{for r in rows { <tr key={r}><td>{r}</td></tr> }}</table>
            <table id="tfoot">{for r in rows { <tr key={r}><td>{r}</td></tr> }}{if open { <tfoot><tr><td>F</td></tr></tfoot> }}</table>
            <table id="either">{if open { <thead><tr><th>H</th></tr></thead> } else { <tr><td>x</td></tr> }}</table>
            <table id="columns">{for r in rows { <col class={r} /> }}<tr><td>1</td></tr></table>
            <table id="tbody"><tbody>{for r in rows { <tr key={r}><td>{r}</td></tr> }}</tbody></table>
            <div id="table">{if open { <table>{for r in rows { <tr key={r}><td>{r}</td></tr> }}</table> }}</div>
            <div><select id="options"><option>all</option>{for r in rows { <option key={r}>{r}</option> }}</select></div>
            <div id="p-div"><p>a {if open { <div>D</div> }} b</p></div>
            <div id="p-list"><p>{for r in rows { <p key={r}>{r}</p> }}</p></div>
            <div id="links"><a href="#1">a {if open { <a href="#2">D</a> }} b</a></div>
            <ul id="items"><li>a {if open { <li>D</li> }}</li><li>z</li></ul>
            </div>
        </main>
    )
}
fn P() -> Node { <div><Cases first={std.num.parse_u64(Request.query("at")) catch { _ => 0 }} /></div> }
`,
  'ui/pages/Broken.lynb': `fn Wrong() -> Node {
    let open = state(true)
    return <p onClick={() => open = !open}>{if open { <div>D</div> }}</p>
}
fn Cells() -> Node {
    let open = state(true)
    return <div onClick={() => open = !open}><table>{if open { <div>D</div> }}<tr><td>1</td></tr></table></div>
}
fn Broken() -> Node { <div><Wrong /><Cells /></div> }
`,
}));
/** What a visitor sees of an element: a table's rows by its parts, else the text */
function shown(el) {
  const text = list => Array.from(list, x => x.textContent.trim() || x.className).join(' '), table = el.nodeName === 'TABLE' ? el : el.querySelector('table');
  if (!table) return el.textContent.replace(/\s+/g, ' ').trim();
  const part = r => r.parentNode === table.tHead || r.parentNode === table.tFoot;
  return [text(table.caption ? [table.caption] : []), text(table.querySelectorAll('col')), text(table.tHead?.rows || []), text([...table.rows].filter(r => !part(r))), text(table.tFoot?.rows || [])].join(' | ');
}
const all = document => Object.fromEntries([...document.querySelectorAll('#cases [id]')].map(el => [el.id, shown(el)]));
const { JSDOM } = await import('jsdom');
const want = [];
for (let at = 0; at < 6; at++) want.push(all(new JSDOM((await ask(s, `/p?at=${at}`)).text).window.document));
same([want[0].rows, want[3]['condition-rows'], Object.keys(want[0]).length], [' |  |  | a b c | ', ' |  |  | b d | ', 20], 'the page as the server sends it');
for (let first = 0; first < 6; first++) {
  const p = await open(s, `/p?at=${first}`);
  for (let step = 0; step <= 6; step++) {
    const at = (first + step) % 6;
    if (step) await p.click(`#s${at}`);
    const got = all(p.window.document);
    for (const id in want[at]) same(got[id], want[at][id], `${id}, opened in state ${first}, step ${step}`);
  }
  same(p.errors.map(e => String(e).slice(0, 200)), [], `opened in state ${first}: no error`);
  p.close();
}
const p = await open(s, '/broken');
check(p.errors.length === 2 && /ended <p> before what is in it/.test(p.errors.join()) && /no a <div> directly in a <table>/.test(p.errors.join()), 'what HTML has no place for is said once each', p.errors.join('\n').slice(0, 600));
p.close();
await s.stop();
done('parser-changes');
