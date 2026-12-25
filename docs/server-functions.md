# Server functions

A handler that calls a function of the app asks the server. That is all:

```blood ui/pages/Order.lynb
fn order(tea: str, packs: u64) -> str fails { Refused } {
    if packs == 0 || packs > 20 { fail Refused { text: "Between 1 and 20 packs, please" } }
    Db.run("INSERT INTO orders (tea, packs) VALUES (?, ?)", (tea, packs))
    "$packs packs of $tea are on their way"
}

fn Order() -> Node {
    let packs = state(1u64)
    let said = state("")
    return (
        <main>
            <input type="number" value={packs} onInput={(e) => packs = std.text.parse_u64(e.target.value) catch { _ => 0 }} />
            <button onClick={() => said = order("Assam", packs) catch { Refused { text, .. } => text }}>Order</button>
            <p>{said}</p>
        </main>
    )
}
```

- Values and answers keep their types: whole numbers beyond 2^53, `Option`, structs, enums and lists. A `Map` stays on the server: give a list of structs.
- A function that says `fails { Refused }` tells the visitor what is wrong: `catch` it in the handler. `Refused { text, status: 409 }` has a status of its own. Without `catch` the handler ends there, and the browser's console says why.
- Every other failure is a mistake of the app. The visitor reads "Server error", and the text stands in the server's log.

## What can be called from outside

**A function can be called over HTTP because the browser's code calls it, and for no other reason.** `lynb list` names them all:

```bash
lynb list
```

Whoever can open the page can call those functions, with any values. So the function checks, not the page: what is allowed, and whether the values make sense.

## Marks: who may, and how often

They stand above the function. Lyn looks at them whenever the browser calls it, and before a page with them is drawn.

| | |
| --- | --- |
| `@auth` | who is signed in |
| `@auth("admin", "staff")` | who has one of these roles |
| `@permission("orders.edit")` | who has this [permission](services.md#permissions) |
| `@rate_limit("10/60s")` | so many calls in that time from one address; `s`, `m` or `h` |
| `@public` | says that everybody may, for those who read the code |

```blood ui/pages/Desk.lynb
@auth("staff")
@rate_limit("30/1m")
fn close_order(id: u64) -> bool { Db.run("UPDATE orders SET packs = 0 WHERE id = ?", id).changes == 1 }

@auth("staff")
fn Desk() -> Node {
    let done = state(false)
    return <main><button onClick={() => done = close_order(7)}>{if done { "Closed" } else { "Close order 7" }}</button></main>
}
```

A mark that is written wrongly is a mistake, so that no guard is missing without anybody noticing:

```blood ui/pages/Slip.lynb wrong: write @auth("admin")
@role("admin")
fn Slip() -> Node { <p>secret</p> }
```

The function that a guard protects has to have it itself: `@auth` on the page doesn't guard the functions that the page calls.

## A function whose answer markup shows

Markup can show the answer of a function that needs the server. The browser asks again when its values change:

```blood ui/pages/Stock.lynb
fn in_stock(tea: str) -> u64 { Db.value<u64>("SELECT packs FROM stock WHERE tea = ?", tea) ?? 0 }

fn Stock() -> Node {
    let tea = state("Assam")
    return (
        <main>
            <select value={tea} onChange={(e) => tea = e.target.value}><option>Assam</option><option>Oolong</option></select>
            <p>{in_stock(tea)} packs</p>
        </main>
    )
}
```

Until the answer is there, the last one stays. An answer isn't asked for twice while the page is open; to read it anew, keep it in a state and set that in a handler.

## Endpoints for other programs

```blood app/api.lynb
struct Order { id: u64, tea: str, packs: u64 }

@route("GET", "/api/orders/{id}")
@auth
fn show_order(id: u64) -> Order fails { Refused } {
    let found: Option<Order> = Db.first("SELECT id, tea, packs FROM orders WHERE id = ?", id)
    found ?? fail Refused { text: "There is no such order", status: 404 }
}

@route("POST", "/api/orders")
@auth
@rate_limit("60/1h")
fn add_order(tea: str, packs: u64) -> Order {
    let id = Db.run("INSERT INTO orders (tea, packs) VALUES (?, ?)", (tea, packs)).id.to_u64()
    Page.status(201)
    Order { id, tea, packs }
}
```

The answer is JSON. Parameters come from the address, from behind the `?`, or from the JSON of the body: `{"tea": "Assam", "packs": 2}`. A value that doesn't fit is answered with 422 and says which. **An endpoint without a guard is open to everybody.**

## When something goes wrong

A trap (an index that isn't there, a sum that is too large, `assert`), endless recursion and a call that takes longer than 30 seconds end that one call. The visitor gets a 500, everybody else goes on.
