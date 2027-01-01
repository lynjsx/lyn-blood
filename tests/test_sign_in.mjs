// The address of a database server, and how Lyn signs in there: what it says when something is wrong, servers that aren't what they
// say, MySQL's sign-in with a whole password, TLS. Small servers of this test take the place of the real ones, so it runs everywhere.
import crypto from 'node:crypto';
import fs from 'node:fs';
import net from 'node:net';
import nodeTls from 'node:tls';
import path from 'node:path';
import { TMP, app, certificates, check, done, run, same, freePort } from './lib.mjs';

const P = await Promise.all(Array.from({ length: 21 }, freePort));

// ---------------- Addresses, without a server ----------------

const small = app('address', { 'ui/pages/Index.lynb': 'fn Index() -> Node { <p>hello</p> }\n', 'database/migrations/001_a.sql': 'CREATE TABLE a (b INTEGER);\n' });
const says = async (DATABASE_URL, text, what) => {
  const r = await run(['migrate', small], { env: { DATABASE_URL } });
  check(r.code !== 0 && r.out.includes(text), what, r.out);
  check(!r.out.includes('Tee%40') && !r.out.includes('Tee@'), `${what}: without the password`, r.out);
};
await says('oracle://a:b@h/x', 'postgres:// or mysql://', 'another kind of database');
await says('postgres://h/x', 'no user', 'an address without a user');
await says('postgres://a:Tee%40@h', "doesn't name the database", 'an address without a database');
await says('postgres://a:Tee%4@h/x', 'written as %40', 'a % that nothing stands behind');
await says('postgres://a:Tee%40@h:99999/x', 'port', 'a port that is none');
await says('mysql://a:Tee%40@h/x?sslmode=prefer', 'sslmode takes', 'an sslmode that leaves it open');
await says(`postgres://a:Tee%40@127.0.0.1:${P[9]}/x`, "can't be reached", 'nothing at the address');
fs.writeFileSync(path.join(small, 'lyn.json'), '{ "database": "postgres://a:b@h/x" }');
const inJson = await run(['check', small]);
check(inJson.code === 1 && inJson.out.includes('DATABASE_URL') && !inJson.out.includes('a:b@h'), 'an address in lyn.json: it goes into .env', inJson.out);
fs.writeFileSync(path.join(small, 'lyn.json'), '{}');

// ---------------- Servers that aren't what they say ----------------

const fake = (port, talk) => new Promise(ok => { const s = net.createServer(c => { c.on('error', () => {}); talk(c); }).listen(port, '127.0.0.1', () => ok(s)); });
const msg = (type, ...parts) => { const body = Buffer.concat(parts.map(p => Buffer.from(p))), h = Buffer.alloc(5); h.write(type); h.writeUInt32BE(body.length + 4, 1); return Buffer.concat([h, body]); };
const n32 = n => { const b = Buffer.alloc(4); b.writeUInt32BE(n); return b; };
const packet = (seq, body) => Buffer.concat([Buffer.from([body.length & 255, body.length >> 8, 0, seq]), body]);
const hello = tls => packet(0, Buffer.concat([Buffer.from([10]), Buffer.from('8.4.0\0'), n32(1), Buffer.from('abcdefgh\0'), Buffer.from([0x00, 0xa2 | (tls ? 8 : 0), 45, 2, 0, 0x08, 0, 21]), Buffer.alloc(10), Buffer.from('ijklmnopqrst\0caching_sha2_password\0')]));
let heard = '';
const servers = [
  await fake(P[10], c => { c.once('data', () => c.write(msg('R', n32(5), 'salt'))); }), // MD5
  await fake(P[11], c => { c.once('data', () => c.write(msg('R', n32(3)))); c.on('data', d => heard += d.toString('latin1')); }), // the password itself
  await fake(P[12], c => { // SCRAM, but it doesn't know the password
    let step = 0;
    c.on('data', d => {
      step++;
      if (step === 1) c.write(msg('R', n32(10), 'SCRAM-SHA-256\0\0'));
      if (step === 2) c.write(msg('R', n32(11), `r=${/r=([0-9a-f]+)/.exec(d.toString('latin1'))[1]}more,s=c2FsdHNhbHQ=,i=4096`));
      if (step === 3) c.write(Buffer.concat([msg('R', n32(12), `v=${Buffer.alloc(32, 7).toString('base64')}`), msg('R', n32(0)), msg('Z', 'I')]));
    });
  }),
  await fake(P[13], c => { c.once('data', () => c.write('N')); }), // no TLS
  await fake(P[14], c => { c.write(hello(false)); c.on('data', d => heard += d.toString('latin1')); c.once('data', () => c.write(packet(2, Buffer.from('\xfemysql_clear_password\0', 'latin1')))); }),
  await fake(P[15], c => { c.write('SSH-2.0-OpenSSH_9.9\r\n'); }),
  await fake(P[16], c => { c.once('data', () => c.write(Buffer.from([0x52, 0x7f, 0xff, 0xff, 0xff]))); }), // a message of 2 GB
  await fake(P[17], c => { c.once('data', () => c.write(Buffer.concat([Buffer.from('S'), msg('R', n32(0))]))); }), // something before TLS
];
await says(`postgres://a:Tee%40@127.0.0.1:${P[10]}/x`, 'scram-sha-256', 'a server that asks for MD5');
await says(`postgres://a:Tee%40@127.0.0.1:${P[11]}/x`, "sign-in that Lyn doesn't do", 'a server that asks for the password itself');
await says(`postgres://a:Tee%40@127.0.0.1:${P[12]}/x`, "didn't show that it knows this password", "a server that doesn't know the password");
await says(`postgres://a:Tee%40@127.0.0.1:${P[13]}/x?sslmode=require`, 'has no TLS', 'PostgreSQL without TLS');
await says(`mysql://a:Tee%40@127.0.0.1:${P[14]}/x?sslmode=require`, 'has no TLS', 'MySQL without TLS');
await says(`mysql://a:Tee%40@127.0.0.1:${P[14]}/x`, 'mysql_clear_password', 'MySQL that asks for the password itself');
await says(`mysql://a:Tee%40@127.0.0.1:${P[15]}/x`, 'database', 'something else at the address of MySQL');
await says(`postgres://a:Tee%40@127.0.0.1:${P[16]}/x`, 'impossible length', 'a message of 2 GB');
await says(`postgres://a:Tee%40@127.0.0.1:${P[17]}/x?sslmode=require`, 'before TLS', 'something that comes before TLS');
check(!heard.includes('Tee@'), 'and nobody heard the password');
servers.forEach(s => s.close());

