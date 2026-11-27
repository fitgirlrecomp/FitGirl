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
