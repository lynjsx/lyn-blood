# Where this comes from

The server is the one of Lyn C (`FROM` says which commit), in the form that Lyn Odin cut for an app that is a library in another language. What this port changed:

- `lyn_blood.c`: the way into the app and out of it. An app has two functions for the server, `lyn_bridge` and `lyn_enter`; JSON goes to and fro. A trap, a call that takes too long and a stack that is full end that one call through Blood's own way out (`lyn_stop` in `sdk/bridge.c`).
- `lyn_compiler.c`: asks the compiler (a library made of `compiler/`), writes the Blood it makes into the cache folder, has Blood build it, and brings Blood's messages back to the lines of the `.lynb` files.
- `lyn_eval.c`: whole numbers beyond 2^53 come as their digits.
- `lyn_port.c`, `lyn_lang.h`: names and words of this port.
- `lyn_devtools.c`, `runtime/port/admin-docs.json`: what Lyn Studio and Lyn Admin say of Blood. The parts of Studio that write code (the component kit, pages made from a table) aren't offered.
- `lyn_lsp.c`: the language server, `lynb lsp`.
- `lyn_project.c`: the page of a file is the component that has its name (`the_page`).
- `lyn_middleware.c`, `lyn_http.c`: middleware that is written in Blood, around every request, an address, a page, a layout or a function.
- `lyn_upload.c`, `lyn_eval.c` (`endpoint_args`), `lyn_http.c`, `lyn_request.c`: a file as a parameter of a function.
- `lyn_val.c`, `lyn_db.c`, `lyn_pg.c`, `lyn_mysql.c`, `lyn_remote.c`, `lyn_make.c`: bytes as a value of a database, and migrations with one text for all databases.
- Connections that stay open, statements that stay prepared and a clean connection of the database for each request (`lyn_server.c`, `lyn_remote.c`, `lyn_ready.c`, `lyn_cached.c`) came from Lyn Odin on 26 December 2026.
