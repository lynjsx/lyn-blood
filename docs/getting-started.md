# Getting started

You need

- [Blood](https://blood-lang.org) **0.0.23**, exactly that one, with `blood` on the `PATH`,
- a C compiler and `make`,
- SQLite with its headers (`libsqlite3-dev` on Debian and Ubuntu; macOS has it).

Node.js is only needed for Lyn's own tests. The tests run on macOS with Apple silicon and on Ubuntu 24.04 (x86-64 and arm64).

```bash
git clone https://github.com/lynjsx/lyn-blood
cd lyn-blood
make
```

That makes `bin/lynb`. Put it on your `PATH`, or write its whole path.

## A new app

```bash
lynb new my-app
cd my-app
lynb migrate
lynb serve
```

Open http://127.0.0.1:8080, make an account at `/register`, and look at http://127.0.0.1:8080/_lyn/studio, which shows what the app has and does.

`lynb new` takes `--minimal` (one page, no accounts, no database), `--api` (endpoints without pages) and `--saas` (projects of which each account sees its own).

## A page

A file in `ui/pages` is a page. This is `ui/pages/Hello.lynb`, and its address is `/hello`:

```blood ui/pages/Hello.lynb
fn save_name(name: str) -> str fails { Refused } {
    if name.trim() == "" { fail Refused { text: "Who are you?" } }
    "Saved $name on the server"
}

fn Hello() -> Node {
    Page.title("Hello, Lyn")
    let name = state("")
    let said = state("")

    return (
        <main>
            <h1>Hello, {if name == "" { "stranger" } else { name }}!</h1>
            <input value={name} onInput={(e) => name = e.target.value} placeholder="Your name" />
            <p>{name.len()} bytes</p>
            <button onClick={() => said = save_name(name)} disabled={name == ""}>Save</button>
            <p>{said}</p>
        </main>
    )
}
```

While you type, the heading changes in the browser: Lyn made JavaScript of the `if` and of `name.len()`. "Save" asks the server, because a handler calls `save_name`.

```bash
lynb check     # every mistake, with its file and line
lynb serve     # changed files are on the page at once
```

## Where things are

```
my-app/
  lyn.json               settings
  .env                   secrets, and what differs between machines. Not for git
  ui/pages/              pages: the files are the addresses
  ui/components/         what pages are made of
  app/                   everything else: rules, queries, jobs
  public/                files that are served as they are
  database/migrations/   the tables, as .sql files
  storage/               files that the app keeps
  .lyn-cache/            what Lyn makes of it. It can be deleted at any time
```

- A `.lynb` file has Blood and markup. The ending `.lblood` means the same.
- A `.blood` file is Blood alone, and Lyn passes it on as it is.
- The namespace of a `.lynb` file is its path: what stands in `app/shop/orders.lynb` belongs to `app.shop`, so another file writes `app.shop.open_orders()`. Files of one folder see each other's names. A `namespace` line of your own is possible, too.

## The examples

```bash
lynb serve examples/board      # a sprint board: everything in the browser
lynb serve examples/site       # a tea shop: pages, search, a server call
lynb migrate examples/kanban   # a board for a team: accounts, roles, live pages, files, jobs
lynb serve examples/kanban
```

## Next

[Components](components.md), then [Limits](limits.md).
