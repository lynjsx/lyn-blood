// `lynb test`: test blocks beside the code, with a database in memory and what else the server has
import fs from 'node:fs';
import { app, run, check, same, done } from './lib.mjs';

const code = more => `struct Ticket { id: u64, name: str, price: f64 }
fn add(name: str, price: f64) -> u64 fails { Refused } {
    if name == "" { fail Refused { text: "A ticket needs a name" } }
    Db.run("INSERT INTO tickets (name, price) VALUES (?, ?)", (name, price)).id.to_u64()
}
fn tickets() -> Vec<Ticket> { Db.all("SELECT * FROM tickets ORDER BY id", ()) }
fn letter(to: str) -> bool { Mail.send(to, "Hello", "A letter") }
fn visits() -> u64 { let n: u64 = (Session.get<u64>("n") ?? 0) + 1; Session.set("n", n); n }
struct Me { id: u64, email: str }
fn me() -> str { let u: Option<Me> = Auth.user(); match u { .Some(m) => m.email.clone(), .None => "guest" } }

test "a new ticket is in the list" {
    let id = add("Rock", 12.5)?
    assert id == 1
    let l = tickets()
    assert l.len() == 1
    assert l[0].name == "Rock"
    assert l[0].price == 12.5
}
test "each test has a database of its own" { assert tickets().len() == 0 }
test "without a name it is refused" {
    let said = ""
    let _ = add("", 1.0) catch { Refused { text, .. } => { said = text.clone(); 0u64 } }
    assert said == "A ticket needs a name"
}
test "sessions, accounts and mail" {
    assert visits() == 1
    assert visits() == 2
    assert me() == "guest"
    Db.run("INSERT INTO users (id, email) VALUES (7, 'a@example.com')", ())
    Auth.login(7)
    assert me() == "a@example.com"
    assert letter("b@example.com")
    assert lyn.letters()[0] == "b@example.com: Hello: A letter"
}
fn when() -> i64 { std.sys.Clock.wall().ns }
test "the time, and a time of the test's own" {
    let before = std.sys.Clock.wall().ns
    assert before > 1000000000000000000
    assert when() >= before
    provide { std.sys.Clock.Fixed } { assert when() == 0 }
}
fn keep(file: Upload) -> str fails { Refused } { file.check(1000, ["image/*", "text/plain"])?; file.store("files") }
test "a file that somebody sends" {
    let png: [u8; 9] = [137, 80, 78, 71, 13, 10, 26, 10, 0]
    let path = keep(lyn.a_file("../x.php", png))?
    assert path.starts_with("files/") && path.ends_with(".png")
    let note = lyn.a_file("a.txt", std.bytes.of_str("Grün"))
    assert note.kind == "text/plain" && note.size == 5 && note.text() == .Some("Grün")
    assert Storage.get(keep(note)?) == .Some("Grün")
    assert keep(note)? != keep(note)?
    let said = ""
    let _ = keep(lyn.a_file("a.png", std.bytes.of_str("<svg/>"))) catch { Refused { text, .. } => { said = text.clone(); "" } }
    assert said.contains("isn't taken")
}
test "layers of one's own" {
    provide { Db.Memory } { assert tickets().len() == 0 }
}
${more}
fn Index() -> Node { <p>{tickets().len()}</p> }
`;
const files = more => ({
  'database/migrations/001.sql': "CREATE TABLE tickets (id INTEGER PRIMARY KEY, name TEXT, price REAL);\nCREATE TABLE users (id INTEGER PRIMARY KEY, email TEXT);\n-- down\nDROP TABLE tickets;\n",
  'app/prices.blood': 'namespace app.prices\npub fn twice(n: u64) -> u64 { n * 2 }\ntest "two times" { assert twice(2) == 4 }\npub fn thrice(n: u64) -> u64 { n * 3 }\n',
  'ui/pages/Index.lynb': code(more),
});
const good = app('good', files(''), { database: 'database/app.sqlite' });
const r = await run(['test', good]);
same(r.code, 0, 'lynb test', '');
check(/^8 passed, 0 failed$/m.test(r.out), 'and says how many', r.out);
check(!fs.existsSync(good + '/database/app.sqlite'), "the app's own database isn't touched");
same((await run(['check', good])).out.trim(), `OK: ${good}`, 'the same app builds without its tests');
const one = await run(['test', good, '--only=each test']);
check(/^1 passed, 0 failed$/m.test(one.out), 'one of them by its name', one.out);

const bad = app('bad', files('test "wrong" {\n    assert tickets().len() == 3\n}\ntest "sql" { let _ = Db.run("INSERT INTO nowhere VALUES (1)", ()) }\n'), {});
const b = await run(['test', bad]);
same(b.code, 1, 'a test that fails', '');
check(/^8 passed, 2 failed$/m.test(b.out), 'is counted', b.out);
check(/Index\.lynb:60/.test(b.out), 'and said with its place in the .lynb file', b.out);
check(/no such table: nowhere/.test(b.out), 'a statement that fails says why', b.out);
if (process.env.LYN_SHOW) console.log(b.out);
done('tests');
