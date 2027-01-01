# Services

What the server has for an app are services of Blood. In a `.lynb` file their names stand alone, and Lyn writes the `needs`. In a `.blood` file you write what Blood asks for:

```blood app/stock.blood
namespace app.stock

pub struct Tea { id: u64, name: str, packs: u64 }

pub fn low(below: u64) -> Vec<Tea> needs { lyn.Db } fails { lyn.DbError } {
    lyn.Db.all("SELECT id, name, packs FROM teas WHERE packs < ? ORDER BY name", lyn.values(below))?
}
```

## Database

SQLite, in the file that `"database"` in `lyn.json` names, or a server: [PostgreSQL, MySQL and MariaDB](databases.md). Tables are made by migrations, `.sql` files that run once, in the order of their names:

```sql database/migrations/2026_01_01_teas.sql
CREATE TABLE teas (id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, packs INTEGER NOT NULL DEFAULT 0, note TEXT);
CREATE TABLE users (id INTEGER PRIMARY KEY, email TEXT NOT NULL UNIQUE, password TEXT NOT NULL, role TEXT NOT NULL DEFAULT 'user');

-- down
DROP TABLE users;
DROP TABLE teas;
```

```bash
lynb migrate             # runs what hasn't run
lynb migrate:rollback    # undoes the last batch
```

```blood app/teas.lynb
struct Tea { id: u64, name: str, packs: u64, note: Option<str> }

fn all() -> Vec<Tea> { Db.all("SELECT * FROM teas ORDER BY name", ()) }
fn find(id: u64) -> Option<Tea> { Db.first("SELECT * FROM teas WHERE id = ?", id) }
fn count() -> u64 { Db.value<u64>("SELECT count(*) FROM teas", ()) ?? 0 }

fn add(name: str, packs: u64) -> u64 fails { Refused } {
    let done = Db.run("INSERT INTO teas (name, packs) VALUES (?, ?)", (name, packs)) catch { _ => fail Refused { text: "There is a $name already" } }
    done.id.to_u64()
}

fn move_packs(from: u64, to: u64, packs: u64) -> bool {
    Db.begin()
    let took = Db.run("UPDATE teas SET packs = packs - ? WHERE id = ? AND packs >= ?", (packs, from, packs)).changes
    let gave = Db.run("UPDATE teas SET packs = packs + ? WHERE id = ?", (packs, to)).changes
    if took != 1 || gave != 1 { Db.rollback(); return false }
    Db.commit()
    true
}
```

