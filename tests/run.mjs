// All tests: node tests/run.mjs [name...]. At most LYN_TEST_JOBS (3) files run at the same time
import fs from 'node:fs';
import path from 'node:path';
import { spawn } from 'node:child_process';
const dir = import.meta.dirname;
const names = process.argv.slice(2);
const files = fs.readdirSync(dir).filter(f => /^test_.*\.mjs$/.test(f) && (!names.length || names.some(n => f.includes(n)))).sort();
const jobs = Math.max(1, +(process.env.LYN_TEST_JOBS || 3));
let passed = 0, failed = 0;
const bad = [], left = [];
const one = f => new Promise(done => {
  const at = Date.now(), p = spawn(process.execPath, [path.join(dir, f)], { stdio: ['ignore', 'pipe', 'pipe'] });
  let out = '';
  p.stdout.on('data', d => out += d);
  p.stderr.on('data', d => out += d);
  p.on('close', code => {
    const m = out.match(/(\d+) passed, (\d+) failed/);
    if (m) { passed += +m[1]; failed += +m[2]; }
    if (code || !m) bad.push(f);
    left.push(...out.split('\n').filter(l => l.includes('NOT RUN')));
    console.log(`${code || !m ? out.trimEnd() : out.trimEnd().split('\n').at(-1)}  (${((Date.now() - at) / 1000).toFixed(1)} s)`);
    done();
  });
});
const todo = [...files];
await Promise.all(Array.from({ length: jobs }, async () => { while (todo.length) await one(todo.shift()); }));
if (bad.length) console.log(`\nNot right: ${bad.join(", ")}`);
if (failed) console.log(`${failed} failed`);
console.log(`${passed} passed`);
if (left.length) console.log(left.join('\n'));
process.exit(bad.length || !files.length ? 1 : 0);
