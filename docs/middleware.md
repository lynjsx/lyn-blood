# Middleware

A middleware is a function of the app that runs around pages, endpoints and server functions. It lets a request through, answers it itself, or adds something to the answer. What makes it one is its only parameter, `next: Next`:

```blood app/doors.lynb
/// around every request
@middleware
fn log_it(next: Next) {
    let begun = std.sys.Clock.wall()
    next.run()
    Log.write("${Request.method()} ${Request.path()}: ${Response.status()} in ${(std.sys.Clock.wall().ns - begun.ns) / 1000000} ms")
}

/// around /staff and every address below it, such as /staff/plan, but not /staffing
@middleware("/staff")
fn staff_only(next: Next) {
    if !Auth.signed_in() { Page.redirect("/login") }
    next.run()
    Response.set_header("X-Robots-Tag", "noindex")
}

/// around what names it
fn opening_hours(next: Next) fails { Refused } {
    if Env.get("SHOP_CLOSED") == "true" { fail Refused { text: "The shop is closed", status: 503 } }
    Request.set("till", 3u64)
    next.run()
}
```

```blood ui/pages/Till.lynb
@middleware("opening_hours")
fn sell(tea: str) -> str { "$tea, till ${Request.get<u64>("till") ?? 0}" }

@route("POST", "/api/sales")
@middleware("opening_hours")
fn sale(tea: str) -> str { sell(tea) }

@middleware("opening_hours")
fn Till() -> Node {
    let sold = state("")
    return <main><button onClick={() => sold = sell("Assam")}>Sell</button>{sold}</main>
}
```

| Above a function with `next: Next` | |
| --- | --- |
| `@middleware` | it runs around every request |
| `@middleware("/staff")` | around this address and all below it |
| nothing | only where a page, an endpoint or a function names it |

- `@middleware("opening_hours")` above a page, an endpoint or a server function takes the **name of the function**. `@middleware("first", "second")` takes several, the outermost first. A name that isn't there is a mistake that `lynb check` and the start of the app report: a guard that is missing lets nobody in.
- Two folders with the same name in them? Then write the namespace, too: `@middleware("app.shop.opening_hours")`.
- The order: those around every request, then those around an address, the longer one further in, then those that are named. Among equals, the order of the files and of the lines counts.
- `@auth`, `@permission` and `@rate_limit` of a page, an endpoint or a function come before the middleware that it names.
- Above a **layout**, `@middleware`, `@auth`, `@permission` and `@rate_limit` hold for every page that the layout is around.
- A page's middleware doesn't run around the functions that its handlers call. Each of them is an address of its own and needs its own.
- It runs around calls from outside. A function that your own Blood calls simply runs, as `sell` in `sale` above, and so it does in `lynb test`.

## Saying no

`next.run()` runs what is further in. A middleware that doesn't call it has refused:

| | the visitor gets |
| --- | --- |
| `fail Refused { text: "Closed", status: 503 }` | this status and text: a page, or JSON for an endpoint or a function |
| `Page.redirect("/login")` | the other address |
| `Page.not_found()` | the page for addresses that aren't there |
| `Response.send("closed", "text/plain", 503)` | this answer |
| nothing of that | 403 |

Behind `redirect`, `not_found` and `send` the function doesn't go on. The same is so when something goes wrong in a middleware, before or behind `next.run()`: the visitor gets a 500, and nothing of the page.

## Handing on, and changing the answer

| | |
| --- | --- |
| `Request.set(name, value)`, `Request.get<T>(name)` | a value for what is further in, or for what is further out afterwards. It stays on the server |
| `Response.status()` | behind `next.run()`: the status of the answer. 200 for a server function that gave something back |
| `Response.header(name)`, `Response.set_header(name, value)` | reads and sets its headers |
| `Response.body()` | its text |

A transaction around a function:

```blood app/orders.lynb
fn all_or_nothing(next: Next) {
    Db.begin()
    next.run()
    if Response.status() < 400 { Db.commit() } else { Db.rollback() }
}
```

Files in `public/`, `/_lyn/health`, Studio and the Admin Console are outside of an app's middleware: a mistake in one doesn't lock you out.
