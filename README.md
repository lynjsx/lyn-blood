# Lyn for Blood

Web pages with state, written in [Blood](https://blood-lang.org): markup in a Blood function, handlers beside it, and functions of the server that the page calls like any other.

**Version 0.1.0, incubating, in development. There is no release, it is not security-reviewed, and everything may change.** It needs exactly Blood 0.0.23, which is itself an early preview that changes almost every day. It is a port of [Lyn](https://lynjsx.com); [Lyn for PHP](https://github.com/lynjsx/lyn-php) decides what each part of it means.

```blood ui/pages/Tickets.lynb
struct Ticket { id: u64, name: str }

fn open_tickets() -> Vec<Ticket> {
    let all: Vec<Ticket> = [Ticket { id: 1, name: "Row 1" }, Ticket { id: 2, name: "Balcony" }]
    all
}

fn order_tickets(quantity: u64) -> str { "$quantity tickets ordered" }

fn Tickets() -> Node {
    let quantity = state(2)
    let answer = state("")
    let label = if quantity > 1 { "tickets" } else { "ticket" }

    return (
        <main>
            <b>{quantity}</b> {label}
            <button onClick={() => quantity += 1}>more</button>
            <button onClick={() => answer = order_tickets(quantity)}>Order</button>
            {if answer != "" { <p>{answer}</p> }}
            <ul>{for t in open_tickets() { <li key={t.id}>{t.name}</li> }}</ul>
        </main>
    )
}
```

This is a whole page: the file `ui/pages/Tickets.lynb` is the address `/tickets`. The ending `.lblood` means the same.

- The server draws the page. The browser gets JavaScript only for the parts that change.
- `state` makes a value that the page follows, and nothing else does. It reads as a plain value; a handler changes it.
- Handlers, and what is made of state in markup, are Blood, too. They run in the browser with the same result as on the server, whole numbers beyond 2^53 included. What can't is a compile error that says so.
- `order_tickets(quantity)` in a handler asks the server. A function that markup calls runs in the browser if it can, and on the server if it can't (it reads the database, or has a guard). A function can be called from outside because the browser's code asks for it, and no other can: `open_tickets` above isn't reachable, and `lynb list` says what is. `@auth`, `@permission("key")` or `@rate_limit("10/60s")` above a function say who may.
- The database, accounts, sessions, mail, files, cache and jobs are services of Blood: `Db.all("SELECT ...", ())` in a function, and the compiler writes the `needs`. In `lynb test` each test block gets a database of its own in memory.
- Values of the server go to the page only where the browser's code reads them, field by field, and only when the conditions around them hold there.
- Blood's compiler checks all of it, and its messages name the line in the `.lynb` file.
- A trap, an overflow, an endless loop or endless recursion ends one request, not the server.

## Try it

You need Blood **0.0.23**, exactly that one, on the `PATH` ([blood-lang.org](https://blood-lang.org), [source](https://github.com/anomalyco/blood)), a C compiler, `make`, and SQLite with its headers. The tests run on macOS with Apple silicon and on Linux (x86-64 and arm64).

```bash
git clone https://github.com/lynjsx/lyn-blood
cd lyn-blood
make                          # makes bin/lynb
./bin/lynb new my-app         # sign-up, sign-in and a dashboard; --minimal, --api and --saas make other ones
./bin/lynb migrate my-app
./bin/lynb serve my-app       # http://127.0.0.1:8080
```

`examples/board`, `examples/site` and `examples/kanban` (accounts, roles, live pages, files, jobs) are there to try and to read: `./bin/lynb serve examples/board`.

`./bin/lynb help` names the other commands. The tests need Node.js 22 or newer, for the browser's side:

```bash
npm ci --ignore-scripts
make test
```

Those with PostgreSQL and MySQL run when they get a server: `LYN_TEST_PGSQL=postgres://user:password@127.0.0.1/postgres` and `LYN_TEST_MYSQL=mysql://user:password@127.0.0.1/mysql`. They make databases of their own there, `lyn_blood_...`, and drop them.

The [guides](docs/README.md) begin with [Getting started](docs/getting-started.md). [llms.txt](llms.txt) is for programs that write apps.

## What works, and what doesn't yet

Works, with tests:

- pages from files, with values from their address, layouts and a page for wrong addresses; components with values, handlers and markup of their own, drawn by the server or by the browser
- state, `context` (a state that the whole page shares), `live` (a value that every open page asks for again after `Live.send`), handlers, attributes and text that follow it; `if`, `for`, `match` and an early `return` that follow it
- calls of server functions with exact numbers, refusals (`Refused`) that a handler can catch, endpoints with `@route`
- middleware: a function around every request, an address, a page or a function
- files from visitors: `file: Upload` in a function with `@route`, sent from a page with its progress, checked by what is in them, stored under a name of their own
- the services `Db` (SQLite, PostgreSQL, MySQL and MariaDB), `Page`, `Request`, `Auth`, `Session`, `Cache`, `Mail`, `Storage`, `Queue` with `@job`, `Live`, `Log`, `Env`; `@schedule`; `@service` with a process of its own
- `lynb new`, `serve`, `check`, `test`, `build`, `list`, `migrate`, `make:page`, `make:component`, `make:migration`
- marks such as `@auth` and `@rate_limit`, read strictly: one that is written wrongly is a mistake, not a guard that guards nothing
- Lyn Studio and Lyn Admin (`@admin`)
- `lynb lsp`, the language server for editors: mistakes, names, places (no editor plugin knows it yet)
- errors at their place in the source; stopping code that went wrong; some 11,000 results of the browser compared with those of the server

Not there yet:

- `call` with an address of another server, gates, migrations in Blood, social sign-in
- a query builder: the database speaks SQL
- in the browser's code: closures over what the server is asked for, `Map`, texts of bytes. Each is a compile error that says so
- a component kit
- Windows doesn't work

## License

MIT, see [LICENSE](LICENSE). To report a security problem, see [SECURITY.md](SECURITY.md).
