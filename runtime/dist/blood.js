// What Blood does and JavaScript doesn't: whole numbers that are exact and stop at their end, text counted in bytes, lists that
// end, values that are copies. Each of these gives what the same line gives on the server, or throws an Error that says why not.
// A whole number is a JavaScript number up to 2^53 - 1, and beyond it its digits as a text ("9007199254740993"): it is written
// that way in JSON, too, so it never becomes another number on its way.
(function (w) {
  "use strict";
  // (a trap: it ends the handler, and no catch in it hears of it)
  const fail = (m) => { throw Object.assign(new Error(m), { trap: true }); };
  const unfit = (m) => { throw new Error(m); };
  const enc = new TextEncoder(), dec = new TextDecoder("utf-8", { fatal: true });
  const ascii = (s) => { for (let i = 0; i < s.length; i++) if (s.charCodeAt(i) > 127) return false; return true; };
  const own = (o, k) => Object.prototype.hasOwnProperty.call(o, k);
  const isObj = (x) => x !== null && typeof x === "object";
  const safe = Number.isSafeInteger;
  const ENDS = {};
  for (const n of [8, 16, 32, 64]) { ENDS["u" + n] = [0n, (1n << BigInt(n)) - 1n]; ENDS["i" + n] = [-(1n << BigInt(n - 1)), (1n << BigInt(n - 1)) - 1n]; }
  const TOP = { u8: 255, u16: 65535, u32: 4294967295, i8: 127, i16: 32767, i32: 2147483647 };
  const tell = (b) => { const n = Number(b); return safe(n) ? n : String(b); };
  const over = (op, t) => fail("Overflow: " + op + " leaves the numbers that a " + t + " can hold");
  // the result of a computation with whole numbers, in its type
  const fit = (r, t, op) => { const e = ENDS[t]; return r < e[0] || r > e[1] ? over(op, t) : tell(r); };
  const small = (r, t) => safe(r) && (t === "i64" || (t === "u64" ? r >= 0 : r <= TOP[t] && r >= (t[0] === "u" ? 0 : -TOP[t] - 1)));
  const bits = (b, t) => typeof b === "number" && b >= 0 && b < Number(t.slice(1)) ? b : fail("Shift by " + b + " of a " + t);
  const num = (x) => typeof x === "number";
  const at = (a, i) => num(i) && i >= 0 && i < a.length ? i : fail("Index out of bounds: " + i + " of " + a.length);

  const asked = new WeakMap(); // the newest question of each call(...) of a component

  const $b = {
    // find.run(word): what the page shows meanwhile and afterwards. An answer to an older question is dropped
    async run(s, name, ask) {
      if (!asked.has(s)) asked.set(s, {});
      const all = asked.get(s), no = all[name] = (all[name] || 0) + 1;
      const put = (x) => { if (all[name] === no) s[name] = Object.assign({}, s[name], x); };
      const q = ask((n) => put({ progress: n }));
      put({ loading: true, status: "loading", error: "", code: 0, progress: 0 });
      try { const data = await q; put({ data, loading: false, status: "success", code: 200, progress: 100 }); }
      catch (f) {
        put({ loading: false, status: "error", error: f.message, code: f.status || 0 });
        if (f.trap) throw f;
      }
    },
    // a function that takes files: a form to its address. tell(n) hears how much of it has gone out, in percent
    send(method, url, fields, tell) {
      const form = new FormData(), x = new XMLHttpRequest();
      for (const [k, v] of fields) for (const one of isObj(v) && !(v instanceof Blob) ? Array.from(v) : [v]) if (one !== null && one !== undefined) form.append(k, one instanceof Blob ? one : String(one));
      return new Promise((done, failed) => {
        const no = (text, status) => failed(Object.assign(new Error(text), { status }));
        x.open(method, url);
        x.setRequestHeader("Accept", "application/json");
        x.upload.onprogress = (e) => { if (e.lengthComputable && e.total) tell(Math.min(100, Math.round(e.loaded / e.total * 100))); };
        x.onload = () => {
          let r = null;
          try { r = JSON.parse(x.responseText); } catch { /* not JSON */ }
          if (x.status >= 200 && x.status < 300) done(r); else no(isObj(r) && typeof r.error === "string" ? r.error : x.status === 413 ? "The file is too large" : "HTTP " + x.status, x.status);
        };
        x.onerror = () => no("Could not reach the server", 0);
        x.send(form);
      });
    },
    // std.text.parse_u64 and its like: the whole text is the number, or it is a failure
    parse(s, t) {
      const word = t === "f64" && /^([+-]?)(?:(inf(?:inity)?)|nan)$/i.exec(s);
      if (word) return !word[2] ? NaN : word[1] === "-" ? -Infinity : Infinity;
      if (t === "f64") return /^[+-]?(\d+\.?\d*|\.\d+)(e[+-]?\d+)?$/i.test(s) ? Number(s) : unfit("Malformed");
      if (!(t === "u64" ? /^\+?\d+$/ : /^[+-]?\d+$/).test(s)) unfit("Malformed");
      const r = BigInt(s.replace("+", "")), e = ENDS[t];
      return r < e[0] || r > e[1] ? unfit("Overflow") : tell(r);
    },
    add(a, b, t) { if (num(a) && num(b)) { const r = a + b; if (small(r, t)) return r; } return fit(BigInt(a) + BigInt(b), t, "+"); },
    sub(a, b, t) { if (num(a) && num(b)) { const r = a - b; if (small(r, t)) return r; } return fit(BigInt(a) - BigInt(b), t, "-"); },
    mul(a, b, t) { if (num(a) && num(b)) { const r = a * b; if (small(r, t)) return r + 0; } return fit(BigInt(a) * BigInt(b), t, "*"); },
    div(a, b, t) { if (b === 0) fail("Division by zero"); return num(a) && num(b) && b !== -1 ? Math.trunc(a / b) + 0 : fit(BigInt(a) / BigInt(b), t, "/"); },
    rem(a, b, t) { if (b === 0) fail("Division by zero"); if (b === -1) $b.div(a, b, t); return num(a) && num(b) ? (a % b) + 0 : fit(BigInt(a) % BigInt(b), t, "%"); },
    and(a, b) { return tell(BigInt(a) & BigInt(b)); },
    or(a, b) { return tell(BigInt(a) | BigInt(b)); },
    xor(a, b) { return tell(BigInt(a) ^ BigInt(b)); },
    // the bits that a shift moves out are gone; one by as many bits as the type has, or by less than 0, is a mistake
    shl(a, b, t) { return $b.to(tell(BigInt(a) << BigInt(bits(b, t))), t); },
    shr(a, b, t) { return tell(BigInt(a) >> BigInt(bits(b, t))); },
    lt(a, b) { return num(a) && num(b) ? a < b : BigInt(a) < BigInt(b); },
    // std.num.min and max: the first one if they are equal, the other one beside a NaN
    min(a, b) { return a !== a ? b : b !== b ? a : (num(a) && num(b) ? b < a : BigInt(b) < BigInt(a)) ? b : a; },
    max(a, b) { return a !== a ? b : b !== b ? a : (num(a) && num(b) ? b > a : BigInt(b) > BigInt(a)) ? b : a; },
    // x.to_u8(): what is too large is cut off, as Blood does it
    to(a, t) { if (num(a) && small(a, t)) return a; const n = Number(t.slice(1)); return tell(t[0] === "u" ? BigInt.asUintN(n, BigInt(a)) : BigInt.asIntN(n, BigInt(a))); },
    // an f64 that JSON has no number for came as a text
    f(x) { return typeof x === "string" ? (x === "NaN" ? NaN : x === "inf" ? Infinity : x === "-inf" ? -Infinity : Number(x)) : x; },
    n(x) { return Number.isFinite(x) ? x : x !== x ? "NaN" : x > 0 ? "inf" : "-inf"; },
    // an f64 as text: 2.0, 0.000123, 1e16
    num(x) {
      x = $b.f(x);
      if (x !== x) return "NaN";
      if (x === Infinity) return "inf";
      if (x === -Infinity) return "-inf";
      if (Object.is(x, -0)) return "-0.0";
      const s = String(x), a = Math.abs(x);
      if (a !== 0 && (a >= 1e16 || a < 1e-4)) return x.toExponential().replace("e+", "e");
      return s.includes(".") ? s : s + ".0";
    },

    // ---- text, in bytes ----
    len(s) { return ascii(s) ? s.length : enc.encode(s).length; },
    byte(s, i) { const b = enc.encode(s); return b[at(b, i)]; },
    cut(s, lo, hi) {
      const b = ascii(s) ? s : enc.encode(s), n = b.length;
      if (hi === undefined) hi = n;
      if (!(num(lo) && num(hi)) || lo < 0 || hi < lo || hi > n) fail("Slice out of bounds: " + lo + ".." + hi + " of " + n);
      if (b === s) return s.slice(lo, hi);
      if ((b[lo] & 192) === 128 || (b[hi] & 192) === 128) fail("The slice " + lo + ".." + hi + " cuts a character in two");
      return dec.decode(b.subarray(lo, hi));
    },
    cmp(a, b) { // by bytes, which is by code points
      if (a === b) return 0;
      const x = Array.from(a), y = Array.from(b);
      for (let i = 0; i < x.length && i < y.length; i++) if (x[i] !== y[i]) return x[i].codePointAt(0) < y[i].codePointAt(0) ? -1 : 1;
      return x.length < y.length ? -1 : 1;
    },
    trim(s) { return s.replace(/^[ \t\n\r\f\v]+|[ \t\n\r\f\v]+$/g, ""); },
    ascii_lower(s) { return s.replace(/[A-Z]+/g, (x) => x.toLowerCase()); },
    ascii_upper(s) { return s.replace(/[a-z]+/g, (x) => x.toUpperCase()); },
    split(s, by) { if (by === "") fail("split needs a text to split by"); return s.split(by); },
    lines(s) { const l = s.split("\n"); if (l[l.length - 1] === "") l.pop(); return l.map((x) => x.endsWith("\r") ? x.slice(0, -1) : x); },
    replace(s, a, b) { return a === "" ? s : s.split(a).join(b); },

    // ---- lists and values: none is changed, each change makes a new one ----
    at(a, i) { return a[at(a, i)]; },
    sort(a, whole) { return a.slice().sort(whole ? $b.order : $b.cmp); },
    order(x, y) { return $b.lt(x, y) ? -1 : $b.lt(y, x) ? 1 : 0; },
    sort_by(a, f) { return a.slice().sort(f); },
    sort_by_key(a, f, whole) { const c = whole ? $b.order : $b.cmp; return a.map((x) => [f(x), x]).sort((x, y) => c(x[0], y[0])).map((x) => x[1]); },
    get(a, i) { return num(i) && i >= 0 && i < a.length ? a[i] : null; },
    part(a, lo, hi) { if (hi === undefined) hi = a.length; if (!(num(lo) && num(hi)) || lo < 0 || hi < lo || hi > a.length) fail("Slice out of bounds: " + lo + ".." + hi + " of " + a.length); return a.slice(lo, hi); },
    many(x, n) { return new Array(n).fill(x); },
    range(a, b, all) {
      if (!num(a) || !num(b)) fail("The browser doesn't count beyond 2^53");
      const l = [], end = all ? b : b - 1;
      if (end - a > 1e7) fail("A range of " + (end - a + 1) + " is too long for the browser");
      for (let i = a; i <= end; i++) l.push(i);
      return l;
    },
    has(a, x) { for (const y of a) if ($b.eq(x, y)) return true; return false; },
    eq(a, b) {
      if (a === b) return true;
      if (!isObj(a) || !isObj(b)) return false;
      if (Array.isArray(a)) return Array.isArray(b) && a.length === b.length && a.every((x, i) => $b.eq(x, b[i]));
      const k = Object.keys(a);
      return k.length === Object.keys(b).length && k.every((x) => own(b, x) && $b.eq(a[x], b[x]));
    },
    put(o, way, v) {
      if (way.length === 0) return v;
      const k = way[0];
      if (Array.isArray(o)) { const l = o.slice(); l[at(o, Number(k))] = $b.put(o[k], way.slice(1), v); return l; }
      if (!isObj(o)) fail("There is nothing to change here");
      return Object.assign({}, o, { [k]: $b.put(o[k], way.slice(1), v) });
    },
    push(a, x) { return [...a, x]; },
    clear() { return []; },
    pop(a) { return a.slice(0, -1); },
    remove(a, i) { at(a, i); return a.filter((_, j) => j !== i); },
    swap_remove(a, i) { at(a, i); const l = a.slice(), last = l.pop(); if (i < l.length) l[i] = last; return l; },
    insert(a, i, x) { if (!(i >= 0 && i <= a.length)) fail("Index out of bounds: " + i + " of " + a.length); const l = a.slice(); l.splice(i, 0, x); return l; },
    truncate(a, n) { return a.slice(0, n); },
    reverse(a) { return a.slice().reverse(); },
    kids(f) { const l = []; f(l); return l; },
  };
  w.$b = $b;
  if (typeof module !== "undefined") module.exports = $b;
})(typeof window !== "undefined" ? window : globalThis);
