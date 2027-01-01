# PostgreSQL, MySQL and MariaDB

An app begins with SQLite, a file. For a database server, put its address into `.env`:

```ini
DATABASE_URL=postgres://shop:a-long-password@db.example.com/shop
# or DATABASE_URL=mysql://shop:a-long-password@db.example.com/shop
```

It wins over `"database"` in `lyn.json`, and everything goes there: your tables, and Lyn's own for sessions, permissions, jobs, schedules and migrations. There is nothing to install, Lyn speaks to the server itself. The database has to be there already; `lynb migrate` makes the tables. Signs such as `@`, `:`, `/` and `%` in a password are written as `%40`, `%3A`, `%2F` and `%25`.

The tests run against PostgreSQL 17 and MySQL 8.4, and by hand against MariaDB 12. Others may work.

| at the end of the address | |
| --- | --- |
| nothing | TLS, unless the server is this computer or on a private network |
| `?sslmode=require` | TLS always. The certificate has to be from an authority that this computer trusts, and for this host |
| `?sslmode=require&sslrootcert=/etc/db-ca.pem` | the same with an authority of your own |
| `?sslmode=no-verify` | TLS with any certificate: nobody who only listens can read along, but whoever is in between can |
| `?sslmode=disable` | no TLS |
| `&timeout=20` | a statement may take 20 seconds; 60 when you say nothing |

TLS needs OpenSSL 3 on the computer that runs the app. The user should own this one database and no other.

## One SQL for all of them

`Db` is the same everywhere, and `lynb test` always runs on SQLite in memory. So it pays to write SQL that each of them takes:

```sql database/migrations/2026_01_01_orders.sql
CREATE TABLE orders (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    email VARCHAR(190) NOT NULL UNIQUE,
    price NUMERIC(12,2) NOT NULL,
    paid BOOLEAN NOT NULL DEFAULT FALSE,
    bill BLOB,
    made_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP
);
-- down
DROP TABLE orders;
```

- `INTEGER PRIMARY KEY AUTOINCREMENT` in a migration is an id that counts up by itself, on all of them: Lyn says it as the server wants it. Columns that point to one are `BIGINT`, with `FOREIGN KEY (order_id) REFERENCES orders (id)` on a line of its own.
- MySQL wants a length for a text that is unique or has a first value: `VARCHAR(190)`.
- Bytes are `BLOB` in SQLite and MySQL (`LONGBLOB` above 64 KB), and `BYTEA` in PostgreSQL. SQLite takes that word as well, so the tests of an app on PostgreSQL go on working.
- Values are `?` everywhere. A `?` that PostgreSQL has for JSON is written `??`.
- `"name"` is a name and `'text'` is a text, also on MySQL, and `||` puts texts together.
- MySQL finds `Ann@example.com` when you ask for `ann@example.com`; the others don't. Write such values in one way, as `lynb new` does.
- After a statement that failed inside of a transaction PostgreSQL takes nothing more before the end, and `Db.commit()` fails. Put what may fail into a `Db.begin()` of its own inside.
- MySQL can't take back `CREATE TABLE` and `ALTER TABLE`. When a migration fails there, what ran before it stays: put one change into each file.

## Values

```blood app/orders.lynb
struct Order { id: u64, email: str, price: str, paid: bool, bill: Option<Vec<u8>>, made_at: str }

fn order(id: u64) -> Option<Order> { Db.first("SELECT * FROM orders WHERE id = ?", id) }

fn add(email: str, price: str, bill: Vec<u8>) -> u64 {
    Db.run("INSERT INTO orders (email, price, bill) VALUES (?, ?, ?)", (email, price, bill)).id.to_u64()
}
fn total() -> f64 { Db.value<f64>("SELECT sum(price) FROM orders", ()) ?? 0.0 }
```

| in Blood | in the database |
| --- | --- |
| `i64` and the smaller ones, `bool` | whole numbers; a `BOOLEAN` is a `bool` everywhere |
| `u64` | up to 9223372036854775807 a whole number. Above that it takes `NUMERIC(20)` in PostgreSQL, `BIGINT UNSIGNED` in MySQL, and `TEXT` in SQLite, which has no such number |
| `f64` | `DOUBLE PRECISION`. NaN and the infinite ones become `NULL` |
| `str` | every text. PostgreSQL takes none with a zero character in it: the statement fails |
| `str`, or `f64` | `NUMERIC(12,2)`: the text is `"12.50"`, where no cent gets lost |
| `str` | dates and times, in UTC: `"2026-12-25"`, `"2026-12-25 07:08:09"`. `std.time.parse_date` reads the first. PostgreSQL adds parts of a second when the column isn't `TIMESTAMP(0)` |
| `Vec<u8>` | bytes. Large files belong into [Storage](services.md#mail-files-settings): a megabyte takes about a tenth of a second here |
| `Option<T>` | a column that can be `NULL` |

`Db.run(..).id` is the id of the row that an `INSERT` added, and 0 after other statements.

## One connection

An app process has one connection, and its requests and jobs use it one after another. Whatever one of them leaves there is gone before the next begins: an open transaction is rolled back, also after a trap; temporary tables, locks by name or number, variables and settings (`SET`) go. What `@boot` sets with `SET` counts for all, also after a new connection.

- A statement that takes longer than `timeout` ends on the server, too, and `Db.run` or `Db.all` fails. `LYN_TIMEOUT` stops code that computes; while the database works it waits for the answer.
- When the server can't be reached, `lynb serve` doesn't start and says why. When it goes away later, statements fail and the visitor gets a 500, and Lyn connects again as soon as it is back.
- Two servers of one app share accounts, sessions, jobs and schedules: a job runs once. With `LIVE_STORE=database` in `.env` their live pages follow each other. Limits of `@rate_limit` and the cache belong to each one.
