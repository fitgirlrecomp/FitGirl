# DirectStorage verification

Build the freestanding DLL and synthetic PE executables with these commands. Set
HARNESS_PE_WINE to a wine64 executable if Wine is outside PATH.

```sh
cmake --preset debug -DHARNESS_PE_WINE="/path/to/wine64"
cmake --build --preset debug --target xcrdapi_fixtures
ctest --preset debug -R '^wine_xcrdapi' --output-on-failure
```

## File ownership checkpoint

On base 79cb354 the new Wine probe saw the original Release return zero
immediately after a successful QueryInterface. The probe stops using the object
in that case. With the fix, the acquired reference survives. Independently
owned Win32 handles can be closed by the caller and survive closing the COM
object. Both storage tests passed with Clang 19.1.7 and Proton Wine 10.0.

The fixture reads its own executable and requests a deliberately missing file.
The harness records each executable and DLL hash in CTest's LastTest.log.
The public API documents caller ownership of the handle.
[GetHandle](https://learn.microsoft.com/en-us/gaming/gdk/docs/reference/system/dstorage/interfaces/idstoragefilex/methods/idstoragefilex_gethandle)

## Queue and decompression checkpoint

`wine_xcrdapi_queue` exercises the factory, queue and status vtables with an
independent C declaration. The caller writes 27 known bytes, checks an unaligned
range, a short read and an offset above 4 GiB, then releases its file reference
before submission. Markers report pending, the first failure in a batch, or
success after preceding writes. Tests cover tag masks, automatic submission,
a full queue with a second producer, close, and canaries around destinations.
The 10 s deadline bounds fixture waits. A full queue with automatic submission
disabled requires a second thread to submit or close it.

The optional `wine_xcrdapi_zlib` fixture also verifies the 256 decoded bytes,
truncation, checksum, trailing input and declared output sizes in both
directions. Reproduce with an x64 Windows zlib exporting `uncompress2`. The
run used the upstream zlib 1.3.1 fossil tarball (SHA-256
`9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23`).
From its extracted source directory run:

```sh
make -f win32/Makefile.gcc PREFIX=x86_64-w64-mingw32- zlib1.dll
```

Set `-DHARNESS_DS_TEST_ZLIB=/absolute/path/to/zlib1.dll` when configuring.
The runtime loads the codec from the application's directory or System32 on
first use. An unavailable codec yields HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)
on the next marker. The build includes no codec binary. Memory sources may use
zero staging. File decompression serializes input staging and caps each
ordinary-page transfer at 32 MiB. Each decoder uses a separate output buffer
to keep failed or overlapping decompressions from publishing partial bytes.

The seven focused storage/runtime Wine fixtures passed three consecutive times
on the tested build. The public Microsoft sample supplies the base queue,
status and file identifiers and slot order. Slot 10 uses the extended descriptor
with the documented auto-submit option. The fixture uses the base queue IID
through that slot. The title's queue IID and use of this path remain unverified.
One worker per queue preserves FIFO completion. Priority arbitration, GPU fence
signals, queue error events and records, page-array destinations, large-page
transfers, BCPack and swizzling are outside the verified implementation.
Queue Close aborts queued markers and waits for its worker. Explicit file Close
waits for submitted reads and makes later submissions fail.

[Microsoft sample ABI](https://github.com/microsoft/Xbox-GDK-Samples/blob/main/Samples/System/SimpleDirectStorageCombo/DirectStorageWin32/dstorage_win32.h) ·
[Console request semantics](https://learn.microsoft.com/en-us/gaming/gdk/docs/features/console/storage/directstorage/directstorage-overview) ·
[Extended queue options](https://learn.microsoft.com/en-us/gaming/gdk/docs/reference/system/dstorage/structs/dstorage_queue_options)
