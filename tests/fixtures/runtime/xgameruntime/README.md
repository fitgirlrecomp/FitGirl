# Runtime review checkpoint

The installation monitor owns its progress notifications. On 87ac561 a second
monitor could unregister the first monitor's token. Repeatedly closing a monitor
with one registered callback also exhausted all 64 slots. The Wine fixture checks
both failures, owner-only removal, and a second removal of the same token. The
provider now synchronizes registration, removal and monitor close together.
[Microsoft monitor lifetime contract](https://learn.microsoft.com/en-us/gaming/gdk/docs/reference/system/xpackage/functions/xpackagecloseinstallationmonitorhandle)

With the optional zlib fixture configured as described in the storage checkpoint,
the commands below built both replacement DLLs and passed all seven tests three
times using Proton 10.0 and Clang 19.1.7. Exact-output comparison also checks the
two intentional xgameruntime diagnostic exits.

```sh
cmake --build --preset debug --target xgameruntime_fixtures xcrdapi_fixtures
ctest --preset debug -R '^wine_(xcrdapi|xgameruntime)' --output-on-failure --repeat until-fail:3
```

## Independent findings for review

- The task-queue provider in `providers.cpp` installs only creation and the
  thread check. It allocates a handle with two dispatch modes. Close, callback
  submission, dispatch and XAsync lifecycle methods still take diagnostic paths.
  The existing slot control expects process exit 86. Creation success gives no
  evidence of work, completion delivery, cancellation or a working wait.
- The first-call caches for title ID, package byte count, console ID and storage
  path use atomic state flags but allow two threads to initialize the same
  non-atomic payload concurrently. The package cache can also repeat its tree
  traversal. These are source-review findings. No title stall was attributed
  to them and no timing measurement was taken.
- At runtime-layer commit 6f990e6, the new XG texture address computer inherits
  the shared static-object QueryInterface and overrides only AddRef and Release
  among the IUnknown methods. A successful query consequently omits the
  reference that its caller owns. The storage fixture reproduces the same
  pattern on the baseline file object. The XG finding is from source inspection
  and belongs to the graphics owner.
- The common kernel32 import list grew on both branches. Preserve both sets
  of imports when integrating after review. This branch was validated on its
  isolated base 79cb354.
