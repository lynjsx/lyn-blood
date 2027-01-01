// Files that a visitor sends: what the function gets, what is refused, what is stored and under which name, and that nothing of
// them is left afterwards, also when the function stops in the middle
import fs from 'node:fs';
import path from 'node:path';
import http from 'node:http';
import { app, ask, check, done, open, run, same, serve, sleep } from './lib.mjs';

const dir = app('uploads', {
  'app/files.lynb': `
struct Seen { name: str, kind: str, size: u64, ending: str, caption: str, sum: u64 }
fn sum(b: Vec<u8>) -> u64 { let n: u64 = 0; for x in b { n += x.to_u64() }; n }

@route("POST", "/look")
fn look(file: Upload, caption: str = "none") -> Seen { Seen { name: file.name, kind: file.kind, size: file.size, ending: file.ending(), caption, sum: sum(file.bytes()) } }

@route("POST", "/keep")
fn keep(file: Upload) -> str fails { Refused } { file.check(1000000, ["image/*", "application/pdf"])?; file.store("pictures") }

@route("POST", "/any")
fn any(file: Upload) -> str { file.store("any") }

@route("POST", "/at")
fn at(file: Upload, path: str) -> str { file.store_as(path); "stored" }

@route("POST", "/all")
fn all(photos: Vec<Upload>, title: str) -> Vec<str> { let l: Vec<str> = [title]; for p in photos { l.push("\${p.name} \${p.size}") }; l }

@route("POST", "/perhaps")
fn perhaps(file: Option<Upload>) -> str { match file { .Some(f) => f.text() ?? "no text", .None => "nothing" } }

@route("PUT", "/teas/{id}/photo")
fn photo(id: u64, file: Upload) -> str { "\$id: \${file.name}" }

@route("POST", "/address")
fn address(file: Upload, path: str) -> str { file.store_as(path); Storage.url(path, 60) }

@auth("admin")
@route("POST", "/staff")
fn staff(file: Upload) -> str { Log.write("staff runs"); file.store("staff") }

@route("POST", "/stops")
fn stops(file: Upload, how: str) -> str fails { Refused } {
    let l = file.bytes()
    if how == "trap" { let n = l.len(); return "\${l[n]}" }
    if how == "after" { file.store("half"); let n: u64 = 0; return "\${n - 1}" }
    if how == "fail" { fail Refused { text: "No, thank you" } }
    if how == "loop" { while l.len() > 0 { l[0] = 1 } }
    "through"
}

@job("later")
fn later(n: u64) { Log.write("job \$n") }
`,
  'ui/pages/Index.lynb': `fn Index() -> Node {
    let sent = call(app.look)
    let album = call(app.all, [])
    let tea = call(app.photo)
    let title = state("Spring")
    let said = state("")
    return (
        <main>
            <input type="file" id="one" onChange={(e) => {
                if e.target.files.len() == 0 { said = "none"; return }
                let f = e.target.files[0]
                said = "\${f.name} \${f.size} \${f.kind}"
                sent.run(f, title)
            }} />
            <input type="file" id="many" onChange={(e) => album.run(e.target.files, title)} />
            <input type="file" id="tea" onChange={(e) => tea.run(7, e.target.files[0])} />
            <input id="title" value={title} onInput={(e) => title = e.target.value} />
            <p id="said">{said}</p>
            <p id="one-said">{sent.data.name} {sent.data.kind} {sent.data.size} {sent.data.caption}</p>
            <p id="one-state">{sent.status} {sent.code} {sent.progress}</p>
            <p id="one-error">{sent.error}</p>
            <ul id="all">{for x in album.data { <li>{x}</li> }}</ul>
            <p id="tea-said">{tea.data}{tea.error}</p>
        </main>
    )
}
`.replace('call(app.look)', 'call(app.look, app.Seen { name: "", kind: "", size: 0, ending: "", caption: "", sum: 0 })'),
  'database/migrations/001.sql': 'CREATE TABLE users (id INTEGER PRIMARY KEY, email TEXT, password TEXT, role TEXT);\n-- down\nDROP TABLE users;\n',
}, { database: 'database/app.sqlite' });
const s = await serve(dir, { env: { LYN_TIMEOUT: '1' } });

