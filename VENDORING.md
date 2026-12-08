# Vendoring netchan

netchan is built to be copied into another project's tree rather than
installed. There is no shared library to ship, no `pkg-config` file, and no
version to negotiate at runtime. You take the source, you own the copy, and
you upgrade when you decide to.

## Getting a Release

Releases are git tags of the form `vMAJOR.MINOR.PATCH`. Each release attaches a
source tarball and its sha256:

```
https://github.com/OrangeTide/netchan/releases/download/<tag>/netchan-<ver>.tar.gz
https://github.com/OrangeTide/netchan/releases/download/<tag>/netchan-<ver>.tar.gz.sha256
```

The tarball is a fixed set of bytes once uploaded, so the digest beside it stays
valid. `tools/vendor.sh` fetches both, verifies the tarball against the sha256
before unpacking, takes the layers you name plus the ones they depend on, and
writes a `VENDORED.md` recording the version and the verified digest.

Fetch the script from the release you want, read it, then run it. Do not pipe
it into a shell: that runs whatever the server sends with no chance to look
first. A tag is a stable name as long as the maintainer does not move it, and
the script verifies the source tarball regardless, so a moved tag or a tampered
asset is caught:

```sh
TAG=v0.11.0    # whichever release you want
curl -fsSLO "https://raw.githubusercontent.com/OrangeTide/netchan/$TAG/tools/vendor.sh"
less vendor.sh && sh vendor.sh --version "$TAG" --layer auth --dest third_party/netchan
```

With no `--version` it takes the latest release. Run it with `--help` for the
options, or `--list` to see what each layer copies. It needs `curl` or `wget`,
`tar`, and one of `sha256sum`, `shasum`, or `openssl` to check the digest. It
refuses to overwrite an existing destination unless you pass `--force`, and
`--force` first removes the layers the previous run recorded, so switching layer
sets does not leave stale sources behind.

None of this needs the script. By hand: download the tarball and its `.sha256`,
verify with `sha256sum -c`, then `tar -xzf` and `cp -R` the directories in the
table.

`NETCHAN_VENDOR_REPO`, `NETCHAN_VENDOR_BASE_URL`, and `NETCHAN_VENDOR_API_URL`
override where it fetches from, for a fork, a mirror, or an air-gapped copy.

## What to Copy

Take the layer you need and everything below it. Nothing above it is
required.

| You want | Copy | Adds |
|---|---|---|
| the protocol only | `src/` | nothing |
| protocol over UDP | `src/`, `transport/nc_udp.*` | `<sys/socket.h>`, or winsock2 |
| a browser gateway | add `transport/nc_ws.*` | nothing |
| encryption | add `crypto/`, `third_party/` | monocypher, `-lbcrypt` on Windows |
| a login | add `auth/` | monocypher, `-lbcrypt` on Windows |
| typed messages | add `idl/` | a POSIX `awk` at build time |

Every layer here builds on POSIX and on Windows. The core is the only one
that adds nothing to the link line on either, which is deliberate: it draws
its connection ids from `rand_s` in the C runtime rather than from the
`BCryptGenRandom` that `crypto/` and `auth/` use for key material. If you take
`crypto/` or `auth/` onto Windows, add `-lbcrypt`.

`src/nc_addr.h` is needed by every backend and belongs with `src/`. Copy
`third_party/LICENCE-monocypher.md` along with the monocypher sources.

`tests/` and `examples/` are not part of the library. Leave them behind, or
take `tests/` and keep running it after each upgrade, which is the better
habit.

## Fitting It to Your Build

Every source file includes its own headers by plain name, so the only thing a
host build system has to supply is `-I` for each directory it took. There is no
configure step, and the platform differences that do exist are selected by the
compiler's own predefined macros, `_WIN32` and the BSD and Apple ones, so
nothing has to be detected or configured by the build.

The one layer that generates a file is `idl/`. Its `microser-gen.sh`, a thin
wrapper around the awk files beside it, compiles a `.idl` into a `.c` and a
`.h` at build time, or into a Free Pascal unit with `-l pascal`. The compiler
is `microser-parse.awk`, the shared parser, plus one backend per language
(`microser-gen-c.awk`, `microser-gen-pascal.awk`); take the script and all
three. It needs a POSIX `awk` on the build host but nothing at run time and
nothing on the link line. The generator
runs on the host for whatever target you are compiling, so cross-compiling and
building for wasm both work unchanged. If you would rather not run it, copy
`idl/microser.h` alone and write the message structs by hand against it; the
header is the whole runtime and the generator only saves the typing.

