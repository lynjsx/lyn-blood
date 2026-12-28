# Security policy

Lyn for Blood 0.1.0 is **incubating: in development, not released, not security-reviewed**. Don't put it on the internet. It needs exactly Blood 0.0.25, which is itself an early preview: its makers say that it isn't ready for production.

## Reporting a vulnerability

Please don't open a public issue for security problems. Report them privately: the **Security** tab of this repository on GitHub, then **Report a vulnerability**. Include the commit, and a small `.lynb` app that shows it.

## Supported versions

There is no release yet. Fixes go into the `main` branch.

## Scope

The compiler, the server, the part that an app is built with (`sdk/`), the browser's part (`runtime/dist`) and the `lynb` command.

## What is known and open

- **A stack that fills up inside a function of the operating system.** Endless recursion in an app ends its own request, and the thread goes on (`tests/test_stop.mjs`). This works when the stack fills up while Blood's code runs, which was so in every one of some thousand trials. Should it fill up inside a function of the operating system, the process that answers requests ends and `lynb serve` starts a new one: other requests of that moment are lost. The server doesn't hang.
- **A call that takes too long** is stopped after 30 seconds (`LYN_TIMEOUT` in `.env`), but only while Blood's code runs, not while it waits in a function of the operating system.
- Cryptography, sign-in and TLS are those of the server, which is C, not Blood's.
