// The same line of Blood on the server and in the browser: the same text comes out, or both stop. Every line below is compiled
// twice from one source, once as a function of the server, once as a handler.
import { app, serve, open, check, same, done } from './lib.mjs';

const INTS = {
  u64: ['0', '1', '2', '7', '63', '64', '255', '4294967296', '9007199254740991', '9007199254740992', '9007199254740993', '18446744073709551615'],
  i64: ['0', '1', '-1', '2', '-7', '63', '9007199254740991', '-9007199254740992', '9007199254740993', '9223372036854775807', '-9223372036854775808'],
  u32: ['0', '1', '3', '31', '65537', '4294967295'], i32: ['0', '1', '-1', '-5', '31', '46341', '2147483647', '-2147483648'],
  u8: ['0', '1', '7', '16', '200', '255'], i8: ['0', '1', '-1', '-3', '100', '127', '-128'],
  u16: ['0', '1', '300', '65535'], i16: ['0', '-1', '200', '32767', '-32768'],
};
const FLOATS = ['0.0', '-0.0', '1.0', '0.1', '0.2', '-2.5', '3.0', '1e15', '1e16', '1.2345678901234567e17', '9007199254740993.0', '0.001', '0.0001', '0.00001', '0.000012345', '0.0000001', '1e-7', '1e21', '1e300', '5e-324', '123456.789', '100.0', '1e22', '123456789012345680.0'];
const TEXTS = ['', 'abc', 'abd', ' a b\t', 'äöü', '日本語', 'a,b,,c', '😀x', 'line\nnext\n', '\\"$', 'ab ab ab', 'CAFÉ Zoé K', '\u00a0x\u00a0', '\uffff', '😀'];
const IOPS = ['a + b', 'a - b', 'a * b', 'a / b', 'a % b', 'a & b', 'a | b', 'a ^ b', 'a << b', 'a >> b', 'a < b', 'a <= b', 'a > b', 'a >= b', 'a == b', 'a != b', 'a + b * 2', '(a - b) / 2 + 1', 'if a > b { a } else { b }', 'std.num.min(a, b)', 'std.num.max(a, b)'];
const casts = own => ['u8', 'i8', 'u16', 'i16', 'u32', 'i32', 'u64', 'i64'].filter(t => t !== own).map(t => `a.to_${t}()`);
const FOPS = ['a + b', 'a - b', 'a * b', 'a / b', 'a < b', 'a >= b', 'a == b', 'a != b', 'a', '-a', 'a * 3.0 - b / 7.0', 'std.num.min(a, b)', 'std.num.max(a, b)'];
const SOPS = ['a.len()', 'a.is_empty()', 'std.text.ascii_lower_str(a)', 'std.text.ascii_upper_str(a)', 'a.contains(b)', 'a.starts_with(b)', 'a.ends_with(b)', 'a == b', 'a != b', 'a < b', 'a >= b', 'a.trim()', 'a.replace("a", b)', 'a.replace(b, "-")', 'a[0..1]', 'a[1..]', 'a[..a.len()]', 'a[1..3]', 'a.byte(0)', 'a.split(",").len()', 'a.lines().len()'];
// whole pieces: `out` is what is compared
const NUMBERS = ['0', '7', '+7', '-7', '-0', '007', '', ' 1', '1 ', '1x', '+', '-', '--1', '1.5', '18446744073709551615', '18446744073709551616', '9223372036854775807', '-9223372036854775808', '9223372036854775808', '9007199254740993', '1e3', '1E+3', '1e', '.5', '5.', '.', '-.5', '1_000', '0x10', 'inf', 'NaN', 'Infinity', 'INF', '-inf', '+infinity', '-nan', 'infi', '1e400', '1e-400', '١', '0.1'];
const PIECES = [
  ...NUMBERS.flatMap(t => ['text.parse_u64', 'text.parse_i64', 'num.parse_i64', 'num.parse_f64'].map(f => `let n = std.${f}(${JSON.stringify(t)}) catch { _ => ${f.endsWith('f64') ? '99.0' : '99'} }; out = "$n"`)),
  'let l: Vec<u64> = [3, 1, 2]; l.push(9); l[0] = 5; out = "${l[0]}${l.len()}"',
  'let l: Vec<u64> = [3, 1, 2]; let m = l.clone(); m[1] = 7; out = "${l[1]} ${m[1]}"',
  'let l: Vec<u64> = [3]; out = "${l[1]}"',
  'let l: Vec<u64> = []; for i in 0..5u64 { if i == 3 { continue }; l.push(i * i) }; for x in l { out.push("$x,") }',
  'let l: Vec<u64> = [1, 2, 3, 4]; l.remove(1)?; for x in l { out.push("$x,") }',
  'let l: Vec<u64> = [9007199254740993, 10, 9, 9007199254740992, 1]; l.sort(); for x in l { out.push("$x,") }; let t: Vec<str> = ["b", "a", "é", "Z", "😀", "�", ""]; t.sort(); for x in t { out.push("$x,") }',
  'let l: Vec<u64> = [1, 2, 3, 4]; l.insert(1, 8)?; l.truncate(3); l.reverse(); for x in l { out.push("$x,") }',
  'let l: Vec<u64> = [1, 2]; l.insert(5, 8)?; out = "no"',
  'let l: Vec<u64> = [1, 2]; l.remove(2)?; out = "no"',
  'let i: i64 = 10; while i > 0 { i -= 3; if i == 4 { break } }; out = "$i"',
  'for i in 1..=3u64 { out.push("$i") }',
  'let p = Point { x: 1, y: Some2 { z: 2.0 } }; let q = p.clone(); q.y.z = 3.5; q.x += 4; out = "${p.x} ${p.y.z} ${q.x} ${q.y.z}"',
  'let s: Shape = .Box { w: 2, h: 3 }; out = match s { .Dot => "dot", .Box { w, h } => "${w * h}", .Named(n, _) => n.clone() }',
  'let s: Shape = .Named("n", 4); out = match s { .Dot => "dot", .Box { w, .. } => "$w", .Named(n, k) => "$n$k" }',
  'let s: Shape = .Dot; if s is .Dot { out = "yes" } else { out = "no" }',
  'let o: Option<u64> = .Some(4); if o is .Some(v) { out = "$v" }; let p: Option<u64> = .None; out.push("${p ?? 9}${p.is_none()}${o.is_some()}")',
  'let o: Option<u64> = .Some(0); out = "${o ?? 9}"',
  'let n: u64 = 7; out = match n { 1 | 2 => "few", 7 => "seven", _ => "many" }',
  'let l: Vec<str> = ["b", "a"]; out = "${l.contains("a")}${l.contains("c")}"',
  'let l: Vec<Point> = [Point { x: 1, y: Some2 { z: 1.0 } }]; l[0].x = 6; let m = l.clone(); m[0].x = 7; out = "${l[0].x}${m[0].x}"',
  'let a: u64 = 5; let b: u64 = { let c = a * 2; c + 1 }; out = "$b"',
  'let t = (1u64, "x"); out = "${t.0}${t.1}"',
  'let p = Point { x: 3, y: Some2 { z: 2.5 } }; out = "${p.sum(4)} ${Point.sum(p, 2)} ${p.at(9)}"',
  'let p = Point { x: 3, y: Some2 { z: 2.5 } }; out = "${p.sum(18446744073709551615)}"',
  'let s: Shape = .Box { w: 2, h: 3 }; let l: Vec<Shape> = [s, .Dot]; for x in l { out.push("${x.area()} ") }',
  ...['l.sort_by_key { p => p.x }', 'l.sort_by_key({ p => p.name(7) })', 'l.sort_by { a, b => b.x.cmp(a.x) }', 'l.sort_by { a, b => if a.x % 2 == b.x % 2 { a.x.cmp(b.x) } else { (a.x % 2).cmp(b.x % 2) } }', 'l.sort_by { a, b => a.name(5).cmp(b.name(5)) }']
    .map(how => `let l: Vec<Point> = []; for x in [9007199254740993u64, 4, 12, 9007199254740992, 7, 11, 4] { l.push(Point { x, y: Some2 { z: l.len().to_f64() } }) }; ${how}; for p in l { out.push("\${p.x} \${p.y.z},") }`),
  'let l: Vec<(u64, str)> = [(1, "é"), (2, "z"), (3, "Z"), (4, "z"), (5, "")]; l.sort_by_key { t => t.1 }; let m = l.map { t => t.1 }; for t in l { out.push("${t.0}") }; for x in m { out.push(x) }',
  'let a = 5u64; a -= 6; out = "$a"',
  'let a = 7i64; out = "${a / 2} ${-a / 2} ${a % 3} ${-a % 3}"',
];
const lit = t => JSON.stringify(t).replace(/\$/g, '$$$$').replace(/[\u00a0\uffff]/g, c => `\\u{${c.codePointAt(0).toString(16)}}`);
const shown = e => '"${' + e + '}"';
const buttons = [], fns = [], states = [];
const pair = (ty, values, ops) => {
  const t = ty === 'str' ? 'S' : ty.toUpperCase(), all = values.map(v => ty === 'str' ? lit(v) : v).join(', ');
  fns.push(`struct P${t} { a: ${ty}, b: ${ty} }
fn p_${ty}(i: u64, j: u64) -> P${t} { let l: Vec<${ty}> = [${all}]; P${t} { a: l[i].clone(), b: l[j].clone() } }
fn s_${ty}(op: u64, a: ${ty}, b: ${ty}) -> str {
    ${ops.map((e, k) => `if op == ${k} { return ${shown(e)} }`).join('\n    ')}
    "?"
}`);
  buttons.push(`<button id="p_${ty}" onClick={() => p${ty} = p_${ty}(i, j)}>.</button><button onClick={() => r = s_${ty}(i, p${ty}.a, p${ty}.b)}>.</button>`,
    ...ops.map((e, k) => `<button id="${ty}_${k}" onClick={() => { let a = p${ty}.a; let b = p${ty}.b; r = ${shown(e)} }}>.</button>`));
  const none = ty === 'str' ? '""' : ty === 'f64' ? '0.0' : '0';
  states.push(`let p${ty}: P${t} = state(P${t} { a: ${none}, b: ${none} })`);
};
const ALL = [...Object.entries(INTS).map(([t, v]) => [t, v, [...IOPS, ...casts(t)]]), ['f64', FLOATS, FOPS], ['str', TEXTS, SOPS]];
for (const [ty, values, ops] of ALL) pair(ty, values, ops);
PIECES.forEach((b, k) => {
  fns.push(`fn piece${k}() -> str ${/\)\?/.test(b) ? 'fails { std.NotFound } ' : ''}{\n    let out: str = ""\n    ${b}\n    out\n}`);
  buttons.push(`<button id="here${k}" onClick={() => { let out: str = ""; ${b}; r = out }}>.</button><button onClick={() => r = piece${k}()}>.</button>`);
});
const count = v => `<input id="${v}" onInput={(e) => ${v} = e.target.value.len()} />`;
const s = await serve(app('same', { 'ui/pages/Index.lynb': `struct Some2 { z: f64 }
struct Point { x: u64, y: Some2 }
fn Point.sum(p: Point, k: u64) -> u64 { p.x * k + 1 }
fn Point.name(p: Point, k: u64) -> str { "n\${p.x % k}" }
fn Point.at(p: Point, x: u64) -> str { let q = p.clone(); q.x = x; "\${q.x} \${p.x}" }
fn Shape.area(s: Shape) -> u64 { match s { .Dot => 0, .Box { w, h } => w * h, .Named(_, k) => k } }
enum Shape { Dot, Box { w: u64, h: u64 }, Named(str, u64) }
${fns.join('\n')}

fn Index() -> Node {
    let r = state("")
    let i = state(0u64)
    let j = state(0u64)
    ${states.join('\n    ')}
    return (
        <main>
            <p id="r">{r}</p>
            ${count('i')}${count('j')}
            <button id="clear" onClick={() => r = "-"}>.</button>
            ${buttons.join('\n            ')}
        </main>
    )
}
` }));
const p = await open(s, '/');
same(p.status, 200, 'the page is there', s.log);
const lyn = p.window.__lyn, turn = () => new Promise(r => setImmediate(r));
const press = async id => { p.find('#clear').click(); const n = p.errors.length; p.find(id).click(); await turn(); return p.errors.length > n ? 'stops' : p.text('#r'); };
const ask = async (name, args) => { try { return await lyn.callServer(name, args); } catch { return 'stops'; } };
const number = (id, n) => p.type(id, 'x'.repeat(n));
await p.click('#p_u64');
const space = JSON.parse(p.calls.at(-1).body).name?.replace(/p_u64$/, '') ?? 'ui.pages.';
let compared = 0;
const wrong = [];
const compare = (what, here, there) => { compared++; if (here !== there) wrong.push(`${what}: here ${JSON.stringify(here)}, there ${JSON.stringify(there)}`); };
for (const [ty, values, ops] of ALL) {
  const waiting = [];
  for (let i = 0; i < values.length; i++) for (let j = 0; j < values.length; j++) {
    if ((ty === 'f64' || ty === 'str') && (i * 7 + j) % 3) continue; // a third of the pairs is enough
    await number('#i', i); await number('#j', j); await p.click(`#p_${ty}`);
    const at = `${space}p_${ty}`, two = await ask(at, [i, j]);
    for (const [k, op] of ops.entries()) if (/\bb\b/.test(op) || j < 3) waiting.push([`${ty}: ${op} with a = ${JSON.stringify(values[i])}, b = ${JSON.stringify(values[j])}`, await press(`#${ty}_${k}`), [k, two.a, two.b]]);
  }
  while (waiting.length) await Promise.all(waiting.splice(0, 40).map(async ([what, here, args]) => compare(what, here, await ask(`${space}s_${ty}`, args))));
}
for (let k = 0; k < PIECES.length; k++) compare(PIECES[k], await press(`#here${k}`), await ask(`${space}piece${k}`, []));
const last = PIECES.length - 3;
check(await ask(`${space}piece${last}`, []) === '53241Zzzé', 'a list sorted by its texts');
check(compared > 9000, `${compared} results compared`);
check(!wrong.length, 'all of them are the same on both sides', `${wrong.length} differ:\n${wrong.slice(0, 45).join('\n')}`);
p.close();
await s.stop();
done('same');
