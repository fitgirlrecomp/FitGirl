# Boot milestones and stop signatures (fg-boot-metric)

Status: proposed by Nexus, 2026-11-30 (RAI-10), implements ADR-0001 section 3.6. Tool:
`tools/boot-metric/fg-boot-metric`; baseline: `tools/boot-metric/baseline.json`; parser test:
`ctest -R boot_metric_parser` (fixtures `tests/fixtures/boot-metric/`, synthetic logs in the
layer's own line formats).

## Context

Unit and contract tests cannot show how far the title gets; only a boot does, and boots are
serialized by the single GPU. A change can keep every test green and still make the title stop
earlier. We need a number per boot that can be compared: the furthest milestone and the reason
the boot stopped, read from the logs the boot already writes (no new instrumentation, no new boots).

## Decision

### Usage

    fg-boot-metric RUN_DIR                              # JSON: milestone, every milestone reached (line, ms), stop
    fg-boot-metric RUN_DIR... --compare tools/boot-metric/baseline.json
    fg-boot-metric RUN_DIR... --make-baseline > baseline.json

`RUN_DIR` is a boot run directory (`boot-nexus.sh`, `boot-v2.sh`: `stderr-stamped.txt` or
`stderr.txt`, `exit.txt`, `dllset-README.txt` or the DLL set named in `stub-dir.txt` for the commit)
or one log file. Run the boot with `D3D12XS_FRAME_DUMP_EVERY` set (e.g. 10), or the frame-based
milestones cannot be seen.

`--compare` exit status: **0** every run reached at least the baseline milestone, or stopped with
the baseline's stop signature (the same point of death; see Limitations); **1** some run is WORSE;
**3** some run is lower but showed frames that no rule classifies (UNCERTAIN: probably changed
rendering, classify them before concluding); **2** usage error or unreadable input. A different stop
signature at the same milestone is printed, not failed.

### Milestones (in order; the furthest one reached anywhere in the log counts)

| # | Milestone | Evidence (log line of this layer) |
|---|---|---|
| 0 | `none` | nothing below |
| 1 | `title_started` | `xgameruntime: InitializeApiImpl*` |
| 2 | `device_created` | `D3D12XboxCreateDevice` |
| 3 | `first_frame` | `render target presented` or `frame dump` (may be black) |
| 4 | `first_image` | a `frame dump` with `nonblack_pixels` > 0 |
| 5 | `account_picker` | a non-black frame after `XUserAddAsync` and before sign-in: the start screen (ACCOUNT PICKER (Y) / PLAYER (A)); its hash varies between runs, so it is not matched by hash |
| 6 | `signed_in` | `XGameSaveEnumerateContainerInfo`: the title enumerates the user's saves right after A on the start screen |
| 7 | `boot_loading` | after sign-in, frame `0x5f13370e8ef3b6d1` or any frame with every pixel non-black: the uniform gray (17,17,17) loading screen |
| 8 | `first_run_setup` | after sign-in, one of the frames NAVIGATION EXPERIENCE `0x0d74c8f5807b0377`, UI TEXT SIZE `0xf88391b4b44989b3`, SUBTITLES `0x044847dbe21ccc5f`, BRIGHTNESS `0x126b75916fe87827`, FINISH SETUP? `0xb6e5b612a1fff2a7` |
| 9 | `legal_notices` | after sign-in, LEGAL NOTICES frames `0x3323f36b86b41299` (COPYRIGHT), `0x47d244208e581836`, `0xbc827cb79cb040f4` (PHOTOSENSITIVITY HEALTH WARNING), `0x078802a40cb9c6fa` (NEXT) |
| 10 | `legal_terms` | after sign-in, ROCKSTAR GAMES LEGAL TERMS & POLICIES frame `0xa227205d5f88d07e` (after NEXT on LEGAL NOTICES, boot t8-next; NEXT selected is `0x8d10066574a1fa44`, a `legal_notices` frame) |
| 11 | `terms_saved` | after sign-in, `xgameruntime: game-save update submitted container="Player"`: the legal terms were confirmed and the title saved its profile ("Save Game Header", boot t11-save) |
| 12 | `main_loading` | the main loading screen after the legal screens: **not observed yet, no rule**; add its frame or log evidence when a boot first reaches it |

Frame hashes are identified from the frame images of boots s16-readahead and s16-black
(`D3D12XS_IMAGE_DUMP`, 2026-11-30); every hash listed was looked at. They are `KNOWN_FRAMES` in
the tool.

### Stop signature (the first fatal title event in log order)

| Kind | Evidence | Signature |
|---|---|---|
| `int3` | `crash-diag title breakpoint rip=`, `int3-dump title int3 rip=`, or Wine `+seh` `code=80000003 ... addr=` inside the executable (0x140000000-0x150000000) | `int3 rip=0x144ffd879` |
| `watchdog` | `the title's hang watchdog fired (exe+X)` | `watchdog rip=0x142215c35` |
| `access_violation` | `crash-diag access violation rip=` inside the executable (faults in host modules - xmem's handled faults, Wine, the title's crash reporter - are not the stop) | `av rip=0x144e8b4b4 kind=0` (the faulting address varies, it is in the JSON detail only) |
| `stub_stop` | `harness-stub: X called (unimplemented)` (rt::stub, COM diagnostic slots, exit 86) | `stub_stop xapu.dll!XApuEnqueueCommand` |
| `hang` | no fatal event, killed by the launcher's timeout (exit 124/137/143 or none), no frame in the last 30 s | `hang` |
| `black_screen` | as above, frames still come but the last 5 frame dumps are all black, after a first image | `black_screen` |
| `alive_at_end` | as above, frames with content until the kill | `alive_at_end` |
| `crash` / `exit` | the title's crash report (`crashcontext.log`) without any of the above / any other exit | `crash (...)`, `exit=N` |

### Baseline (2026-11-30)

`tools/boot-metric/baseline.json` from the boots of the current code: n2 (74b85dd with the xmem
fix not yet committed), n4, b1-1, b1-2, b1-3 (76aee2e, the xmem fix). All five: **`boot_loading`, stop
`int3 rip=0x144ffd879`** (5/5), the title's read-planner int3 on a texture the layer sizes too small
(RAI-9). Regenerate it after the stop moves: `fg-boot-metric <runs> --make-baseline` (milestone =
the lowest of the runs, signature = the most common one) and commit it with the runs listed.

All boots parsed on 2026-11-30 (no new boots were run for this):

| Run | Commit | Exit | Milestone | Stop |
|---|---|---|---|---|
| s16-pad | 2bce0b5 | 86 | account_picker | stub_stop xapu.dll!XApuEnqueueCommand |
| s16-apu | af31307 | 86 | account_picker | stub_stop xgameruntime.dll!game-save[slot 14] |
| s16-save, s16-peek, s16-mapcost | 61a5906 | 5 | first_frame | watchdog rip=0x142215c35 |
| s16-hints | 61a5906 | 137 | signed_in | stub_stop xgameruntime.dll!QueryApiImpl |
| s16-absent | e2c678b | 124 | first_run_setup | alive_at_end |
| s16-advance | e2c678b | 3 | signed_in | int3 rip=0x144ffd879 |
| s16-scatter | e2c678b | 5 | first_frame | watchdog rip=0x142215c35 |
| s16-readahead | 4042e43 | 143 | **legal_notices** | black_screen |
| s16-black | db724d9 | 143 | **legal_notices** | black_screen |
| s16-drain | db724d9 | 5 | signed_in | av rip=0x1432cd692 kind=1 |
| s16-pool | 4b47710 | 5 | signed_in | av rip=0x144e8b4b4 kind=0 |
| s16-window, s16-again | f0a10e7 | 3 | signed_in | int3 rip=0x144ffd879 |
| bis-ra-1 | 4042e43 | 124 | boot_loading | alive_at_end (120 s timeout) |
| bis-ra-2, bis-ra-3 | 4042e43 | 3 | boot_loading | int3 rip=0x144ffd879 |
| n1-diag | 74b85dd+wip | 5 | boot_loading | av rip=0x144e8b4b4 kind=0 (fixed by 76aee2e) |
| n2-hide | 74b85dd+wip | 3 | boot_loading | int3 rip=0x144ffd879 |
| n3-view1 (`XMEM_VIEW_PAGES=1`) | 74b85dd+wip | 5 | device_created | watchdog rip=0x142215c35 |
| n4-noprefetch, b1-1..3 | 76aee2e | 3 | boot_loading | int3 rip=0x144ffd879 |

The furthest boots (LEGAL NOTICES, s16-readahead/s16-black) ran on DLL sets that later boots of the
same code (bis-ra-2/3) do not reproduce; why those two passed the int3 is not established.

## Alternatives considered

* *Count presents or frames.* Not a progression measure: a boot stuck on a black screen presents
  thousands of frames.
* *Milestones from frame hashes only.* Hashes change with the rendering (the start screen has had 3
  different hashes, LEGAL NOTICES 4); platform-API evidence is used wherever the title makes a
  characteristic call, hashes only for screens without one, and unknown frames make a comparison
  UNCERTAIN rather than WORSE.
* *Instrument the title's UI state.* Would need title-specific hooks; out of scope for a log parser.

## Limitations

* Frame dumps are sampled (`D3D12XS_FRAME_DUMP_EVERY`): a screen shown for less than the sampling
  interval can be missed (s16-again died at the same int3 as b1-1 but no gray frame was sampled,
  so it reads `signed_in`). Hence the rule that the baseline's stop signature counts as SAME.
* A rendering change (e.g. a glyph fix) changes the hashes of the UI screens: add the new hashes
  (look at the image first) in `KNOWN_FRAMES` and the table above.
* Boots are not deterministic; compare several runs (the tool fails if any is worse) and regenerate
  the baseline from 3-5 runs.