- A row becomes a struct by the names of its columns. A column that can be NULL is an `Option`. With one column the list can hold the values themselves: `let names: Vec<str> = Db.all("SELECT name FROM teas", ())`.
- **Values stand behind the statement**, for its question marks: `()` for none, one alone, several in brackets. A visitor's text never belongs into the statement itself.
- Bytes are a `Vec<u8>`, in a `BLOB`. [All kinds of values](databases.md#values).
- `Db.run` gives `changes`, how many rows it changed, and `id`, that of a row it added.
- A statement that fails ends the call, and the server's log says why, with the line. `catch` it where the app knows better, as in `add`.
- What is left open at the end of a request, because of a trap for example, is rolled back.

## Accounts

`lynb new` makes an app with sign-up and sign-in. This is what they are made of:

```blood app/accounts.lynb
struct Row { id: u64, password: str }
struct Account { id: u64, email: str, role: str }

@rate_limit("10/5m")
fn sign_in(email: str, password: str) fails { Refused } {
    let row: Option<Row> = Db.first("SELECT id, password FROM users WHERE email = ?", email)
    let hash = match row { .Some(r) => r.password.clone(), .None => "" }
    if !Auth.verify(password, hash) { fail Refused { text: "Email and password don't belong together" } }
    if row is .Some(r) { Auth.login(r.id) }
}

fn sign_up(email: str, password: str) fails { Refused } {
    if password.len() < 8 { fail Refused { text: "A password has 8 characters or more" } }
    let made = Db.run("INSERT INTO users (email, password) VALUES (?, ?)", (email, Auth.hash(password))) catch { _ => fail Refused { text: "This doesn't work with that address" } }
    Auth.login(made.id.to_u64())
}

fn sign_out() { Auth.logout() }
fn me() -> Option<Account> { Auth.user() }
```

`Auth.verify` with an empty hash takes as long as with a real one, so nobody can measure which addresses have accounts. `"auth": { "table": "users" }` in `lyn.json` says where the accounts are; `Auth.user()` gives its row as a struct of yours.

### Permissions

A role is the column `role` of an account. What a role may is said when the server starts:

```blood app/office.lynb
@boot
fn office() {
    Auth.permission("orders.pay", "Orders", "Mark an order as paid")
    Auth.role("clerk", "orders.*")
    Auth.deny("clerk", "orders.refund")
}

@permission("orders.pay")
fn pay(id: u64) -> bool { Db.run("UPDATE teas SET packs = packs - 1 WHERE id = ?", id).changes == 1 }

fn may_refund() -> bool { Auth.can("orders.refund") }
```

Roles can also be given permissions in Lyn Admin.

## One visitor, and everybody

```blood app/visits.lynb
fn visits() -> u64 {
    let n: u64 = (Session.get<u64>("visits") ?? 0) + 1
    Session.set("visits", n)
    n
}

fn best_teas() -> Vec<str> {
    if Cache.get<Vec<str>>("best") is .Some(known) { return known }
    let list: Vec<str> = Db.all("SELECT name FROM teas ORDER BY packs LIMIT 3", ())
    Cache.set("best", list, 60)
    list
}
```

`Session` remembers small things about one visitor, also without an account. `Cache` keeps a value for everybody for so many seconds; `Cache.increment(key, by, seconds)` counts.

## Mail, files, settings

```blood app/letters.lynb
fn welcome(to: str) -> bool { Mail.send(to, "Welcome", "Good to have you, $to!") }

fn keep_note(id: u64, text: str) -> str {
    Storage.put("notes/$id.txt", text)
    Storage.url("notes/$id.txt", 600)
}
fn note(id: u64) -> str { Storage.get("notes/$id.txt") ?? "nothing yet" }

fn shop_name() -> str { let name = Env.get("SHOP_NAME"); if name == "" { "Tea" } else { name } }
```

- While you develop, letters aren't sent: Studio shows them. For real ones, `MAIL_DRIVER=smtp` and `SMTP_HOST`, `SMTP_PORT`, `SMTP_USERNAME`, `SMTP_PASSWORD` and `MAIL_FROM` stand in `.env`.
- `Storage` keeps files in `storage/`, and no path leads out of it. `Storage.url` gives an address that works for so many seconds.
- `Log.write("..")` writes a line for the developer in the terminal.
- The time is Blood's own: `std.sys.Clock.wall()` is the time of day, `std.sys.Clock.now()` counts nanoseconds for measuring, and `std.sys.Clock.sleep(..)` waits. A test puts a time of its own in their place with `provide { std.sys.Clock.Fixed } { .. }`.

## Jobs, and work at set times

```blood app/jobs.lynb
struct Letter { to: str, tea: str }

@job("letters")
fn send_letter(l: Letter) { Mail.send(l.to, "Your order", "${l.tea} is on its way") }

fn order(to: str, tea: str) { Queue.add("letters", app.Letter { to, tea }) }

@schedule("0 7 * * *")
fn each_morning() { Db.run("DELETE FROM teas WHERE packs = 0 AND note = 'old'", ()) }
```

A job runs after the answer has gone out. One that fails is tried again later, three times in all; `lynb queue:failed` names those that failed for good. `lynb serve` does the jobs and schedules itself; `lynb queue:work` and `lynb schedule:work` are processes of their own.

## Live pages

`live(channel, f(x))` is a state that every open page asks for again after `Live.send(channel)`:

```blood ui/pages/rooms/[id].lynb
struct Message { id: u64, text: str }

fn messages(room: u64) -> Vec<Message> { Db.all("SELECT id, text FROM messages WHERE room = ? ORDER BY id", room) }

@rate_limit("30/1m")
fn say(room: u64, text: str) {
    Db.run("INSERT INTO messages (room, text) VALUES (?, ?)", (room, text))
    Live.send("room:$room")
}

fn Room(id: u64) -> Node {
    let list = live("room:$id", messages(id))
    let draft = state("")
    return (
        <main>
            <ul>{for m in list { <li key={m.id}>{m.text}</li> }}</ul>
            <form onSubmit={(e) => { e.preventDefault(); say(id, draft); draft = "" }}>
                <input value={draft} onInput={(e) => draft = e.target.value} />
            </form>
        </main>
    )
}
```

```blood app/channels.lynb
@boot
fn channels() { Live.allow("room:*", "auth") }
```

**Nobody may follow a channel without a rule.** `"public"` is everybody, `"auth"` who is signed in, `"role:staff"` who has that role, and `"owner"` the account whose number stands behind the last colon: account 7 may follow `user:7`. Of `job:12` that is who the job was made for, with `Queue.add_for(owner, "letters", value)`.

What travels over the channel is only that something changed. The page then calls the function again, and its guard decides anew. After `Db.begin()`, send behind `Db.commit()`.