// ---------------- MySQL's sign-in with caching_sha2_password, and TLS, without a MySQL ----------------

const sha = (...parts) => crypto.createHash('sha256').update(Buffer.concat(parts)).digest(), xor = (a, b) => Buffer.from(a.map((v, i) => v ^ b[i % b.length]));
const { publicKey, privateKey } = crypto.generateKeyPairSync('rsa', { modulusLength: 2048, publicKeyEncoding: { type: 'spki', format: 'pem' }, privateKeyEncoding: { type: 'pkcs8', format: 'pem' } });
const NONCE = Buffer.from('abcdefghijklmnopqrst'), OK = Buffer.from([0, 0, 0, 2, 0, 0, 0]);
const cert = certificates(path.join(TMP, 'db-certs')), other = certificates(path.join(TMP, 'db-certs2'), ['DNS:db.example']);
/** Signs in as MySQL 8 does when it hasn't got the password at hand; tells what came */
const mysql8 = (tls, seen) => c => {
  let rest = Buffer.alloc(0), step = 0, sock = c, seq = 0;
  const say = body => sock.write(packet(++seq, body));
  const got = body => {
    if (tls && sock === c) { // the short packet that asks for TLS
      seen.short = body.length;
      c.removeAllListeners('data');
      c.pause(); // (without a listener it would read on, and lose what comes)
      if (rest.length) { c.unshift(rest); rest = Buffer.alloc(0); } // the client's first words of TLS may have come with it
      sock = new nodeTls.TLSSocket(c, { isServer: true, key: fs.readFileSync(tls.key), cert: fs.readFileSync(tls.cert) });
      sock.on('error', () => {});
      sock.on('data', take);
      return;
    }
    step++;
    if (step === 1) {
      const at = body.indexOf(0, 32) + 1, len = body[at], proof = body.subarray(at + 1, at + 1 + len);
      seen.user = body.subarray(32, at - 1).toString();
      seen.proof = xor(proof, sha(sha(sha(Buffer.from(seen.password))), NONCE)).equals(sha(Buffer.from(seen.password))) ? 'right' : 'wrong';
      return say(Buffer.from([1, 4]));
    }
    if (step === 2 && !tls) { seen.asked = body[0]; return say(Buffer.concat([Buffer.from([1]), Buffer.from(publicKey)])); }
    if (step === (tls ? 2 : 3)) {
      const plain = tls ? body : xor(crypto.privateDecrypt({ key: privateKey, padding: crypto.constants.RSA_PKCS1_OAEP_PADDING }, body), NONCE);
      seen.whole = plain.toString().replace(/\0$/, '');
      return say(OK);
    }
    if (body[0] === 1) return sock.end();
    (seen.sql ||= []).push(body.subarray(1).toString());
    say(OK);
  };
  const take = d => {
    rest = Buffer.concat([rest, d]);
    while (rest.length >= 4 && rest.length >= 4 + rest.readUIntLE(0, 3)) { const n = rest.readUIntLE(0, 3); seq = rest[3]; const body = rest.subarray(4, 4 + n); rest = rest.subarray(4 + n); got(body); }
  };
  c.write(hello(!!tls));
  c.on('data', take);
};
const seen = { password: 'Tee@ß' }, seenTls = { password: 'Tee@ß' };
const near = await fake(P[10], mysql8(false, seen)), overTls = await fake(P[11], mysql8(cert, seenTls)), wrongHost = await fake(P[12], mysql8(other, seenTls));
await run(['migrate', small], { env: { DATABASE_URL: `mysql://ada:Tee%40%C3%9F@127.0.0.1:${P[10]}/x` } });
same([seen.user, seen.proof, seen.asked, seen.whole, /ANSI_QUOTES/.test(seen.sql?.[0])], ['ada', 'right', 2, 'Tee@ß', true], 'MySQL that asks for the whole password gets it for its own key only');
const to = (port, more) => `mysql://ada:Tee%40%C3%9F@127.0.0.1:${port}/x?sslmode=${more}`, clear = () => Object.assign(seenTls, { short: 0, user: '', proof: '', whole: '' });
for (const more of ['no-verify', `require&sslrootcert=${encodeURIComponent(cert.ca)}`]) {
  clear();
  await run(['migrate', small], { env: { DATABASE_URL: to(P[11], more) } });
  same([seenTls.short, seenTls.user, seenTls.proof, seenTls.whole], [32, 'ada', 'right', 'Tee@ß'], `or inside of TLS: ${more.slice(0, 20)}`);
}
clear();
await says(to(P[12], `require&sslrootcert=${encodeURIComponent(other.ca)}`), 'mismatch', 'a certificate for another host');
await says(to(P[11], 'require'), 'certificate', 'a certificate of nobody that this computer knows');
same([seenTls.user, seenTls.whole], ['', ''], 'and neither heard who it was');
wrongHost.close();
near.close();
overTls.close();
done('sign-in');
