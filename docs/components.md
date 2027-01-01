# Components, state and handlers

## The rules

- **A function that begins with a capital and gives a `Node` is a component.** `<Counter start={3} />` shows it.
- **Every other function is ordinary Blood.** It runs on the server, unless markup calls it and the browser can run it, too.
- **`state(first)` makes a value that the page follows**, and nothing else does. It reads as a plain value. `let count = state(0)`.
- **The body of a component runs once, on the server**, to draw the page. It may read the database, and none of that goes to the browser.
- **Handlers run in the browser**: `onClick={() => count += 1}`. They are Blood, with Blood's rules, and count exactly as the server does.
- **A handler that calls a function of the app asks the server**, and goes on with the answer. There is no address to make up and nothing to wait for by hand.
- **What markup calls runs in the browser if it can, and on the server if it can't.** Then the browser asks again when a value changes.
- **A component without state and handlers sends no JavaScript.**

```blood ui/pages/Notes.lynb
fn save_note(text: str) -> str {
    Storage.put("note.txt", text)
    "Saved ${text.len()} bytes"
}

fn plural(n: u64, word: str) -> str { if n == 1 { "1 $word" } else { "$n ${word}s" } }

fn Notes(start: u64 = 0) -> Node {
    let count = state(start)
    let text = state("")
    let said = state("")

    return (
        <main>
            <p>{plural(count, "click")}</p>
            <button onClick={() => count += 1}>+</button>
            <button onClick={() => count = start}>Reset</button>

            <input value={text} onInput={(e) => text = e.target.value} />
            <button onClick={() => said = save_note(text)} disabled={text == ""}>Save</button>
            <p>{said}</p>
        </main>
    )
}
```

| What | Where it runs |
| --- | --- |
| the body of `Notes` | once, on the server |
| `{plural(count, "click")}` | on the server for the first page, then in the browser when `count` changes |
| `count += 1` | in the browser |
| `save_note(text)` in a handler | on the server; the handler waits for the answer |
| `start` in a handler | the server's value travels with the page, because the handler reads it |

## Markup

- `{x}` shows a text or a number, always escaped. `{if a { <p>..</p> } else { .. }}`, `{for x in list { .. }}` and `{match m { .A => <p>..</p>, .B => .. }}` hold markup.
- `true` and `false` aren't shown; write the words. A number with a fraction shows as Blood writes it: `2.0`.
- Attributes: `class="big"`, `class={name}`, `disabled={n == 0}` (left out when false), `style`, `data-..`. Events begin with `on` and a capital: `onClick`, `onInput`, `onSubmit`, `onKeyDown`.
- In a list, `key={x.id}` keeps the element with its row when rows move.
- `<>..</>` holds several things without an element around them.
- Rows may stand directly in a `<table>`, in a list or behind a condition: the browser puts a `<tbody>` around them, and they follow the state all the same. Write the `<tbody>` yourself when your CSS asks for it, as a table that is drawn in the browser has none but yours. What HTML doesn't allow, such as a `<div>` directly in a `<table>`, the browser puts somewhere else, and the console says so; a `<div>` in a `<p>` ends the `<p>`.

```blood ui/pages/Tasks.lynb
enum Kind { Bug, Wish }
struct Task { id: u64, title: str, kind: Kind, done: bool = false }

fn first_tasks() -> Vec<Task> {
    [Task { id: 1, title: "The date is wrong", kind: .Bug }, Task { id: 2, title: "Dark colors", kind: .Wish }]
}

fn Tasks() -> Node {
    let tasks = state(first_tasks())
    let draft = state("")
    let next = state(3u64)
    let left = tasks.len()

    return (
        <main>
            <h1>{left} tasks</h1>
            <form onSubmit={(e) => {
                e.preventDefault()
                if draft == "" { return }
                tasks.push(Task { id: next, title: draft, kind: .Wish })
                next += 1
                draft = ""
            }}>
                <input value={draft} onInput={(e) => draft = e.target.value} />
            </form>
            <ul>
                {for i in 0..tasks.len() {
                    let t = tasks[i]
                    <li key={t.id} class={if t.done { "done" } else { "" }}>
                        <input type="checkbox" checked={t.done} onChange={() => tasks[i].done = !tasks[i].done} />
                        {t.title}
                        {match t.kind { .Bug => <b>bug</b>, .Wish => <i>wish</i> }}
                    </li>
                }}
            </ul>
        </main>
    )
}
```

A `let` that is made of state follows it, as `left` does. Every other line of the body runs once, on the server. Where that would leave something old on the page, it is a mistake with a message:

```blood ui/pages/Old.lynb wrong: the line runs once, on the server
fn Old() -> Node {
    let n = state(1)
    Page.title("$n")
    return <button onClick={() => n += 1}>{n}</button>
}
```

## Components with values, handlers and markup

```blood ui/components/Card.lynb
fn Card(title: str, open: bool = true, onClose: () -> (), children: Node) -> Node {
    if !open { return <></> }
    return (
        <section class="card">
            <h2>{title}</h2>
            {children}
            <button onClick={() => onClose()}>Close</button>
        </section>
    )
}
```