const LINE = 'x-------------------line';
/** A form: [field, value] or [field, bytes, file name, what the browser says it is] */
const form = parts => Buffer.concat([...parts.map(([name, value, file, type]) => Buffer.concat([
  Buffer.from(`--${LINE}\r\nContent-Disposition: form-data; name="${name}"${file === undefined ? '' : `; filename="${file}"`}\r\n${type ? `Content-Type: ${type}\r\n` : ''}\r\n`), Buffer.from(value), Buffer.from('\r\n')])), Buffer.from(`--${LINE}--\r\n`)]);
const send = (at, parts, { method = 'POST', headers = {} } = {}) => ask(s, at, { method, headers: { 'Content-Type': `multipart/form-data; boundary=${LINE}`, Origin: s.base, Accept: 'application/json', ...headers }, body: form(parts) });
const PNG = Buffer.concat([Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]), Buffer.from('0000000dIHDR'), Buffer.from([0, 255, 0, 10, 13, 10, 45, 45])]);
const inside = d => { try { return fs.readdirSync(path.join(dir, 'storage', d)); } catch { return []; } };
const everything = (d = path.join(dir, 'storage')) => { try { return fs.readdirSync(d, { withFileTypes: true }).flatMap(x => x.isDirectory() ? everything(path.join(d, x.name)) : [path.join(d, x.name)]); } catch { return []; } };

// what the function gets
let r = await send('/look', [['caption', 'a tea'], ['file', PNG, 'tea.png', 'text/html']]);
same(r.json, { name: 'tea.png', kind: 'image/png', size: PNG.length, ending: 'png', caption: 'a tea', sum: PNG.reduce((a, b) => a + b, 0) }, 'a file with its name, kind, size and every byte, and the text next to it');
same((await send('/look', [['file', PNG, 'tea.png']])).json?.caption, 'none', 'what the form leaves out has its own value');
for (const [what, bytes, name, kind, ending] of [
  ['a script named as a picture', '<?php echo 1;', 'x.png', 'text/x-php', 'bin'],
  ['a page named as a picture', ' <!DOCTYPE html><script>alert(1)</script>', 'x.png', 'text/html', 'bin'],
  ['a page that begins with a text', 'hello <script>alert(1)</script>', 'x.txt', 'text/html', 'bin'],
  ['an SVG behind a comment', '<?xml version="1.0"?><!-- a picture --><svg xmlns="http://www.w3.org/2000/svg"/>', 'x.svg', 'image/svg+xml', 'bin'],
  ['a picture named as a program', PNG, 'x.php', 'image/png', 'png'],
  ['a GIF with a script in it', 'GIF89a<?php echo 1;?>', 'x.phtml', 'image/gif', 'gif'],
  ['a JPEG', Buffer.from([0xff, 0xd8, 0xff, 0xe0, 0, 1]), 'a.JPEG', 'image/jpeg', 'jpeg'],
  ['a PDF', '%PDF-1.7\n', 'a', 'application/pdf', 'pdf'],
  ['a WebP', Buffer.from('RIFF\x10\0\0\0WEBPVP8 ', 'latin1'), 'a', 'image/webp', 'webp'],
  ['a text', 'Grün, 茶, 🍵\n', 'notes.md', 'text/plain', 'md'],
  ['a text that begins like a bitmap', 'BMW is a car', 'car.txt', 'text/plain', 'txt'],
  ['a table', 'a,b\n1,2\n', 'x.csv', 'text/plain', 'csv'],
  ['a zip', Buffer.from('PK\x03\x04abc', 'latin1'), 'letter.docx', 'application/zip', 'docx'],
  ['bytes that nobody knows', Buffer.from([1, 2, 3, 0, 200]), 'x.dat', 'application/octet-stream', 'dat'],
  ['such bytes, named as a program', Buffer.from([1, 2, 3, 0, 200]), 'x.PHP7', 'application/octet-stream', 'bin'],
  ['such bytes, named as settings', Buffer.from([1, 2, 3, 0, 200]), '.htaccess', 'application/octet-stream', 'bin'],
]) { r = await send('/look', [['file', bytes, name, 'image/png']]); same([r.json?.kind, r.json?.ending], [kind, ending], `${what}: ${kind}, kept as .${ending}`); }

