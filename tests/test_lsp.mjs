// `lynb lsp` shows in the editor what Lyn and Blood's compiler say about a page, at its place, and answers what an editor asks
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { LYNB, app, check, done, same } from './lib.mjs';

/** A language server: open/change send the text, and give what it publishes next for that file */
function server(env = {}) {
  const p = spawn(LYNB, ['lsp'], { env: { ...process.env, ...env }, stdio: ['pipe', 'pipe', 'pipe'] });
  let buf = Buffer.alloc(0), log = '', id = 0;
  const waiting = new Map(), answers = new Map();
  p.stderr.on('data', d => log += d);
  p.stdout.on('data', d => {
    buf = Buffer.concat([buf, d]);
    for (;;) {
      const h = buf.indexOf('\r\n\r\n');
      if (h < 0) return;
      const n = Number(/Content-Length: (\d+)/i.exec(buf.subarray(0, h).toString())[1]);
      if (buf.length < h + 4 + n) return;
      const m = JSON.parse(buf.subarray(h + 4, h + 4 + n).toString());
      buf = buf.subarray(h + 4 + n);
      const w = m.method === 'textDocument/publishDiagnostics' ? waiting.get(m.params.uri) : m.id !== undefined && answers.get(m.id);
      if (w && m.method) { waiting.delete(m.params.uri); w(m.params.diagnostics); } else if (w) { answers.delete(m.id); w(m); }
    }
  });
  const send = m => { const s = JSON.stringify({ jsonrpc: '2.0', ...m }); p.stdin.write(`Content-Length: ${Buffer.byteLength(s)}\r\n\r\n${s}`); };
  const next = uri => new Promise(r => { waiting.set(uri, r); setTimeout(() => { if (waiting.get(uri) === r) { waiting.delete(uri); r(null); } }, 30000); });
  send({ id: ++id, method: 'initialize', params: {} });
  let version = 1;
  return {
    get log() { return log; },
    open(file, text, uri = 'file://' + file) { const got = next(uri); send({ method: 'textDocument/didOpen', params: { textDocument: { uri, languageId: 'lynb', version: 1, text } } }); return got; },
    /** A request: its answer */
    ask(method, params = {}) { const n = ++id; send({ id: n, method, params }); return new Promise(r => { answers.set(n, r); setTimeout(() => { if (answers.get(n) === r) { answers.delete(n); r(null); } }, 30000); }); },
    tell(method, params = {}) { send({ method, params }); },
    change(file, text) { const uri = 'file://' + file, got = next(uri); send({ method: 'textDocument/didChange', params: { textDocument: { uri, version: ++version }, contentChanges: [{ text }] } }); return got; },
    close(file) { const uri = 'file://' + file, got = next(uri); send({ method: 'textDocument/didClose', params: { textDocument: { uri } } }); return got; },
    async stop() { send({ id: ++id, method: 'shutdown' }); send({ method: 'exit' }); await new Promise(r => { p.on('close', r); setTimeout(() => { p.kill(); r(); }, 5000); }); },
    async kill() { await new Promise(r => { p.on('close', r); p.kill('SIGTERM'); }); },
  };
}
const lines = d => d === null ? 'no answer' : d.map(x => `${x.range.start.line + 1}:${x.range.start.character} ${x.message}`);

const PAGE = line => `/// The start page
fn Index() -> Node {
    let n = state(app.maths.twice(2))
${line}
    return <p onClick={() => n = app.maths.bump(n)}>{n} {k}</p>
}
`;
const CLEAN = PAGE('    let k = app.maths.twice(3)'), MATHS = `/// Two times a number
fn twice(n: u64) -> u64 { n * 2 }
fn bump(n: u64) -> u64 { n + 1 }
struct Sum { total: u64 }
`;
const dir = app('lsp', { 'ui/pages/Index.lynb': CLEAN, 'app/maths/maths.lynb': MATHS, 'ui/components/Card.lynb': 'fn Card(title: str) -> Node { <b>{title}</b> }\n' }, { sources: ['app', 'ui'] });
const index = path.join(dir, 'ui/pages/Index.lynb'), maths = path.join(dir, 'app/maths/maths.lynb');
const s = server();
same(lines(await s.open(index, CLEAN)), [], 'nothing about a sound page', s.log);
let d = await s.change(index, PAGE('    let k = nosuch(3)'));
check(d?.length === 1 && d[0].range.start.line === 3 && /nosuch/.test(d[0].message) && d[0].source === 'blood', 'what Blood says, at its line', JSON.stringify(d) + s.log);
d = await s.change(index, PAGE('    let k = "é" n = 3'));
check(d?.length >= 1 && d[0].range.start.line === 3 && d[0].range.start.character === 16 && d[0].source === 'lyn', 'what Lyn says, at its character', JSON.stringify(d));
d = await s.change(index, PAGE('    let k = 1u64\n    n = 2'));
check(/^5:4 n is a state/.test(lines(d)[0]), 'a rule of Lyn', JSON.stringify(d));
// (with a mistake gone the marks go at once, and what Blood says comes after)
d = await s.change(index, CLEAN);
same(lines(d), [], 'and nothing again');
const at = (text, word, add = 0) => { const i = text.indexOf(word) + add, l = text.slice(0, i).split('\n'); return { line: l.length - 1, character: l.at(-1).length }; };
const doc = f => ({ textDocument: { uri: 'file://' + f } });
let r = await s.ask('textDocument/hover', { ...doc(index), position: at(CLEAN, 'twice', 2) });
check(/fn twice\(n: u64\) -> u64/.test(r.result?.contents.value) && /Two times/.test(r.result.contents.value), 'hover: a function of another file', JSON.stringify(r));
r = await s.ask('textDocument/hover', { ...doc(index), position: at(CLEAN, 'state', 2) });
check(/the page follows/.test(r.result?.contents.value), 'hover: state', JSON.stringify(r));
r = await s.ask('textDocument/definition', { ...doc(index), position: at(CLEAN, 'bump', 2) });
same([r.result?.uri, r.result?.range.start.line], ['file://' + maths, 2], 'definition');
r = await s.ask('textDocument/documentSymbol', doc(maths));
same(r.result.map(x => x.name), ['twice', 'bump', 'Sum'], 'what a file has');
const names = async (text, word) => { s.tell('textDocument/didChange', { textDocument: { uri: 'file://' + index, version: 90 }, contentChanges: [{ text }] }); return (await s.ask('textDocument/completion', { ...doc(index), position: at(text, word, word.length) })).result.map(x => x.label); };
check((await names(PAGE('    let k = app.maths.'), 'k = app.maths.')).includes('twice'), 'completion: a namespace');
check((await names(PAGE('    let k = Db.'), 'k = Db.')).includes('all'), 'completion: a service');
check((await names('@\n' + CLEAN, '@')).includes('auth'), 'completion: attributes');
check((await names(CLEAN.replace('<p ', '<ui.'), '<ui.')).includes('components.Card'), 'completion: components');
same((await s.ask('textDocument/nothing', {})).error.code, -32601, 'an unknown question has an answer');
await s.close(index);
await s.stop();
check(!/lynb lsp\]/.test(s.log), 'no complaint', s.log);
done('lsp');
