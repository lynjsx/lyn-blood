// `lynb new`: every kind of new app compiles, passes its own tests, and does what it says
import fs from 'node:fs';
import path from 'node:path';
import { TMP, run, serve, ask, open, check, same, done } from './lib.mjs';

const fresh = async (kind, more = []) => {
  const dir = path.join(TMP, kind + more.length);
  fs.rmSync(dir, { recursive: true, force: true });
  const r = await run(['new', dir, `--${kind}`, ...more]);
  same(r.code, 0, `lynb new --${kind}`, r.out);
  return dir;
};
const tests = { default: 3, minimal: 0, api: 1, saas: 3 };
const dirs = {};
for (const kind of Object.keys(tests)) {
  const dir = dirs[kind] = await fresh(kind);
  const c = await run(['check', dir]);
  check(c.code === 0, `${kind}: lynb check`, c.out);
  if (kind !== 'minimal') { const m = await run(['migrate', dir]); check(m.code === 0, `${kind}: lynb migrate`, m.out); }
  const t = await run(['test', dir]);
  check(t.code === 0 && t.out.includes(`${tests[kind]} passed, 0 failed`), `${kind}: its own tests`, t.out);
}

{ // sign up, look, sign out, sign in
  const s = await serve(dirs.default);
  const p = await open(s, '/');
  check(p.text('main').includes('Total: $50'), 'the first page', p.text('main'));
  await p.click('button:last-of-type');
  check(p.text('main').includes('Ordered: 2 tickets'), 'its order', p.text('main') + s.log);
  p.close();
  same((await ask(s, '/dashboard')).status, 302, 'the dashboard is for accounts');
  const q = await open(s, '/register');
  await q.type('[name=name]', 'Ann'); await q.type('[name=email]', 'ann'); await q.type('[name=password]', 'correct horse');
  await q.submit('form');
  same(q.find('[role=alert]')?.textContent, 'This is no email address.', 'what is wrong is said on the page', s.log);
  await q.type('[name=email]', 'ann@example.com');
  await q.submit('form');
  check(!q.find('[role=alert]') || q.errors.some(e => /navigation/i.test(e)), 'signed up', q.text('main') + q.errors + s.log);
  const d = await open(s, '/dashboard', { jar: q.jar });
  same(d.text('h1'), 'Hello, Ann', 'the dashboard', s.log);
  q.close(); d.close();
  await s.stop();
}
{ // projects
  const s = await serve(dirs.saas);
  const q = await open(s, '/register');
  await q.type('[name=name]', 'Bob'); await q.type('[name=email]', 'bob@example.com'); await q.type('[name=password]', 'battery staple');
  await q.submit('form');
  const p = await open(s, '/projects', { jar: q.jar });
  await p.type('[name=name]', 'A garden');
  await p.submit('form');
  same(p.all('li').length, 1, 'a project', p.text('main') + p.errors + s.log);
  await p.submit('form');
  same(p.text('[role=alert]'), 'A project has a name of up to 200 characters', 'none without a name');
  await p.click('li button');
  same(p.all('li').length, 0, 'deleted', p.errors + s.log);
  q.close(); p.close();
  await s.stop();
}
{ // an API
  const s = await serve(dirs.api);
  same((await ask(s, '/api/ping')).json, { ok: true }, '/api/ping', s.log);
  same((await ask(s, '/api/items')).json, [], '/api/items');
  same((await ask(s, '/api/items/7')).status, 404, 'no such item');
  same([(await ask(s, '/api/items/x')).status, (await ask(s, '/api/items/-1')).status], [422, 422], 'and x is no number');
  check([401, 403].includes((await ask(s, '/api/items', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{"name":"Tea"}' })).status), 'a guest adds none');
  await s.stop();
}
{ // the second file extension, and the make commands
  const dir = await fresh('minimal', ['--ext=lblood']);
  check(fs.existsSync(path.join(dir, 'ui/pages/Index.lblood')), '--ext=lblood');
  for (const [what, name, file] of [['page', 'About', 'ui/pages/About.lblood'], ['component', 'Card', 'ui/components/Card.lblood']]) {
    const r = await run([`make:${what}`, name, dir]);
    check(r.code === 0 && fs.existsSync(path.join(dir, file)), `make:${what}`, r.out);
  }
  const m = await run(['make:migration', 'create_notes', dir]);
  same(m.code, 0, 'make:migration', m.out);
  const c = await run(['check', dir]);
  check(c.code === 0, 'and all of it compiles', c.out);
}
check((await run(['new', dirs.api])).code === 1, 'not into a folder that has files');
done('new');