// names
for (const [name, want] of [['../../../etc/passwd', 'passwd'], ['..\\..\\boot.ini', 'boot.ini'], ['/abs/x.png', 'x.png'], ['..', 'file'], ['...', 'file'], ['.env', 'env'], ['a b (1).png', 'a b (1).png'], ['茶.png', '茶.png'], ['CON:x|y?.png', 'CONxy.png'], ['"', null]]) {
  r = await send('/look', [['file', PNG, name]]);
  if (want === null) check(r.status === 200 || r.status === 422, `a file named ${name}`, r.text); else same(r.json?.name, want, `a file named ${name}`);
}
for (const long of ['x'.repeat(5000) + '.png', '茶'.repeat(1000) + '.png', 'a/' + '🍵'.repeat(300)]) {
  r = await send('/look', [['file', PNG, long]]);
  check(r.status === 200 && Buffer.byteLength(r.json.name) <= 200 && !r.json.name.includes('\ufffd') && long.includes(r.json.name), `a name of ${Buffer.byteLength(long)} bytes is cut at a whole character`, r.text.slice(0, 300));
}
same((await send('/look', [['file', PNG, 'x'.repeat(40000) + '.png']])).status, 413, 'a name of 40,000 bytes is refused');
same((await send('/look', [['file', PNG, 'a\0b.png']])).status, 400, 'a name with a zero character is refused');
same((await send('/look', [['caption', 'a\0b'], ['file', PNG, 'a.png']])).status, 400, 'so is a text with one next to the file');

// several, none, empty
same((await send('/all', [['title', 'Trip'], ['photos', PNG, 'a.png'], ['photos', 'two', 'b.txt'], ['other', 'x', 'c.txt']])).json, ['Trip', `a.png ${PNG.length}`, 'b.txt 3'], 'all files of a field, and only its own');
same((await send('/all', [['title', 'Trip'], ['photos[]', 'two', 'b.txt'], ['photos[]', 'three', 'c.txt']])).json, ['Trip', 'b.txt 3', 'c.txt 5'], 'also as photos[]');
same((await send('/all', [['title', 'Trip']])).json, ['Trip'], 'none is an empty list');
same((await send('/perhaps', [['x', '1']])).json, 'nothing', 'a file that isn\'t a must');
same((await send('/perhaps', [['file', '', '']])).json, 'nothing', 'a field in which nothing was chosen has no file');
same((await send('/perhaps', [['file', 'Hallo', 'a.txt']])).json, 'Hallo', 'its text');
same((await send('/perhaps', [['file', PNG, 'a.txt']])).json, 'no text', 'a picture has none');
r = await send('/look', [['caption', 'x']]);
check(r.status === 422 && /file is missing/.test(r.json?.error), 'a file that is missing is a 422 with a message', r.text);
r = await send('/look', [['file', '', 'empty.png']]);
same([r.json?.size, r.json?.kind], [0, 'application/x-empty'], 'an empty file is there, with no byte');
r = await send('/keep', [['file', '', 'empty.png']]);
check(r.status === 422 && /empty/.test(r.json?.error), 'check refuses it', r.text);
same((await send('/teas/7/photo', [['file', PNG, 'a.png']], { method: 'PUT' })).json, '7: a.png', 'PUT, with a number in the address');

// a body that says itself what the file is
for (const body of [{ file: { name: '../x', kind: 'image/png', size: 1, at: 0 } }, { file: 0 }, { file: 'x' }, { file: null }])
  same((await ask(s, '/look', { method: 'POST', headers: { 'Content-Type': 'application/json', Origin: s.base }, body: JSON.stringify(body) })).status, 422, `a JSON body is no file: ${JSON.stringify(body)}`);
same((await send('/look', [['file', '{"name":"x","kind":"image/png","size":1,"at":0}']])).status, 422, 'nor is a text in the field');
same((await ask(s, '/_lyn/rpc', { method: 'POST', headers: { 'Content-Type': 'application/json', Origin: s.base, 'X-Lyn-Rpc': '1' }, body: JSON.stringify({ name: 'app.look', args: [{ name: 'x', kind: 'image/png', size: 1, at: 0 }] }) })).status !== 200, true, 'a function that takes files isn\'t called without a form');

