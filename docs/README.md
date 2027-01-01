# Guides

Lyn for Blood is **incubating**: version 0.1.0, not released, not security-reviewed. It needs exactly Blood 0.0.23, which is itself an early preview.

- [Getting started](getting-started.md): installing it, a first app, how a project is laid out.
- [Components](components.md): markup, state, handlers, and what runs where.
- [Pages](pages.md): addresses, layouts, titles, moving between pages.
- [Server functions](server-functions.md): asking the server from a handler, who may, endpoints for other programs.
- [Middleware](middleware.md): a function around every request, an address, a page or a function.
- [Services](services.md): the database, accounts, sessions, mail, files, the cache, jobs, live pages.
- [PostgreSQL, MySQL and MariaDB](databases.md): their address, SQL for all of them, which value goes where.
- [Files from visitors](uploads.md): sending them with progress, checking and storing them.
- [Testing](testing.md): `lynb test`.
- [Commands and settings](cli.md): `lynb`, `lyn.json`, `.env`, Studio and Admin, going live.
- [Limits](limits.md): what isn't there. Worth reading before you build something bigger.

Each Blood snippet in these guides is a file of an app, named above it in its source, and `make test` compiles them all.
