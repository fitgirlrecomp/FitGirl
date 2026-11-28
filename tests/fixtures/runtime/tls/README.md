# TLS per-thread reference test

Own program, no CRT and no SDK. It checks how a runtime initializes implicit TLS
(`__declspec(thread)`) in a DLL: the loader must give every thread its own copy of the
DLL's TLS template.

| File | Role |
| --- | --- |
| `tlsfix.c` | `tlsfix.dll`: `static __declspec(thread) int value = 11`, exports `tls_get` / `tls_set`, own `_tls_used` TLS directory |
| `tls_test.c` | `tls_test.exe`: threads A and B read (expect 11), wait for each other, write 21 / 31, wait, re-read their own value. Thread C, started after A and B exit, must read 11. The main thread must read 11 before and after. |
| `kernel32.def` | The 8 kernel32 functions used; `llvm-dlltool` turns it into an import library |
| `expected-pass.txt` | Exact stdout of a passing run |

Build: `cmake/RuntimeFixtures.cmake` builds two variants under `build/<preset>/fixtures/runtime/`.

| Variant | Storage of `value` | Expected result |
| --- | --- | --- |
| `tls-implicit` | TLS (template `0b 00 00 00` at offset 4 of `.tls`) | exit 0, stdout = `expected-pass.txt` |
| `tls-control-shared` | ordinary global (`-DTLS_CONTROL_SHARED`), negative control | exit 1 (`result FAIL`): one shared value cannot satisfy both re-reads |

Both phases are separated by barriers (manual-reset events), so the control fails
deterministically: both threads read before either writes, and both write before either
re-reads.

Run: CTest tests `wine_tls_per_thread` and `wine_tls_control_shared_fails`, through
`tests/runtime/run_wine.sh`, with a private prefix `build/<preset>/pe-test-prefix`. They
are reported as skipped (exit 77) when Wine is not installed. Exit codes of `tls_test.exe`:
0 PASS, 1 value mismatch, 2 API failure or 10 s wait timeout.

## TLS callbacks and LoadLibrary

| Program | Checks | Control |
| --- | --- | --- |
| `tls_cb_test.exe` + `tlscb.dll` | One process-attach callback, run before the DLL entry point; one thread-attach and one thread-detach callback for a worker thread; the callback sees the thread's TLS already at 11 | `tls-cb-control-none` (empty callback array): the counts stay 0 and the test fails |
| `tls_dyn_test.exe` | `tlsfix.dll` loaded with `LoadLibraryW` while thread P already exists: P sees 11 and keeps its own 41; a thread started later sees 11; the main thread keeps 11 | built against the `control-shared` DLL: fails |

Expected stdout: `expected-cb-pass.txt`, `expected-dyn-pass.txt`. Shared helpers: `common.h`.
