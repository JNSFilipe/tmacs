# tmacs

tmacs is a terminal-only fork of [GNU Emacs](https://www.gnu.org/software/emacs/).
It drops every window-system port (X, GTK, macOS, MS-Windows, Android,
Haiku, MS-DOS) and keeps everything Emacs does on a text terminal, with
the same Emacs Lisp API, so packages keep working.

It also does a few things on terminals that GNU Emacs does not:

- **Images on the terminal.**  On terminals that implement the
  [kitty graphics protocol](https://sw.kovidgoyal.net/kitty/graphics-protocol/)
  with Unicode placeholders, such as kitty, `insert-image`,
  `image-mode`, `shr` and friends show real images, and
  `display-images-p` returns non-nil.  Images are sent compressed.
- **No freezing on slow terminals.**  Terminal input is read and decoded
  on a separate thread, and output is written by another, so Emacs keeps
  running commands while a slow or remote terminal catches up.  Text you
  type is shown before the rest of a large image has been sent.
- **The kitty keyboard protocol**, so key chords such as `C-RET` work on
  terminals that support it.

tmacs is a one-way fork: it does not merge changes back into GNU Emacs.
Its history, up to the fork, is GNU Emacs's history.

## Building

On Debian or Ubuntu:

```sh
sudo apt install build-essential autoconf automake texinfo pkg-config \
  libncurses-dev libgnutls28-dev libxml2-dev zlib1g-dev libgmp-dev \
  libpng-dev libjpeg-dev libgif-dev libtiff-dev libwebp-dev \
  libsqlite3-dev libtree-sitter-dev
./autogen.sh
./configure
make -j"$(nproc)"
src/emacs -nw        # run it without installing
sudo make install
```

On macOS with Homebrew:

```sh
brew install autoconf automake texinfo pkg-config gnutls libxml2 \
  jpeg libpng giflib libtiff webp tree-sitter
./autogen.sh
./configure CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib
make -j"$(sysctl -n hw.ncpu)"
```

See [INSTALL.md](INSTALL.md) for configure options, out-of-tree builds
and running the tests.

## Using images

tmacs asks the terminal whether it supports the kitty graphics protocol
when it starts, and if so sets the terminal parameter
`tty-graphics-protocol` to `kitty`.  To skip the question, add
`kittyGraphicsProtocol` to `xterm-extra-capabilities`, or set the
parameter yourself.

Image sizes in pixels are measured in character cells on a terminal:
`:max-width 40` limits an image to 40 columns.

## Repository layout

| Directory  | Contents |
|------------|----------|
| `src/`     | The C core: Lisp interpreter, redisplay, terminal I/O |
| `lisp/`    | Emacs Lisp libraries |
| `etc/`     | Runtime data: NEWS, tutorials, themes, images, charsets |
| `docs/`    | The Emacs and Emacs Lisp manuals and man pages (Texinfo) |
| `tests/`   | The ERT test suite (`make check`) |
| `leim/`    | Sources of the input methods |
| `lib-src/` | `emacsclient`, `etags` and other helper programs |
| `lib/`, `m4/` | Gnulib portability code and Autoconf macros |
| `tools/`   | Build-time generators and maintenance scripts |
| `build-aux/` | Autotools helpers and Git hooks |

## Contributing and reporting bugs

Report bugs and send changes through the
[GitHub repository](https://github.com/JNSFilipe/tmacs).  See
[CONTRIBUTING.md](CONTRIBUTING.md) for how changes are made and checked.
`M-x report-emacs-bug` still addresses GNU Emacs's bug tracker; please
use GitHub for tmacs instead.

## License

tmacs is free software, distributed under the GNU General Public
License, version 3 or later, like GNU Emacs.  See [COPYING](COPYING).
