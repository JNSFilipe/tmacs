# Notes for coding agents

tmacs is a terminal-only, one-way fork of GNU Emacs.  Changes written
with AI assistance are accepted here; they are held to the same checks
as any other change.  See CONTRIBUTING.md for the project's rules; the
essentials:

- Keep the Emacs Lisp API and its behavior on terminals unchanged.
  C internals may be restructured freely when Lisp cannot tell.
- Window-system code is removed, not kept behind conditionals.
- Never upstream anything to GNU Emacs; never merge from it.

## Building

```sh
./autogen.sh && ./configure && make -j8
```

On macOS, configure with
`CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib`.
Out-of-tree builds (`mkdir build && cd build && ../configure`) keep the
source tree clean.

## Checking a change

- `make -C tests <dir>/<name>-tests` runs one test file;
  `make check` runs the suite.  Logs land next to the test files.
- Terminal display and input changes need a real terminal: run
  `src/emacs -nw -Q` under a pty, and compare `open-termscript` output
  between builds where a change should not alter what is written.
- Image display needs a terminal with the kitty graphics protocol, or
  inspection of the escape sequences written to the termscript.
- Commit messages must pass the hooks in build-aux/git-hooks (summary
  of at most 68 characters, ChangeLog-style file list).  Do not bypass
  them with `--no-verify`.

## Layout

`src/` C core, `lisp/` Lisp libraries, `etc/` runtime data, `docs/`
manuals, `tests/` ERT tests, `tools/` generators and maintenance
scripts, `lib/` and `m4/` gnulib.
