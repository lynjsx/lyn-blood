// The examples, opened and used as a visitor would
import { ask, rpc, serve, open, run, example, check, same, done } from './lib.mjs';

{ // ---- board ----
  const s = await serve(example('board'));
  const p = await open(s, '/');
  const titles = () => p.all('.title').map(e => e.textContent);
  const press = t => p.click(p.all('.toolbar button').find(b => b.textContent === t));
  same([titles().length, p.all('.board > header .pill').map(e => e.textContent)], [4, ['3 open', '1 done']], 'board: four tasks');
  await press('Points');
  same(titles(), ['Invoice export', 'Dark mode', 'Sign-up form', 'Fix the date picker'], 'board: by points');
  await press('Title');
  same([titles(), p.text('.toolbar .on')], [['Dark mode', 'Fix the date picker', 'Invoice export', 'Sign-up form'], 'Title'], 'board: by title');
  await p.click(p.all('.tasks input')[0]);
  same(p.all('.board > header .pill').map(e => e.textContent), ['2 open', '2 done'], 'board: one is done');
  await p.click('.toolbar input');
  same(titles(), ['Invoice export', 'Sign-up form'], 'board: without those that are done');
  await p.click(p.all('.title')[0]);
  same(p.all('.details li').map(e => e.textContent), ['Query', 'CSV writer', 'Download button', 'Tests'], 'board: the details of one');
  await p.type('.add input', 'Tea <break>');
  await p.submit('.add');
  same([titles().pop(), p.find('.add input').value], ['Tea <break>', ''], 'board: a new task');
  await p.submit('.add');
  same(titles().length, 3, 'board: not one without a name');
  await press('Added');
  same(titles(), ['Sign-up form', 'Invoice export', 'Tea <break>'], 'board: as they came');
  same(p.errors, [], 'board: no errors');
  p.close();
  await s.stop();
}
{ // ---- site ----
  const s = await serve(example('site'));
  for (const [u, status, says] of [['/', 200, 'Welcome'], ['/products', 200, 'Black tea'], ['/products?q=MUG', 200, 'Products matching MUG'], ['/products?q=%3Cb%3E%26', 200, 'No products match "&lt;b&gt;&amp;"'], ['/products?q=%3Cb%3E%26', 200, '/products?sort=price&amp;q=%3Cb%3E%26'], ['/products/mug', 200, 'Stoneware'], ['/products/nope', 404, 'no page at /products/nope'], ['/about', 200, 'About us'], ['/nowhere', 404, 'Go home']]) {
    const r = await ask(s, u);
    check(r.status === status && r.text.replaceAll('&quot;', '"').replaceAll('&#34;', '"').includes(says), `site: ${u}`, `${r.status} ${r.text.slice(0, 1500)}`);
  }
  const names = async u => [...(await ask(s, u)).text.matchAll(/<li><a [^>]*>([^<]*)/g)].map(m => m[1]);
  same([await names('/products'), await names('/products?sort=price')], [['Black tea', 'Green tea', 'Mug', 'Teapot'], ['Black tea', 'Green tea', 'Mug', 'Teapot']], 'site: by name and by price');
  same((await ask(s, '/products/tea')).headers.location, '/products/green-tea', 'site: an old address');
  let p = await open(s, '/products/mug');
  await p.click(p.all('main button')[1]);
  await p.click('.add');
  await p.click('.add');
  same([p.text('.cart'), p.text('.in-cart')], ['Cart: 1', '4 in your cart'], 'site: the cart in the layout follows');
  await p.click(p.all('nav button')[0]);
  await p.click(p.all('nav a')[2]);
  await p.until(() => p.find('h1')?.textContent === 'About us', 'the next page');
  same([p.text('.cart'), p.find('.site').className, p.errors], ['Cart: 1', 'site dark', []], 'site: and stays when the page changes');
  p.close();
  p = await open(s, '/products');
  const b = t => p.all('.delivery button').find(x => x.textContent === t);
  same(b('Less').disabled, true, 'site: one item at least');
  for (let i = 0; i < 4; i++) await p.click(b('More'));
  await p.click(b('Ask the shop'));
  same(p.text('.delivery strong'), 'Free delivery in 2 days', 'site: the answer of the shop');
  await p.click(b('Change'));
  check(/5 items/.test(p.text('.delivery')), 'site: and back', p.text('.delivery'));
  same(p.errors, [], 'site: no errors');
  p.close();
  await s.stop();
}
same((await run(['test', example('site')])).code, 0, 'site: its own tests');
{ // ---- kanban ----
  const dir = example('kanban');
  const t = await run(['test', dir]);
  check(t.code === 0 && /5 passed, 0 failed/.test(t.out), 'kanban: its own tests', t.out);
  await run(['migrate', dir]);
  const s = await serve(dir, { env: { DEMO_PASSWORD: 'tea and cake', LYN_JOBS: 'off' } });
  const enter = async who => {
    const p = await open(s, '/login');
    await p.type('select', `${who}@kanban.example`);
    await p.type('input', 'wrong'); await p.submit('form');
    same(p.text('.problem'), 'Wrong address or password.', `kanban: ${who} with a wrong password`);
    await p.type('input', 'tea and cake'); await p.submit('form');
    const q = await open(s, '/', { jar: p.jar });
    p.close();
    return q;
  };
  const guest = await ask(s, '/');
  check([302, 303, 401].includes(guest.status) && !guest.text.includes('Double clicks'), 'kanban: a guest sees nothing', guest.status);
  const maya = await enter('maya'), jordan = await enter('jordan'), rafael = await enter('rafael');
  for (const p of [maya, jordan, rafael]) p.window.__lyn.live.setIntervalMs(200);
  const column = (p, i) => p.all('.column')[i], cards = (p, i) => [...column(p, i).querySelectorAll('h3')].map(e => e.textContent);
  same([0, 1, 2, 3].map(i => cards(maya, i).length), [2, 1, 1, 1], 'kanban: four columns');
  same([maya.all('.add').length, rafael.all('.add').length, rafael.all('.on').length, rafael.find('article').getAttribute('draggable')], [4, 0, 0, 'false'], 'kanban: who only watches has no buttons');
  await maya.click(column(maya, 0).querySelector('.on'));
  same([cards(maya, 0), cards(maya, 1)], [['Overdue tasks by mail'], ['Drag cards between columns', 'Double clicks on a filter']], 'kanban: one column on');
  await jordan.until(() => cards(jordan, 1).length === 2, 'the move on the other page');
  await rafael.until(() => cards(rafael, 1).length === 2, 'and on the third');
  await maya.click('.add'); await maya.type('.new input', 'Tea <b>'); await maya.submit('.new');
  await jordan.until(() => cards(jordan, 0).includes('Tea <b>'), 'the new task');
  await maya.click('.add'); await maya.type('.new input', '  '); await maya.submit('.new');
  same(maya.text('.problem').startsWith('A task has a title'), true, 'kanban: no task without a title');
  // dragging
  const event = (p, e, name) => e.dispatchEvent(new p.window.Event(name, { bubbles: true, cancelable: true }));
  event(jordan, [...column(jordan, 0).querySelectorAll('article')].at(-1), 'dragstart');
  event(jordan, column(jordan, 3), 'dragover'); await jordan.idle();
  same(jordan.all('.column.over').length, 1, 'kanban: the column that the card is over');
  event(jordan, column(jordan, 3), 'drop'); await jordan.idle();
  same([cards(jordan, 3), jordan.all('.column.over').length], [['Comments', 'Tea <b>'], 0], 'kanban: dropped');
  // the drawer
  await jordan.click(column(jordan, 1).querySelector('article'));
  same([jordan.all('.comment').length, jordan.find('[name=points]').value, jordan.all('#delete').length], [2, '8', 1], 'kanban: a task, open');
  await jordan.type('#say input', 'And on a phone?'); await jordan.submit('#say');
  same(jordan.all('.comment').at(-1).textContent, 'Jordan Cruz And on a phone?', 'kanban: a comment');
  const give = async (p, name, text, until) => {
    const e = p.find('#file');
    Object.defineProperty(e, 'files', { configurable: true, value: [new p.window.File([text], name)] });
    e.dispatchEvent(new p.window.Event('change', { bubbles: true }));
    await p.until(until, `the answer about ${name}`);
  };
  await give(jordan, 'plan <1>.txt', 'With arrows, and by keyboard', () => jordan.find('.file'));
  same([jordan.all('.file a').map(e => e.textContent), jordan.all('.problem').length], [['plan 1.txt'], 0], 'kanban: a file');
  same((await ask(s, jordan.find('.file a').getAttribute('href'))).text, 'With arrows, and by keyboard', 'kanban: what its link gives');
  await give(jordan, 'run.sh', '', () => jordan.find('.problem'));
  same([jordan.all('.file').length, jordan.all('.problem').length], [1, 1], 'kanban: an empty one is refused');
  await maya.until(() => column(maya, 1).querySelector('.has')?.textContent === '1 file', 'the card on the other page says so');
  await jordan.type('[name=title]', 'Drag cards'); await jordan.type('[name=points]', '41'); await jordan.submit('#edit');
  same([jordan.text('.problem').startsWith('0 to 40'), jordan.all('#edit').length], [true, 1], 'kanban: too many points');
  await jordan.type('[name=points]', '13'); await jordan.submit('#edit');
  await maya.until(() => cards(maya, 1).includes('Drag cards'), 'the new title');
  same([jordan.all('#edit').length, column(maya, 1).querySelector('.points').textContent], [0, '13'], 'kanban: saved');
  await jordan.type('[type=search]', 'tea'); await jordan.type('[type=search]', 'Tea');
  same(jordan.all('article').length, 1, 'kanban: searching');
  // what the page doesn't offer, the server refuses
  const say = (p, fn, args) => rpc(s, `app.board.${fn}`, args, { cookie: Object.entries(p.jar).map(([k, v]) => `${k}=${v}`).join('; ') });
  same([(await say(rafael, 'add', [1, 'x'])).status, (await say(rafael, 'remove', [1])).status, (await rpc(s, 'app.board.load', [])).status], [403, 403, 401], 'kanban: the functions have guards of their own');
  same([(await say(maya, 'people', [])).status, (await say(maya, 'changed', [])).status], [404, 404], 'kanban: what no handler calls is not there');
  await maya.click(column(maya, 0).querySelector('article')); await maya.click('#delete');
  same([cards(maya, 0), maya.all('aside').length], [[], 0], 'kanban: deleted');
  same([maya.errors, jordan.errors, rafael.errors], [[], [], []], 'kanban: no errors');
  check(!/password_hash|pbkdf|\$argon/i.test(maya.html), 'kanban: no password in the page');
  [maya, jordan, rafael].forEach(p => p.close());
  await s.stop();
}
done('examples');
