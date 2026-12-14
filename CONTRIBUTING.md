# Contributing to tmacs

## What tmacs changes, and what it keeps

- tmacs runs only on text terminals.  Code for window systems is
  removed rather than kept behind conditionals.
- The Emacs Lisp API stays as it is: functions, variables and their
  behavior on a terminal must not change, so that packages written for
  GNU Emacs keep working.  Simplifying the C internals is welcome as
  long as Lisp cannot tell the difference.
- tmacs does not merge with GNU Emacs, so there is no need to keep diffs
  small or code shaped like upstream's.  Prefer a real simplification to
  a minimal patch.

## Making a change

1. Run `./autogen.sh` once; it installs the Git hooks.
2. Build, and run the tests that cover your change, for example
   `make -C tests src/keyboard-tests`, or `make check` for everything.
3. For changes to terminal display or input, try them in a real
   terminal, and in one that implements the kitty graphics protocol if
   images are involved.
4. Keep `git diff --check` clean.  Test data that needs unusual
   whitespace is exempted in `.gitattributes`.
5. Open a pull request on GitHub.  CI builds tmacs and runs the tests on
   Linux and macOS.

## Commit messages

The commit-msg hook enforces the format:

- A summary line of at most 68 characters, then an empty line.
- Body lines of at most 78 characters.
- No `Signed-off-by:` lines.

Explain why the change is made, then list the changed files and
functions in ChangeLog style, as the existing history does:

```
Compress images sent to the terminal with zlib

The kitty graphics protocol accepts zlib-compressed pixels (o=z)...

* src/term.c [HAVE_ZLIB]: Include zlib.h.
(tty_send_image) [HAVE_ZLIB]: Compress the pixels before sending them.
```

Every file named in such a list must be part of the commit; the hook
checks this.

## Documentation

User-visible changes go in `etc/NEWS`.  The manuals are in `docs/`
(Texinfo); `make info` must still build without new warnings.

## Code style

Follow the surrounding code: GNU style for C (`.clang-format` describes
it), and the usual Emacs Lisp conventions (`M-x checkdoc` for doc
strings).
