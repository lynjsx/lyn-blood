# Limits

Lyn for Blood is version 0.1.0: **incubating, not released, not security-reviewed, and everything may change**. It needs exactly **Blood 0.0.23**, itself an early preview, whose makers say that it isn't ready for production.

The tests run on macOS with Apple silicon and on Ubuntu 24.04 (x86-64 and arm64). Windows doesn't work.

## Not there

- `call` with an address of another server; gates ("their own orders"), migrations written in Blood
- signing in with others, second factors
- files that are read piece by piece: one that a visitor sends is in memory while its function runs
- a query builder and models: the database speaks SQL here
- a kit of components, a graph in Studio, tests that open a page
- TLS and HTTP/2: use a web server in front

## In components

- `state`, `context`, `call` and `live` stand at the top of a component.
- `live` doesn't work yet in a component that the browser draws, one in a list that is a state for example. Read it in the component around it, and pass the value on.
- A return that depends on state needs a return with markup behind it.
- Markup in a `let` is drawn once, on the server: it can't depend on state or have handlers.
- The answer of a function that runs on the server can be shown (`{f(x)}`) and gone through (`for y in f(x)`), but not computed with (`f(x) + 1`). Put that into the function.
- `live` asks a function that never fails.

## In the browser

These run on the server only, and the compiler says so where you use them in a handler:

- the services, and `std` other than the readers of numbers (`std.num.parse_u64`, `parse_i64`, `parse_f64`), `std.num.min` and `max`, `std.text.ascii_lower_str` and `ascii_upper_str`
- `Map`, which can't travel between the two either
- methods of your own types that change their value, fail or use a service; generic functions, bytes; `sort_by_key` by something other than a text or a whole number
- `return`, `break` and `continue` inside of a value, `catch` in the middle of a line


## On the server

| | |
| --- | --- |
| Requests | an app runs one at a time in each process, so a slow query makes the others wait |
| Connections at the same time | 256 |
| A request | 1 MB, a form with files 50 MB |
| Time for one request | 30 seconds (`LYN_TIMEOUT`) |
| Sessions | 12 hours without a visit, 7 days at most |

- Limits of `@rate_limit` and the cache belong to one server; live channels, too, unless `LIVE_STORE=database` is set.
- While a statement runs, the time for the request doesn't count: it has a limit of its own, `?timeout=` in the [address of the database](databases.md).
- A call that waits in a function of the operating system isn't stopped by the time limit, only one that computes. See [the security policy](../SECURITY.md).

## Building

The first build of an app takes a few seconds, each change about a second. Blood's compiler has to be there; an app from `lynb build` runs without it.