If your project also uses modular-make, each directory already carries a
`module.mk` and you can add them to your `SUBDIRS` unchanged. The
`GNUmakefile` at the top of this repository is a vendored copy of modular-make
itself and is not needed by a project that has its own build.

Otherwise, the file list is short enough to name by hand:

```make
NETCHAN_SRCS = src/netchan.c transport/nc_udp.c crypto/nc_crypto.c \
               third_party/monocypher.c
NETCHAN_CPPFLAGS = -Isrc -Itransport -Icrypto -Ithird_party
```

`Makefile.simple` in this repository does exactly that for the core, in eight
lines, and is kept working as a standing check that the claim holds.

## Upgrading

The layers are independent, but the versions are not: `nc_crypto`,
`nc_auth`, and `keystore` are developed against the core in the same tree.
Upgrade the whole set together, then run `tests/`.

Re-running `tools/vendor.sh --force` with a newer `--version` is the whole
upgrade. The `VENDORED.md` it leaves behind names the version you are on, and
`NETCHAN_VERSION_STRING` in `src/netchan.h` says the same thing, so a copy can
always identify itself:

```c
#if NETCHAN_VERSION < 500          /* 0.5.0 */
#  error "netchan 0.5.0 or newer is required"
#endif
```

Versions are SemVer. The major version is the compatibility promise for the
API; the wire protocol is versioned separately and is stricter.

Wire compatibility holds within a minor version and no further.
[CHANGELOG.md](CHANGELOG.md) records every break with the reason for it, and
there is no negotiation on the wire, so a version skew between two peers shows
up as a handshake that never completes rather than as a subtle failure later.

## Third-Party Code in This Repository

Two things here were written elsewhere. Both are vendored rather than
depended on, for the same reason netchan expects to be vendored itself.

Their sha256 digests are recorded in `third_party/SHA256SUMS`. CI runs
`make check-vendored` (`sha256sum -c`) on every push, so an unintended edit to
a vendored file is caught. After a deliberate upgrade, regenerate the file.

### Monocypher (`third_party/`)

- **Files:** `monocypher.c`, `monocypher.h`
- **Version:** 4.0.2
- **Upstream:** <https://monocypher.org>
- **What it supplies:** X25519 and XChaCha20-Poly1305 for `nc_crypto`,
  Ed25519 for the login signature, BLAKE2b for both key derivations, and
  Argon2id for stretching passwords and key-file passphrases.
- **Why it and not libsodium:** it is public domain, it is one translation
  unit, and it has no build system of its own. For a library that expects to
  be copied into someone else's tree, that is the whole argument.
- **Licence:** dual CC0-1.0 / BSD-2-Clause. See
  `third_party/LICENCE-monocypher.md`.
- **Local changes:** none.

### iox (`examples/iox/`)

- **Version:** 0.1.0
- **Upstream:** <https://github.com/OrangeTide/libiox>
- **Files:** `iox_loop.c`, `iox_fd.c`, `iox_signal.c`, `iox_timer.c`,
  `iox_plat.c`, their headers, `iox_internal.h`, `iox_version.h`, and the
  header-only priority queue `pq.h`. See `examples/iox/VENDORED.md`.
- **What it is:** a compact `poll()`-based event loop with file-descriptor
  watchers, one-shot timers on a binary heap, and signal delivery that runs
  the callback in normal context rather than in the handler. Self-contained
  on POSIX and Windows.
- **Why it is under `examples/`:** the library does not have an event loop and
  does not want one. `netchan_service()` returns the number of milliseconds
  until it next needs attention, which is exactly what every loop wants to be
  told, so netchan fits under whichever one you already run. The example
  programs needed *something*, and this is what they picked.
- **Licence:** MIT-0 OR CC0-1.0. See `examples/iox/LICENSE`; the sources
  carry no per-file notice.
- **Local changes:** none. Refresh with libiox's own script:
  `tools/vendor.sh --version vX.Y.Z --dest examples/iox --force --no-module-mk`,
  which leaves netchan's `module.mk` alone.

### modular-make (`GNUmakefile`)

- **Version:** 1.8.5
- **What it is:** a modular multi-target build driver. The `module.mk` files
  throughout the tree are its input.
- **Why vendored:** so a bare checkout builds with nothing but GNU make 4.0
  and a C compiler.
- **Local changes:** none.

## Licence of netchan Itself

PUBLIC DOMAIN (CC0-1.0). Copy it, change it, ship it,
relicense it, no attribution required.
