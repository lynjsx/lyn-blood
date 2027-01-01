# Files from visitors

A function with `@route` takes a file as a parameter of the type `Upload`. The page sends it with `call`, and shows how far it is:

```sql database/migrations/001_photos.sql
CREATE TABLE photos (id INTEGER PRIMARY KEY, path TEXT NOT NULL, caption TEXT NOT NULL);
CREATE TABLE users (id INTEGER PRIMARY KEY, email TEXT NOT NULL);
```

```blood ui/pages/Photos.lynb
struct Photo { id: u64, path: str, caption: str }

@auth
@rate_limit("20/60s")
@route("POST", "/photos/new")
fn add_photo(file: Upload, caption: str = "") -> str fails { Refused } {
    file.check(5_000_000, ["image/*"])?
    let path = file.store("photos")
    Db.run("INSERT INTO photos (path, caption) VALUES (?, ?)", (path, caption))
    Storage.url(path, 600)
}

fn photos() -> Vec<Photo> { Db.all("SELECT * FROM photos ORDER BY id DESC LIMIT 20", ()) }

@auth
fn Photos() -> Node {
    let sent = call(add_photo)
    let caption = state("")
    return (
        <main>
            <input aria-label="Caption" value={caption} onInput={(e) => caption = e.target.value} />
            <input aria-label="Photo" type="file" accept="image/*" onChange={(e) => {
                if e.target.files.len() > 0 { sent.run(e.target.files[0], caption) }
            }} />
            {if sent.loading { <progress value={sent.progress} max="100">{sent.progress}%</progress> }}
            {if sent.error != "" { <p role="alert">{sent.error}</p> }}
            {if sent.data != "" { <img src={sent.data} alt={caption} /> }}
            <ul>{for p in photos() { <li><img src={Storage.url(p.path, 600)} alt={p.caption} /></li> }}</ul>
        </main>
    )
}
```

- `sent.run(..)` takes what the function takes, in its order. It goes as a form (`multipart/form-data`) to the address of the function; a value that is a part of the address, `{id}`, goes there.
- `sent.progress` counts from 0 to 100. The other fields are those of [every `call`](components.md#a-question-on-its-way).
- In the handler, `e.target.files` is the list of what was chosen, each with `name`, `size` and `kind`. There, `kind` is what the browser says; on the server it is what the file is.
- A plain `<form method="post" enctype="multipart/form-data">` works, too, and so does any other program that sends one.

## What the function gets

| A parameter | is |
| --- | --- |
| `file: Upload` | the file in the field `file`; without one the answer is 422 |
| `file: Option<Upload>` | `.None` when nothing was chosen |
| `photos: Vec<Upload>` | all files of the field `photos` or `photos[]`, in their order |

| | |
| --- | --- |
| `file.name` | the visitor's name for it, without folders, at most 200 bytes. For showing |
| `file.kind` | `image/png`, `application/pdf`, `text/plain`, ... read from its bytes |
| `file.size` | in bytes |
| `file.check(most, kinds)?` | refuses (422, with a text for the visitor) an empty file, one of more bytes, and one of another kind. `"image/*"` means all pictures |
| `file.store("photos")` | keeps it in `storage/photos/` under a name that Lyn makes up, and gives the path |
| `file.store_as("photos/7.png")` | keeps it at a path of yours; what was there is replaced |
| `file.bytes()`, `file.text()` | what is in it; `text()` is `.None` when it is no text |
| `file.ending()` | the ending that `store` gives it |

**A file is gone when its form has its answer**, also when the function ends with a failure or stops in the middle. Nothing of it was on the disk, so nothing stays behind. What you want to keep you store; a job gets the path, not the file.

## What Lyn checks, and what you check

- **Who may send.** A function with `@route` and without a guard is open to everybody: write `@auth`, `@permission` or `@rate_limit` above it. Who may not is refused before the function runs, and nothing is stored. A form on another site is refused with 403.
- **The kind is what the bytes say.** A script or a page named `photo.png` has the kind `text/x-php` or `text/html`, whatever the browser claims. Where the bytes don't tell, the kind is `application/octet-stream`. That a file begins like a picture doesn't mean that all of it is one.
- **`"image/*"` doesn't let an SVG in**, because it can run scripts. Name `"image/svg+xml"` to take it.
- **The ending fits the kind.** `store` keeps a PNG as `.png`, whatever it was called. For a kind that Lyn doesn't know, the visitor's ending stays, unless a server could run such a file or a browser open it as a page (`.php`, `.html`, `.svg`, ...): then it is `.bin`.
- **No path leads out of `storage/`**, and no address leads into it but those of `Storage.url`. There a browser shows a picture or a text, and what could run as a page is a download.
- Don't make a path of `file.name`: two visitors may have the same one.

## How large a file can be

A form may have 50 MB and 1,000 parts. More is refused with 413, as soon as the server knows it: before the form is read when the request says its length, else at 50 MB. What is below that is in memory while the function runs, and an app runs one request at a time. For larger files, let the browser send them to a store of files directly.

## In tests

```blood app/letters.lynb
fn read_letter(file: Upload) -> u64 fails { Refused } {
    file.check(1000, ["text/plain"])?
    (file.text() ?? "").split("\n").len()
}

test "a letter has lines" {
    assert read_letter(lyn.a_file("letter.txt", std.bytes.of_str("Dear Ann,\nhello")))? == 2
}
```

`lyn.a_file(name, bytes)` makes a file as a form would bring it. Only tests have it.
