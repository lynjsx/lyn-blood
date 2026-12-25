// The examples, opened and used as a visitor would
import { ask, serve, open, run, example, check, same, done } from './lib.mjs';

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
done('examples');
