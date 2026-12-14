# Building and installing tmacs

tmacs builds with the GNU build system on GNU/Linux, macOS and the BSDs.

## Requirements

- A C compiler (GCC or Clang), GNU Make, Autoconf, Automake, pkg-config
  and Texinfo (`makeinfo`, for the manuals).
- ncurses (terminfo), which is required.
- Optional libraries, used when configure finds them:
  GnuTLS (TLS connections), libxml2 (HTML rendering in EWW), zlib
  (compressed files, and compressing images sent to the terminal), GMP
  (bignums; a mini-gmp fallback is built in), libpng, libjpeg, giflib,
  libtiff and libwebp (images), SQLite, tree-sitter, Little CMS, GPM
  (mouse on the Linux console), D-Bus, libsystemd, SELinux and ACL
  support.

See [README.md](README.md) for the package names on Debian/Ubuntu and
Homebrew.

## Building from Git

```sh
./autogen.sh        # generates configure; needs Autoconf and Automake
./configure
make -j8
```

`autogen.sh` also installs the Git hooks from `build-aux/git-hooks`,
which check commit messages and whitespace.

The first build compiles all the Lisp files and takes a while; later
builds only recompile what changed.  After `git pull`, a plain `make`
is usually enough; if the build gets confused, `make bootstrap` rebuilds
everything from scratch.

### Out-of-tree builds

You can configure from another directory, keeping build products out of
the source tree:

```sh
mkdir ../tmacs-build && cd ../tmacs-build
../tmacs/configure
make -j8
```

## Useful configure options

Run `./configure --help` for the full list.

| Option | Effect |
|--------|--------|
| `--prefix=DIR` | Install under `DIR` (default `/usr/local`) |
| `--with-native-compilation` | Compile Lisp to native code with libgccjit |
| `--without-native-compilation` | Do not, even if libgccjit is found |
| `--with-gnutls=ifavailable` | Use GnuTLS if found, without failing otherwise |
| `--with-file-notification=LIB` | File notification backend: `inotify`, `kqueue`, `gfile` or `no` |
| `--with-tree-sitter`, `--without-...` | Enable or disable optional libraries |
| `--with-dumping=none` | Build without a dump file (slow startup; for debugging) |
| `--enable-checking` | Extra run-time consistency checks (for development) |
| `--enable-link-time-optimization` | Link-time optimization (experimental; see below) |

Link-time optimization is not the default because it tends to cause
crashes and make Emacs slower.  With GCC, configure arranges for linking
to be parallelized where possible.  With Clang, you need GNU binutils
with the gold linker and plugin support, along with the
[LLVM gold plugin](https://llvm.org/docs/GoldPlugin.html).

On macOS with Homebrew, pass the Homebrew paths:

```sh
./configure CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib
```

## Running and installing

`src/emacs -nw` runs the freshly built tmacs without installing it; it
finds its Lisp files and data in the source tree.

`make install` installs into the prefix: the `emacs` executable,
`emacsclient`, the Lisp libraries, the data in `etc/`, the Info manuals
and the man pages.  `make uninstall` removes them again.

## Manuals

`make info` builds the Info manuals from `docs/` into `info/`;
`make install` installs them.  `make html` and `make pdf` build other
formats.

## Tests

```sh
make check                    # the default test suite
make check-expensive          # also the slow tests
make -C tests lisp/subr-tests # one test file
```

Each test file writes a `.log` file next to it under `tests/`.  See
[tests/README](tests/README) for selecting tests and the environment
variables that affect them.