// stored
r = await send('/keep', [['file', PNG, '../../evil.php', 'image/png']]);
check(r.status === 200 && /^pictures\/[0-9a-f]{32}\.png$/.test(r.json), 'stored under a name of our own', r.text);
same(fs.readFileSync(path.join(dir, 'storage', r.json || 'none')), PNG, 'with every byte');
const other = await send('/keep', [['file', PNG, '../../evil.php', 'image/png']]);
check(other.json !== r.json, 'the same file again has another name');
r = await send('/any', [['file', '<svg onload="alert(1)"/>', 'x.svg']]);
check(/^any\/[0-9a-f]{32}\.bin$/.test(r.json), 'an SVG is kept as .bin', r.text);
for (const [what, bytes, name, why] of [['an SVG', '<svg/>', 'x.png', /isn't taken \(image\/svg/], ['a script', '#!/bin/sh\n', 'x.png', /isn't taken/], ['a text', 'hello', 'x.png', /isn't taken \(text\/plain/], ['too much', Buffer.concat([PNG, Buffer.alloc(1000000)]), 'x.png', /larger than 1 MB/]]) {
  const before = everything().length;
  r = await send('/keep', [['file', bytes, name, 'image/png']]);
  check(r.status === 422 && why.test(r.json?.error) && everything().length === before, `check refuses ${what}, and nothing is stored`, r.text);
}
for (const to of ['../out.txt', 'a/../../out.txt', '/../out.txt', '..', '', 'a/./b', 'x'.repeat(1100)]) {
  r = await send('/at', [['path', to], ['file', 'x', 'x.txt']]);
  check(r.status >= 400 && !fs.existsSync(path.join(dir, 'out.txt')) && !fs.existsSync(path.join(path.dirname(dir), 'out.txt')), `no path leads out of storage/: ${to.slice(0, 30)}`, `${r.status} ${r.text}`);
}
fs.symlinkSync(path.dirname(dir), path.join(dir, 'storage/link'));
r = await send('/at', [['path', 'link/out.txt'], ['file', 'x', 'x.txt']]);
check(r.status >= 400 && !fs.existsSync(path.join(path.dirname(dir), 'out.txt')), 'nor one through a link', r.text);
fs.unlinkSync(path.join(dir, 'storage/link'));
same((await send('/at', [['path', 'own/x.txt'], ['file', 'mine', 'x.txt']])).json, 'stored', 'a path of one\'s own');
same(fs.readFileSync(path.join(dir, 'storage/own/x.txt'), 'utf8'), 'mine', 'and it is there');

// shown again
for (const [what, bytes, to, type, download] of [
  ['a picture', PNG, 'shown/a.png', 'image/png', false], ['a picture kept as a page', PNG, 'shown/a.html', 'image/png', false],
  ['a page', '<html><script>alert(1)</script></html>', 'shown/b.html', 'application/octet-stream', true], ['a page kept as a picture', '<html><script>alert(1)</script></html>', 'shown/b.png', 'application/octet-stream', true],
  ['an SVG', '<svg onload="alert(1)"/>', 'shown/c.svg', 'application/octet-stream', true], ['an SVG behind a comment', '<?xml version="1.0"?><!-- --><svg onload="alert(1)"/>', 'shown/d.svg', 'application/octet-stream', true],
]) {
  const url = (await send('/address', [['path', to], ['file', bytes, 'x']])).json;
  r = await ask(s, url);
  check(r.status === 200 && r.headers['content-type'].startsWith(type) && (r.headers['content-disposition'] === 'attachment') === download && /sandbox/.test(r.headers['content-security-policy']) && r.headers['x-content-type-options'] === 'nosniff', `${what} at Storage.url: ${type}${download ? ', as a download' : ''}`, JSON.stringify(r.headers));
}

// who may
const at = everything().length;
r = await send('/staff', [['file', PNG, 'a.png']]);
check(r.status === 401 && !/staff runs/.test(s.log) && everything().length === at, 'without the right nothing runs and nothing is stored', `${r.status} ${r.text}`);
for (const headers of [{ Origin: 'https://evil.example' }, { 'Sec-Fetch-Site': 'cross-site' }]) {
  r = await send('/any', [['file', PNG, 'a.png']], { headers });
  check(r.status === 403 && everything().length === at, `a form on another site can't send one (${Object.keys(headers)[0]})`, `${r.status} ${r.text}`);
}

// the server refuses what is too large before it has it
const early = await new Promise((ok, no) => {
  const q = http.request({ host: '127.0.0.1', port: s.port, path: '/any', method: 'POST', headers: { 'Content-Type': `multipart/form-data; boundary=${LINE}`, 'Content-Length': 60 * 1024 * 1024, Origin: s.base } }, a => { a.resume(); a.on('end', () => ok(a.statusCode)); });
  q.on('error', no);
  q.write(form([['file', 'x', 'x']]).subarray(0, 60)); // and no more
  setTimeout(() => no(new Error('no answer while the body is on its way')), 4000).unref();
}).catch(e => String(e));
same(early, 413, '60 MB: 413 as soon as their number is known');
const some = new Promise(ok => {
  let sent = 0;
  const q = http.request({ host: '127.0.0.1', port: s.port, path: '/any', method: 'POST', headers: { 'Content-Type': `multipart/form-data; boundary=${LINE}`, 'Transfer-Encoding': 'chunked', Origin: s.base } }, a => { a.resume(); ok([a.statusCode, sent < 100]); q.destroy(); });
  q.on('error', () => {});
  const mega = Buffer.alloc(1024 * 1024, 120);
  (function next() { if (q.destroyed || sent > 200) return; q.write(mega, () => { sent++; setImmediate(next); }); })();
});
same(await Promise.race([some, sleep(20000).then(() => 'no answer')]), [413, true], 'without a number: 413 when it is more than 50 MB');
r = await send('/look', [['file', Buffer.alloc(20 * 1024 * 1024, 7), 'big.bin']]);
same([r.status, r.json?.size], [200, 20 * 1024 * 1024], '20 MB go through');

// afterwards nothing is left
const memory = async () => Number((await new Promise(ok => { import('node:child_process').then(c => c.execFile('ps', ['-o', 'rss=', '-p', String(s.process.pid)], (_, out) => ok(out))); })).trim()) / 1024;
const before = everything().length, six = Buffer.alloc(6 * 1024 * 1024, 65);
const round = async () => { for (const how of ['trap', 'fail', 'through', 'trap']) { r = await send('/stops', [['how', how], ['file', six, 'six.txt']]); same(r.status, { trap: 500, fail: 422, through: 200 }[how], `6 MB, and the function ends with ${how}`); } };
await round();
const level = await memory();
for (let i = 0; i < 6; i++) await round();
const after = await memory();
check(after < level + 60, `${24 * 6} MB later the process is as large as before`, `${level} MB, then ${after} MB`);
same(everything().length, before, 'and none of them is on the disk');
r = await send('/stops', [['how', 'loop'], ['file', 'x', 'x.txt']]);
check(r.status >= 500, 'a function that never ends is stopped with its file', `${r.status} ${r.text}`);
r = await send('/stops', [['how', 'after'], ['file', PNG, 'x.png']]);
same([r.status, inside('half').length], [500, 1], 'what was stored before the function stopped stays stored');
r = await send('/look', [['file', PNG, 'tea.png']]);
same(r.json?.kind, 'image/png', 'the next one is right');
const many = await Promise.all(Array.from({ length: 30 }, (_, i) => send(i % 3 ? '/look' : '/stops', [['how', 'trap'], ['caption', `n${i}`], ['file', String(i).repeat(1000), `${i}.txt`]])));
check(many.every((x, i) => i % 3 ? x.json?.name === `${i}.txt` && x.json.caption === `n${i}` && x.json.size === String(i).length * 1000 : x.status === 500), '30 at once: each function has its own file', JSON.stringify(many.map(x => x.json)).slice(0, 400));

// broken forms
for (const [what, body, type] of [
  ['no line between the parts', Buffer.from('hello'), `multipart/form-data; boundary=${LINE}`], ['a form without a boundary', form([['file', 'x', 'x']]), 'multipart/form-data'],
  ['a part that never ends', Buffer.from(`--${LINE}\r\nContent-Disposition: form-data; name="file"; filename="x"\r\n\r\nabc`), `multipart/form-data; boundary=${LINE}`],
  ['a part without an end of its head', Buffer.from(`--${LINE}\r\nContent-Disposition: form-data; name="file"; filename="x"\r\n--${LINE}--\r\n`), `multipart/form-data; boundary=${LINE}`],
  ['1,001 parts', form(Array.from({ length: 1001 }, (_, i) => [`f${i}`, 'x'])), `multipart/form-data; boundary=${LINE}`],
]) { r = await ask(s, '/look', { method: 'POST', headers: { 'Content-Type': type, Origin: s.base }, body }); check(r.status === 422 || r.status === 413 || r.status === 400, `${what} is refused`, `${r.status} ${r.text}`); }

// from a page
const p = await open(s, '/');
const choose = async (id, ...list) => {
  const e = p.find(id);
  Object.defineProperty(e, 'files', { configurable: true, value: list.map(([name, bytes, type]) => new p.window.File([new p.window.Uint8Array(bytes)], name, { type })) });
  e.dispatchEvent(new p.window.Event('change', { bubbles: true }));
  await sleep(0);
};
await choose('#one');
await p.idle();
same(p.text('#said'), 'none', 'a handler sees that nothing was chosen');
await choose('#one', ['tea.png', PNG, 'image/png']);
await p.until(() => /success/.test(p.text('#one-state')) || p.text('#one-error'), 'the file is there');
same([p.text('#said'), p.text('#one-said'), p.text('#one-state'), p.text('#one-error')], [`tea.png ${PNG.length} image/png`, `tea.png image/png ${PNG.length} Spring`, 'success 200 100', ''], 'sent.run(file, title): the answer is there, and it went out whole');
await p.type('#title', 'Grün & "Tee"');
await choose('#many', ['a.png', PNG, 'image/png'], ['b.txt', Buffer.from('two'), 'text/plain']);
await p.until(() => p.all('#all li').length === 3, 'the list');
same(p.all('#all li').map(x => x.textContent), ['Grün & "Tee"', `a.png ${PNG.length}`, 'b.txt 3'], 'several files with e.target.files');
await choose('#tea', ['c.png', PNG, 'image/png']);
await p.until(() => p.text('#tea-said') !== '', 'the tea');
same(p.text('#tea-said'), '7: c.png', 'a value that belongs to the address goes there');
await choose('#one', ['none.png', Buffer.alloc(52 * 1024 * 1024), 'image/png']);
await p.until(() => /error/.test(p.text('#one-state')), 'the refusal').catch(() => {});
check(/^error (413|0) /.test(p.text('#one-state')) && p.text('#one-error') !== '', 'a file that is too large is an error of the call', p.text('#one-state') + p.text('#one-error'));
same(p.errors.filter(e => !/413|XMLHttpRequest|socket|ECONN|EPIPE/.test(e)), [], 'and nothing else went wrong on the page');
p.close();
await s.stop();

// what can't be
const wrong = async (name, code, want) => { const w = await run(['check', app(name, { 'ui/pages/Index.lynb': code })]); check(w.code === 1 && want.test(w.out), `refused: ${name}`, w.out); };
await wrong('a file without an address', 'fn keep(file: Upload) -> str { file.store("x") }\nfn Index() -> Node {\n    let n = state("")\n    return <button onClick={(e) => n = keep(e.target.files[0])}>{n}</button>\n}\n', /let sent = call\(keep\)/);
await wrong('a file with GET', '@route("/x")\nfn keep(file: Upload) -> str { file.store("x") }\nfn Index() -> Node { <p>x</p> }\n', /@route\("POST", "\/photos"\)/);
await wrong('a file in a struct', 'struct Form { file: Upload, n: u64 }\n@route("POST", "/x")\nfn keep(form: Form) -> u64 { form.n }\nfn Index() -> Node { <p>x</p> }\n', /An Upload is a parameter of its own/);
await wrong('a file as an answer', '@route("POST", "/x")\nfn keep(file: Upload) -> Upload { file.clone() }\nfn Index() -> Node { <p>x</p> }\n', /An Upload is a parameter of its own/);
done('uploads');
