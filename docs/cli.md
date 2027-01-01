# Commands and settings

| | |
| --- | --- |
| `lynb new <dir>` | a new app. `--minimal`, `--api`, `--saas`; `--ext=lblood` for files that end in `.lblood` |
| `lynb serve [dir]` | the server; a changed file is on the page at once. `--port 3000`, `--host 0.0.0.0` |
| `lynb check [dir]` | compiles everything and names every mistake |
| `lynb test [dir]` | runs the [tests](testing.md) |
| `lynb list [dir]` | pages, endpoints, and the functions that can be called from outside, and by whom. `--json` for programs |
| `lynb build [dir]` | makes a folder (`--out=dist`) that runs without Blood and without the source |
| `lynb compile <file>` | prints the Blood and the JavaScript made from a file |
| `lynb clear [dir]` | deletes the cache folder, never a file of the app |
| `lynb make:page`, `make:component`, `make:migration` | a new file to start from |
| `lynb migrate`, `migrate:rollback`, `migrate:status` | [migrations](services.md#database) |
| `lynb queue:work`, `queue:stats`, `queue:failed`, `schedule:list`, `schedule:run`, `schedule:work` | [jobs and schedules](services.md#jobs-and-work-at-set-times) |
| `lynb service:keygen`, `split:plan` | an app in several processes: functions with `@service("billing")` run in one of their own, `lynb serve --split` starts them all |
| `lynb lsp` | the language server, which an editor starts |

`dir` is the current folder when you leave it out.

## lyn.json

```json
{
    "name": "Tea",
    "sources": ["ui", "app"],
    "pages": "ui/pages",
    "components": "ui/components",
    "extension": "lynb",
    "public": "public",
    "cache": ".lyn-cache",
    "navigation": "spa",
    "database": "database/app.sqlite",
    "migrations": "database/migrations",
    "auth": { "table": "users" },
    "port": 8080
}
```

Each key can be left out. `"sources"` are the folders with code; `"navigation": "mpa"` lets the browser load each page anew; `"lang"` is the language of the pages; `"sessionCookie"` another name for the cookie, for two apps on one host; `"admin"` takes `title`, `permission`, `autoDiscover` and `includeAll`.

## .env

`lynb new` writes `.env` with a random `APP_KEY`. It doesn't belong into git. What the environment says goes before it.

| | |
| --- | --- |
| `APP_ENV` | `production` for visitors: no Studio, no messages of mistakes |
| `APP_KEY` | signs cookies and addresses: 32 characters or more, from `openssl rand -hex 32` |
| `DATABASE_URL` | the address of a [PostgreSQL, MySQL or MariaDB server](databases.md), in place of `"database"` in `lyn.json` |
| `LIVE_STORE` | `database`: live pages follow each other over two servers of the app |
| `TRUSTED_PROXIES` | the address of the web server in front |
| `LYN_TIMEOUT` | how many seconds a request may take: 30 |
| `LYN_KEEP_ALIVE_SECONDS` | how long a connection waits for its next request: 5. 0 closes it after each answer |
| `LYN_JOBS` | `off`: this server runs no jobs and schedules |
| `LYN_BLOOD` | where Blood is, when it isn't on the `PATH` |

`Env.get("SHOP_NAME")` reads one of your own.

## Studio and Admin

`/_lyn/studio` is for you while you develop: requests, statements, letters, jobs, events, and what the app consists of. It isn't there in production.

`/_lyn/admin` is for those who run the app. A function with `@admin` becomes a table, a number, a form or a button there:

```blood app/desk.lynb
struct Order { id: u64, tea: str, paid: bool }

@admin(title: "Orders", type: "table", group: "Shop")
@permission("orders.see")
fn orders(search: str) -> Vec<Order> { Db.all("SELECT id, tea, paid FROM orders WHERE tea LIKE ? ORDER BY id", "%$search%") }

@admin(title: "Mark as paid", type: "form", group: "Shop", confirm: "Is it paid?")
@permission("orders.pay")
fn mark_paid(id: u64) -> str { if Db.run("UPDATE orders SET paid = 1 WHERE id = ?", id).changes == 1 { "Done" } else { "There is no such order" } }
```

Each parameter gets a field. In production an account with the role `admin`, or with the permission `admin.access`, gets in.

## On a server

```bash
lynb check
lynb build --out=dist
```

`dist` runs on a computer of the same kind without Blood and without your source: `lynb serve dist`, always in production. It needs an `APP_KEY` in its `.env`, SQLite's library, and a web server in front of it for TLS. Lyn for Blood is incubating and not security-reviewed: don't do this with an app that matters.
