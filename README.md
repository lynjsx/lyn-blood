# Lyn for Blood

Web pages with state, written in [Blood](https://blood-lang.org): markup in a Blood function, handlers beside it, and functions of the server that the page calls like any other.

**Incubating, in development. There is no release, it is not security-reviewed, and everything may change.** It needs exactly Blood 0.0.23, which is itself an early preview that changes almost every day. It is a port of [Lyn](https://lynjsx.com); [Lyn for PHP](https://github.com/lynjsx/lyn-php) decides what each part of it means.

```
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
- `order_tickets(quantity)` in a handler asks the server. A function can be called from the browser because the browser's code calls it, and no other can: `open_tickets` above isn't reachable, and `lynb list` says what is. `@auth`, `@permission("key")` or `@rate_limit("10/60s")` above a function say who may.
- Values of the server go to the page only where the browser's code reads them, field by field, and only when the conditions around them hold there.
- Blood's compiler checks all of it, and its messages name the line in the `.lynb` file.
- A trap, an overflow, an endless loop or endless recursion ends one request, not the server.

## Try it

You need Blood **0.0.23**, exactly that one, on the `PATH` ([blood-lang.org](https://blood-lang.org), [source](https://github.com/anomalyco/blood)), a C compiler, `make`, and SQLite with its headers. So far it was only tried on macOS with Apple silicon.

```bash
git clone https://github.com/lynjsx/lyn-blood
cd lyn-blood
make                          # makes bin/lynb
./bin/lynb serve my-app       # a folder with ui/pages/Index.lynb in it: http://127.0.0.1:8080
```

`./bin/lynb help` names the other commands. The tests need Node.js 22 or newer, for the browser's side:

```bash
npm ci --ignore-scripts
make test
```

## What works, and what doesn't yet

Works, with tests: pages from files; components inside of components; state, handlers, attributes and text that follow it; `if`, `for` and `match` that follow it; calls of server functions with exact numbers; errors at their place in the source; stopping code that went wrong.

Not there yet:

- a component inside of a part that the browser draws, a component's own handlers as properties, `context`, `live`, `call`, and an early `return` that depends on state: each is a compile error that says so
- the database service `Db`, `Page`, sign-in from an app, sessions, jobs and the rest of the services: the server has them, an app in Blood can't reach them yet
- `lynb new`, `make`, `test` and the language server; examples and guides
- Lyn Studio and Lyn Admin open while developing, but still speak of another language in some places
- Linux wasn't tried; Windows doesn't work

## License

MIT, see [LICENSE](LICENSE). To report a security problem, see [SECURITY.md](SECURITY.md).
