// The guides: every ```blood in docs/, README.md and llms.txt is compiled, every command in them exists, every link leads somewhere.
//   ```blood ui/pages/Cart.lynb          a file of this guide's app. The same path again begins another app
//   ```blood ui/pages/Cart.lynb wrong: x one that Lyn refuses, saying x
//   ```sql database/migrations/1.sql     files of the app, too; also ```json lyn.json
import fs from 'node:fs';
import path from 'node:path';
import { app, run, serve, open, ask, check, same, done, ROOT, TMP } from './lib.mjs';

const only = process.argv[2] || '';
const files = [...fs.readdirSync(path.join(ROOT, 'docs')).filter(f => f.endsWith('.md')).map(f => `docs/${f}`), 'README.md', 'llms.txt'].filter(f => f.includes(only));
const help = (await run(['help'])).out;
for (const file of files) {
  const text = fs.readFileSync(path.join(ROOT, file), 'utf8');
  const name = path.basename(file, path.extname(file));
  const apps = [{}], wrong = [];
  const bare = text.replace(/^```(\w*) ?(.*)\n([\s\S]*?)^```$/gm, (all, lang, about, code) => {
    const line = text.slice(0, text.indexOf(all)).split('\n').length;
    if (lang === 'bash' || lang === '') for (const [, c] of code.matchAll(/^(?:\S*\/)?lynb ([a-z:]+)/gm)) check(help.includes(`lynb ${c}`), `${file}:${line}: lynb ${c} is a command`);
    if (!['blood', 'sql', 'json'].includes(lang)) return '';
    const [, at, refused] = about.match(/^(\S+)(?: wrong: (.*))?$/) || [];
    if (!at) { if (lang !== 'json') check(false, `${file}:${line}: a snippet says which file it is`); return ''; }
    if (refused) wrong.push([line, at, code, refused]);
    else { if (at in apps.at(-1)) apps.push({}); apps.at(-1)[at] = code; }
    return '';
  });
  const config = json => ({ database: 'database/app.sqlite', auth: { table: 'users' }, sources: ['ui', 'app'], ...JSON.parse(json || '{}') });
  const make = (part, id) => {
    const { 'lyn.json': json, ...rest } = part;
    if (!Object.keys(rest).some(f => /pages\/.*\.l(ynb|blood)$/.test(f))) rest['ui/pages/Start.lynb'] = 'fn Start() -> Node { <p>Start</p> }\n';
    return app(`docs-${name}-${id}`, rest, config(json));
  };
  for (const [i, part] of apps.entries()) {
    if (!Object.keys(part).some(f => /blood$|lynb$/.test(f))) continue;
    const dir = make(part, i);
    const r = await run(['check', dir]);
    check(r.code === 0, `${file}, app ${i + 1}: ${Object.keys(part).join(', ')}`, r.out);
    if (Object.values(part).some(c => /^test "/m.test(c))) { const t = await run(['test', dir]); check(t.code === 0 && /[1-9]\d* passed, 0 failed/.test(t.out), `${file}, app ${i + 1}: its tests`, t.out); }
  }
  for (const [line, at, code, says] of wrong) {
    const r = await run(['check', make({ [at]: code }, `wrong-${line}`)]);
    check(r.code !== 0 && r.out.includes(says), `${file}:${line} is refused: ${says}`, r.out);
  }
  for (const [, to] of bare.matchAll(/\]\(([^)\s]+)\)/g)) {
    if (/^https?:/.test(to)) continue;
    const [f, anchor] = to.split('#');
    const there = f ? path.join(ROOT, path.dirname(file), f) : path.join(ROOT, file);
    const heads = fs.existsSync(there) && anchor ? [...fs.readFileSync(there, 'utf8').matchAll(/^#+ (.*)$/gm)].map(m => m[1].toLowerCase().replace(/[^\w\- ]/g, '').replace(/ /g, '-')) : [];
    check(fs.existsSync(there) && (!anchor || heads.includes(anchor)), `${file}: the link ${to}`);
  }
}
// and the pages of the guides do what the guides say
if (!only) {
  const at = id => path.join(TMP, id), up = async dir => { await run(['migrate', dir]); return serve(dir, { env: { LYN_JOBS: 'off' } }); };
  let s = await up(at('docs-components-0')), p = await open(s, '/notes');
  await p.click('main button'); await p.type('input', 'tea'); await p.click('button:last-of-type');
  same([p.text('p'), p.all('p')[1].textContent], ['1 click', 'Saved 3 bytes'], 'components.md: Notes');
  p = await open(s, '/tasks');
  await p.type('form input', 'New'); await p.submit('form');
  p.all('li input')[0].checked = true; p.all('li input')[0].dispatchEvent(new p.window.Event('change', { bubbles: true })); await p.idle();
  same([p.text('h1'), p.all('li').map(e => e.className), p.errors], ['3 tasks', ['done', '', ''], []], 'components.md: Tasks');
  p = await open(s, '/cards');
  await p.click('section button');
  same([p.all('section').length, p.errors], [0, []], 'components.md: Card and its onClose');
  p = await open(s, '/shop');
  await p.click('button'); await p.click('button');
  same([p.text('b'), p.errors], ['2 in the cart', []], 'components.md: context');
  s.stop();
  s = await up(at('docs-server-functions-0'));
  p = await open(s, '/order');
  await p.type('input', '99'); await p.click('button');
  same([p.text('p'), p.errors], ['Between 1 and 20 packs, please', []], 'server-functions.md: a Refused, caught');
  check([302, 303, 401].includes((await ask(s, '/desk')).status) && (await ask(s, '/api/orders/1')).status === 401, 'server-functions.md: guards');
  s.stop();
}
done('docs');