```blood ui/pages/Cards.lynb
fn Cards() -> Node {
    let open = state(true)
    return (
        <main>
            <ui.components.Card title="News" open={open} onClose={() => open = false}>
                <p>Lyn speaks Blood.</p>
            </ui.components.Card>
        </main>
    )
}
```

- A parameter with `= value` can be left out.
- A handler is a parameter whose name begins with `on` and a capital. It takes one value or none, and gives nothing back: `onPick: u64 -> ()`.
- `children: Node` is the markup between the tags.
- A component of another folder is written with its namespace: `<ui.components.Card>`.

## A question on its way

A handler that calls a function of the server goes on when the answer is there. `call` is for what the page shows meanwhile, and for questions that overtake each other:

```blood ui/pages/Find.lynb
fn find_teas(word: str) -> Vec<str> fails { Refused } {
    if word.len() > 20 { fail Refused { text: "That is too long for a tea" } }
    let l: Vec<str> = []
    for t in ["assam", "darjeeling", "sencha"] { if t.contains(word) { l.push(t.clone()) } }
    l
}

fn Find() -> Node {
    let find = call(find_teas)
    return (
        <main>
            <input aria-label="Tea" onInput={(e) => find.run(e.target.value)} />
            {if find.loading { <p>...</p> }}
            {if find.error != "" { <p role="alert">{find.error}</p> }}
            <ul>{for t in find.data { <li key={t}>{t}</li> }}</ul>
        </main>
    )
}
```

- `call` takes the name of a function, and `find.run(...)` in a handler asks it, as often as you like. **The newest question counts**: an answer to an older one is dropped.
- `find.data` is the last answer. Before the first one it is empty: `[]`, `""`, `0`, `false` or `.None`. For a struct you say what it is: `call(order, Order { .. })`. What the page shows from the start is a second value, too: `call(find_teas, find_teas("") catch { _ => [] })`.
- `find.loading`, `find.error` (`""` if all is well), `find.status` (`"idle"`, `"loading"`, `"success"`, `"error"`) and `find.code` (200, the status of a `Refused`, or 0 without an answer).
- `find.run(...)` never ends the handler: what went wrong is `find.error`. The next line runs when the answer is there.

## A state for the whole page

`context("name", first)` is a state that every component with the same name shares:

```blood ui/pages/shop/Index.lynb
fn CartButton() -> Node {
    let cart: Vec<str> = context("cart", [])
    return <b>{cart.len()} in the cart</b>
}

fn Tea(name: str) -> Node {
    let cart: Vec<str> = context("cart", [])
    return <button onClick={() => cart.push(name)}>{name}</button>
}

fn Index() -> Node { <main><CartButton /><Tea name="Assam" /><Tea name="Oolong" /></main> }
```

It lasts as long as the page. When a layout holds the component, it stays while people move between the pages inside.

## What reaches the browser

Whatever the browser's code reads is in the page, and everybody who has the page can read it. Lyn sends as little as it can:

- the first value of each `state`, `context` and `live`,
- of the server's values, those that a handler or a part that follows state reads, and of a struct only the fields that it reads,
- and only when the conditions around them hold on the server.

```blood ui/pages/People.lynb
struct Person { id: u64, name: str, password: str }

fn people() -> Vec<Person> { Db.all("SELECT id, name, password FROM users", ()) }

fn People() -> Node {
    let chosen = state(0u64)
    return <ul>{for p in people() { <li key={p.id} class={if chosen == p.id { "on" } else { "" }} onClick={() => chosen = p.id}>{p.name}</li> }}</ul>
}
```

The page gets each `id`, and never a `password`. A handler that takes the whole struct would send all of it, and that is a mistake when a field's name says that it is a secret:

```blood ui/pages/Leak.lynb wrong: password would go to the browser
struct Person { id: u64, name: str, password: str }
fn person() -> Person { Person { id: 1, name: "Ann", password: "x" } }

fn Leak() -> Node {
    let p = person()
    let list: Vec<Person> = state([])
    return <button onClick={() => list.push(p)}>{list.len()}</button>
}
```

## Blood in the browser

Handlers, and what follows state, can use: arithmetic on every whole-number type and `f64` with Blood's limits (what overflows on the server ends the handler, too), texts and `${..}`, structs, enums, tuples, `Option`, `Vec` with `map`, `filter`, `sort_by_key` and its like, `if`, `match`, `for`, `while`, `let`, `catch` and `?`, your own functions where markup calls them, and methods of your own types, `tea.price_of(3)`. (A function that a handler calls runs on the server. A method runs where it is called, so its code is in the page.)

`std.num.min` and `max`, `std.text.ascii_lower_str` (for a search that doesn't mind capitals) and `ascii_upper_str`, and the readers of numbers such as `std.num.parse_u64` work there, too. What isn't there yet, `Map` for example, is a mistake that says so, with the line. Then a function of the server can do it: call it in a handler, and keep the answer in a state.
