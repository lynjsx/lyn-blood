// The tests that are written in Blood: the compiler's, and those of the part that every app is built with
import { spawnSync } from 'node:child_process';
import path from 'node:path';
import { ROOT, check, done } from './lib.mjs';

for (const [dir, least] of [['compiler', 8], ['sdk', 3]]) {
  const r = spawnSync(process.env.BLOOD || 'blood', ['test'], { cwd: path.join(ROOT, dir), encoding: 'utf8' });
  const n = +(r.stdout + r.stderr).match(/passed=(\d+)/)?.[1];
  check(r.status === 0 && n >= least, `blood test in ${dir}/: ${n} passed`, r.stdout + r.stderr + (r.error || ''));
}
done('blood');
