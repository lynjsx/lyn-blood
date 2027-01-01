# Pages

A file in `ui/pages` is a page, and its path is the address:

| File | Component | Address |
| --- | --- | --- |
| `ui/pages/Index.lynb` | `Index()` | `/` |
| `ui/pages/AboutUs.lynb` | `AboutUs()` | `/about-us` |
| `ui/pages/teas/Index.lynb` | `Index(sort: str = "name")` | `/teas`, `/teas?sort=price` |
| `ui/pages/teas/[id].lynb` | `Tea(id: u64)` | `/teas/7` |

The page is the component with the file's name. When a file has only one component, its name doesn't matter; in `[id].lynb` it is the one that takes `id`.

```blood ui/pages/teas/Index.lynb
struct Row { id: u64, name: str, cents: u64 }

fn teas(by: str) -> Vec<Row> {
    let order = if by == "price" { "cents" } else { "name" } // a visitor's text never goes into the SQL
    Db.all("SELECT id, name, cents FROM teas ORDER BY $order", ())
}

fn Index(sort: str = "name") -> Node {
    Page.title("Teas")
    return (
        <main>
            <a href="/teas?sort=price">By price</a>
            <ul>{for t in teas(sort) { <li><a href="/teas/${t.id}">{t.name}</a></li> }}</ul>
        </main>
    )
}
```

```blood ui/pages/teas/[id].lynb
fn Tea(id: u64) -> Node {
    let found: Option<Row> = Db.first("SELECT id, name, cents FROM teas WHERE id = ?", id)
    let .Some(tea) = found else { Page.not_found(); return <></> }
    Page.title(tea.name)
    return <main><h1>{tea.name}</h1><p>{tea.cents} cents</p></main>
}
```

- A parameter in the address has the type that it has in Blood: `/teas/abc` is no `u64`, so there is no such page (404).
- A parameter with a first value comes from behind the `?`.
- `Request.query("x")`, `Request.param("x")`, `Request.header("X")`, `Request.path()`, `Request.method()` and `Request.ip()` read the rest.

## Layouts, and the page for wrong addresses

`Layout.lynb` in a folder is drawn around every page in it and below, and layouts stand in each other. `NotFound.lynb` answers for addresses that don't exist.

```blood ui/pages/Layout.lynb
fn Layout(children: Node) -> Node {
    Page.stylesheet("/style.css")
    return (
        <div class="page">
            <nav><a href="/">Home</a> <a href="/teas">Teas</a></nav>
            {children}
        </div>
    )
}
```

```blood ui/pages/NotFound.lynb
fn NotFound() -> Node { <main><h1>There is no such page</h1><a href="/">Home</a></main> }
```

Lyn writes `<html>`, `<head>` and `<body>` itself.

## What a page says of itself

| | |
| --- | --- |
| `Page.title("Teas")` | the title. In a handler it changes it |
| `Page.description("..")` | the description for search engines |
| `Page.stylesheet("/style.css")` | a file of `public/` |
| `Page.status(410)` | the status of the answer |
| `Page.not_found()` | ends the page: 404, with `NotFound.lynb` |
| `Page.redirect("/login")` | ends the page and sends the visitor on, only within the site |
| `Page.go("/teas")` | in a handler: to another page |

## Moving between pages

The first page comes whole from the server and can be read without JavaScript. After that a link fetches the next page, and only what differs is changed: the layout, and the state in it, stays. `"navigation": "mpa"` in `lyn.json` leaves it all to the browser.

## Who may see a page

```blood ui/pages/Office.lynb
@auth("staff")
fn Office() -> Node { <main><h1>Office</h1></main> }
```

`@auth` lets in who is signed in, `@auth("staff")` who has that role, `@permission("teas.edit")` who has that permission. Guests are sent to `/login` when there is such a page. Above a layout they hold for every page in it. For anything else there is [middleware](middleware.md).
