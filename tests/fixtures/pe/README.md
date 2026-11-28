# PE32+ fixtures

Original sources compiled at build time into PE32+ (AMD64) images by `cmake/PeFixtures.cmake`
(clang `--target=x86_64-pc-windows-msvc`, `lld-link`, no SDK, no CRT, `/Brepro` so the output
is reproducible). The binaries exist only in the build tree.

| Image | Exercises |
| --- | --- |
| `fixexe.exe` | Imports by name and by ordinal, a delay-load import, one data export, DIR64 base relocations, a TLS directory with one callback, `.data` with a zero-filled tail (8 KiB array merged from `.bss`), exception table |
| `fixlib.dll` | No import table, exports by name, a NONAME (ordinal-only) export and a forwarder (`fixlib.def`) |
| `fixaux.dll` | Minimal DLL; delay-loaded by `fixexe.exe` |

Malformed variants (truncation, invalid bounds, missing tables, unsupported machine/magic)
are derived from these images in memory by `tests/test_pe.cpp`.

The build also links the same executable in `altbase/fixexe.exe` at base
`0x150000000`. Tests compare the image-relative pointer at every DIR64 site
in the two linked files. This is a static linker control.

## OS loader reference test

`runtime/layout-probe.exe` imports `layout-fixture.dll` from its build
directory. Both use the same preferred base. The fixed EXE forces the DLL
to relocate at process startup. The probe checks the relocated data pointer,
page protections, process attach, zero initialization and a write through
the pointer. The DLL and the host use ordinary Windows imports.

On Debian, set `HARNESS_PE_WINE` to an installed x64 Wine executable. This
example uses the Wine binary shipped by Proton 10.0.

```sh
cmake --preset ci-debug \
  -DHARNESS_PE_WINE="$HOME/.local/share/Steam/steamapps/common/Proton 10.0/files/bin/wine64"
cmake --build --preset ci-debug --target pe_runtime_fixture
ctest --preset ci-debug -V -R '^pe_runtime_layout$'
```

CTest sets a dedicated `WINEPREFIX` under the build directory. Wine needs
access to a local wineserver socket. A successful run exits with code 0 and
prints the actual module addresses, the protection of each queried page and
the two pointer values. A matching Windows x64 reference can be collected by
running the EXE alongside its DLL on Windows.
