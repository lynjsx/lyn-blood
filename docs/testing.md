# Testing

```bash
lynb check
```

compiles the whole app and names every mistake with its file and line. It ends with 1 when there is one.

## Tests

`test` blocks stand beside the code, in `.lynb` and in `.blood` files, as Blood has them:

```sql database/migrations/001_teas.sql
CREATE TABLE teas (id INTEGER PRIMARY KEY, name TEXT NOT NULL, packs INTEGER NOT NULL);
CREATE TABLE users (id INTEGER PRIMARY KEY, email TEXT NOT NULL);
```

```blood app/shop.lynb
struct Tea { id: u64, name: str, packs: u64 }
struct Me { id: u64, email: str }

fn teas() -> Vec<Tea> { Db.all("SELECT * FROM teas ORDER BY id", ()) }

fn add(name: str, packs: u64) -> u64 fails { Refused } {
    if name == "" { fail Refused { text: "A tea needs a name" } }
    Db.run("INSERT INTO teas (name, packs) VALUES (?, ?)", (name, packs)).id.to_u64()
}

fn letter_to_me() -> bool {
    let me: Option<Me> = Auth.user()
    match me { .Some(m) => Mail.send(m.email, "Hello", "A letter"), .None => false }
}

test "a new tea is in the list" {
    add("Assam", 3)?
    assert teas().len() == 1
    assert teas()[0].name == "Assam"
}

test "without a name it is refused" {
    let said = ""
    let _ = add("", 1) catch { Refused { text, .. } => { said = text.clone(); 0u64 } }
    assert said == "A tea needs a name"
}

test "who is signed in gets a letter" {
    assert !letter_to_me()
    Db.run("INSERT INTO users (id, email) VALUES (7, 'ann@example.com')", ())
    Auth.login(7)
    assert letter_to_me()
    assert lyn.letters()[0] == "ann@example.com: Hello: A letter"
}
```

```bash
lynb test
lynb test --only=letter    # those with this in their name
```

Each test has a database of its own in memory, with the app's migrations. Sessions, accounts, letters, files and the cache are only remembered for the length of the test, jobs aren't run, and nothing of the real app is touched. [A file that a visitor sends](uploads.md#in-tests) is made with `lyn.a_file(..)`. Components can't be opened and clicked in a test yet.
