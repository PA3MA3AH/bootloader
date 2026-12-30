`elf.h`, `dwarf.h`, `stab.h`, `stab.def` and `COPYING` are unmodified files
from [TinyCC 1444843](https://github.com/TinyCC/tinycc/tree/1444843fd10120b71cec38f37697162afb5d744b).
See the individual file headers for licensing. The LGPLv3 and GPLv3 texts
for `dwarf.h` are included alongside `COPYING`.

The `freestanding/` include directory is private to the TinyCC compiler
build. It supplies the subset of libc headers used by the x86-64 backend
and runtime, with declarations for functions provided by `tcc_libc.c`.

CFOS builds `libtcc.c` in `ONE_SOURCE` mode. It includes `tcc.h` before
loading the implementation files so that the x86-64 backend is emitted
without the `tcc.c` driver. The kernel does not use `tcctools.c`.
The embedded compiler is checked with the kernel's warning flags. When
updating it, run `make check-werror` followed by `make test-math` to check
the freestanding build, generated code and in-memory relocation in QEMU.

## Freestanding math

`math/musl/` contains a subset of [musl 1.2.5](https://musl.libc.org/releases/musl-1.2.5.tar.gz)
(archive SHA-256 `a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4`).
See [COPYRIGHT](math/musl/COPYRIGHT) and the notices in individual sources.
Files are from `src/math/` except:

- `sqrt.c`, `fabs.c`, `fabsl.c`, `fmodl.c`: `src/math/x86_64/`
- `fp_arch.h`: `arch/generic/`
- `libm.h`, `floatscan.c`: `src/internal/`
- `COPYRIGHT`: archive root

Local changes in `libm.h` explicitly read the volatile evaluation results.
`floatscan.c` reads NUL-terminated strings, uses `tcc_errno`, makes unsigned
comparisons explicit and exposes `tcc_scan_float` for the three target precisions.
`math/include/` supplies private headers. `math/rename.h` prefixes the public
functions so the host test can link both implementations. NASM embeds
`math/api.h` as the guest's `<math.h>`; keep it in sync with `tcc_bind_symbols`.
