# Nexus handoff: progression past Legal Notices (RAI-6)

## M1 (RAI-24, 2026-12-01 ~11:40Z): main loading screen in 5 cold runs of one combined build

- **xg reconcile: merge 37eca73** (vulkan/color-load bba66e8 into nexus/progression). One
  GetResourceLayout, rt/xg_layout.hpp; plane + 0x10 = array-slice stride (the lock, verified),
  depth formats stop, alignment 256 (Vulkan 5dd6ef1). Both test sets kept + stride case (negative
  control: plane + 0x10 = 0 fails 29 assertions). CPU 62/62.
- **Scratch combination 9d31fcc** (worktree nexus-int, detached): 37eca73 + vulkan/compat ea6a122
  + helios/recompiler 25db8d9; rdna_draw conflict resolved scratch-only (color-load's target
  formats, both rule sets kept, `d.format = img.format`). CPU 59/59. DLL set
  out/dllsets/20261201T114039Z-m1-9d31fcc. nexus-int's old t12-t15 edits are in `git stash`
  ("nexus-int t12-t15 scratch edits"), all already commits on nexus/progression.
- Route launcher: out/m1-boot.sh <label> [extra steps] (BOOT_DLLSET required): the t15 route.
- Vulkan's "loading screen" with the stinger (c23) is the boot_loading phase (~40-135 s, before
  the setup screens), not the main loading screen after the legal terms.
- **m1a** (runs/boot-20261201T114125Z-m1a, DLL set *-m1-9d31fcc): past the t15 depth clear
  (D32S8 image made); saves at 758.6 s; dark navy + spinner (bottom right); **stop 804.8 s,
  d3d12_xs console list slot 129** (+0x408) (0x5c, 1, 1) from wrapper exe+0x14555e640 after a
  one-stage ISA graphics PSO (no VS) on a depth-only 2048x2048 R32G8X24: mesh dispatch shape
  (HYPOTHESIS). **f1bf40d** (cross-owner) refuses it like an unrecordable RDNA draw; fixture v14,
  negative control = the m1a DLL ends on the stub. Posted on RAI-22 (Vulkan) and RAI-25 (Helios).
- color-load changed every setup-screen hash (backgrounds, video); hashes are identical between
  runs of one build (m1a = m1b). LEGAL NOTICES' PHOTOSENSITIVITY item counts down 5..1 and drops
  DOWN meanwhile (m1b lost sync there; killed). Route now hash-gated with both renderings'
  hashes + timeouts + a hash-free anchor for the first setup screen + driver step
  `until:BUTTON:MS:S:N:REGEX` (out/driver.py; also: the rest of a batch after a match is no
  longer dropped). Atlas's bin/boot-release.sh validator does not know `until` yet.


Branch `nexus/progression` (worktree /home/raineri/fitgirl-work/nexus, from `main` @ 74b85dd).
Own build (`build/debug`), boot prefixes and logs under `out/` (untracked). Boots: `out/boot-nexus.sh`
(fresh WINEPREFIX per run, prefix and game copy deleted after the run, GPU held only around the
title run through `/home/raineri/fitgirl-work/bin/gpu-run`).

## Latest (2026-12-01 06:20Z, RAI-20): past the save, the XG layout AV and the story-pack int3

Same route and DLL set as t11 (scratch merge 4e469cb, out/dllsets/20261201T013547Z-int-save)
with only xg_xs.dll / xgameruntime.dll rebuilt from nexus-int + these commits.

| Boot | Change | Result |
|---|---|---|
| t12-xglayout | f305a17 xg_xs slot 2 = GetResourceLayout | no AV; the lock at exe+0x145121894 maps; **int3 exe+0x144ffd879 at 291.9 s** |
| t13-tiling | + 7ed242b blob names, 7dfad66 addrlib mip tail | no int3; saves "Player", "SettingsProfileSettings", "Player" (285.5 s); dark navy `447da810` from 288 s; **stub QueryApiImpl {8836fe87-...} at 297.1 s** |
| t14-feature | + c72b908 feature query absent | feature query answered (297.5 s); **int3 exe+0x144ffd879 at 300.5 s**: ttdb_peds_3_3 record 3616, 4x2048 BC1 single mip, 1 tile read of an 8-tile chunk |
| t15-singlemip | + 4515dd5 no tail for a single mip | no int3; 2 handled title AVs at 302 s (run went on); dark navy until **stub d3d12_xs ClearDepthStencilView(unsupported form) at 322.5 s** (list slot 51, flags 2 = stencil only, no rects, the title's first DSV clear, caller exe+0x1450a64b3): Vulkan's |

**t15 stop decoded (2026-12-01, resumed session): Vulkan's, requested as RAI-22.** The DSV of the
clear (index 0x435) is on a 256x256 R32G8X24_TYPELESS (19) texture: `texture has no image backing:
DXGI format has no Vulkan mapping yet ... format=0x13` right before the stub. d3d12_xs maps only
39/40 to D32_SFLOAT; the title's DSVs are format 20 (D32_FLOAT_S8X24_UINT, on its 2560x1440 and
3840x2160 depth buffers too, SRV'd as 21) and 55 (D16_UNORM), all unmapped. The 2 AVs at 302 s
were both `xmem: access inside a remap window retried` (handled by design, not a defect). CPU suite
at 28df936: 58/58 (ttdb skipped). With HARNESS_TTDB_DIR on this branch alone the oracle fails
sizes (3403 stops: vulkan's resource_size fix isn't on this branch), level reads 0 stops: the
contract passes only on the integration tree, as intended.

1. **t11 AV (exe+0x14325936e) = our XG computer ABI.** The title releases computers through slot 1
   (exe+0x14034428d, 0x1416f7233, 0x145121a8f) and calls slot 2 = GetResourceLayout with a
   0x1b40-byte XG_RESOURCE_LAYOUT (lock exe+0x145121a84; readback object exe+0x140979c9f; both
   frames end at layout + 0x1b40). We had COM order: slot 2 freed the computer, the layout stayed
   stack garbage, the lock's row pitch was 0x3f800000 (1.0f) and exe+0x143259290 wrote 11 GiB
   past the texture. Fields the title reads: plane + 0x10 (array-slice stride); mip + 0x00 / 0x08 /
   0x10 / 0x1c (size, offset, 2D slice size, pitch bytes). Not compute, not slot 62 (Helios agreed).
2. **t12 int3 = GetResourceTiling's mip tail.** Read 0x10000 at page 0x8f4 of
   pack/story000/data/ttdb/vfx/ttdb_vfx.ttpf, a 0x20000 zlib chunk: record 14, 2048x1024 BC7, 9
   mips, 3 streamed, 44 tiles. We packed mip 3 (64x32 blocks) and said 43. Now addrlib's tail for
   mipmapped 2D (half a block wide, a block high, <= 12 mips; tail = 1 tile), the rule Vulkan's
   resource_size.hpp uses. The oracle skipped textures whose tile count disagreed with the pack
   (the bug itself); it now simulates them. All 57 packs (HARNESS_TTDB_DIR = package root, the
   pack/*/data/ttdb ones included) on the integration tree: 89248/89248 sizes, 28179 level
   layouts, 521 stops before, 0 after.
3. **t13 stub = runtime feature query** (wrapper exe+0x1455dca58, bool f(uint32) via slot 3, the
   shape of XGameRuntimeIsFeatureAvailable, HYPOTHESIS): an absent service; the wrapper then
   answers false (features 0x14 and 0x0a, the only ones asked).
4. Blob names (7ed242b): reversible %XX file names; invalid names E_INVALIDARG (fixtures s6-s8).
   Milestone terms_saved (7e7913c). CPU suite 58/58 (1 skip: ttdb data).

## Earlier (2026-12-01 01:40Z): past LEGAL NOTICES and the legal terms; next stop was a save name

The route (driver, by frame hash): A at the account picker; A on NAVIGATION EXPERIENCE, UI TEXT
SIZE, SUBTITLES, BRIGHTNESS, FINISH SETUP? (CONTINUE); on LEGAL NOTICES DOWN x3 + A = NEXT (the
bold "N t" item; the screen shows only BACK until NEXT is highlighted, then SELECT); on ROCKSTAR
GAMES LEGAL TERMS & POLICIES A, DOWN, A, DOWN, A (privacy policy, terms of service, CONFIRM; an
offline local test boot, no account, no network).

| Boot | Result |
|---|---|
| t7-zero | XCRDAPI_TEST_BLOCK_CODEC=zero: no refused read at all, LEGAL NOTICES pixel-identical, still no way forward with A: the refused BCPack reads are not why it waits |
| t8-next | NEXT on LEGAL NOTICES -> ROCKSTAR GAMES LEGAL TERMS & POLICIES at 239 s (milestone legal_terms, e0a2ca4) |
| t9-terms | CONFIRM -> the title creates save container "Player" and writes blob "Save Game Header": stub, our blob-name rule had no spaces (fixed d85724d) |
| t10-save | only one of 3 DOWNs registered (menu still animating), A opened PHOTOSENSITIVITY: route timing; stopped |
| t11-save | DOWNs 3 s apart: NEXT -> terms (263.6 s) -> CONFIRM -> saves written ("Player", "SettingsProfileSettings" 2 ops 0x1dd8 bytes) -> **uniform dark navy full screen (286.6 s, hash 0x447da81065ff46d1)** -> **crash at ~291 s**: AV write in the title (rip 0x14325936e) to 0x10a6f43000, outside every xmem region (158 MB past #19); Breakpad, exit 5 |

- t11 crash: exe+0x143259290 (no args) gets {pointer, byte count} from exe+0x144db7900(global
  0x14801dad8) (pointer 0xdec743000, in xmem region #4, the resource heap) and fills count / stride
  elements of 4 floats; the index reached ~0xae200000, so the count it got is enormous. Not traced
  yet whether that count comes from our runtime (a map / buffer size / GPU readback, e.g. slot 62's
  copy of data a refused compute dispatch never wrote) or from title data.

- An earlier run (boot2-20261130T103348Z-s16-readahead) had found NEXT the same way (DOWN DOWN A,
  DOWN A) and went black after it: the coordination notes (GTA6/derived/COORDENACAO-graficos-
  progressao.md) also say the missing glyphs come from refused draws (Vulkan's area).
- d3d12_xs refuses one compute dispatch (ISA 0x311b9e5fc666d0b5, 5x5x33) every frame from 13.8 s
  on (Helios/Vulkan area); not tied to the legal screens.

## LEGAL NOTICES findings (2026-12-01 01:15Z)

Combination main + nexus 8adb9e7 + vulkan 49dd195 (slot 62) + helios bae3491, scratch DLL set
out/dllsets/*-int-s62; the driver presses A on each first-run setup screen by frame hash.

| Boot | Result |
|---|---|
| t4-s62 | no stop; ~145 s on the gray boot-loading frame; NAVIGATION EXPERIENCE at 179 s; waits for input |
| t5-setup | NAVIGATION EXPERIENCE -> UI TEXT SIZE -> SUBTITLES -> BRIGHTNESS -> FINISH SETUP? -> **LEGAL NOTICES at 219.9 s** (hash 0x3323f36b86b41299); alive there until the 480 s timeout; A does nothing |
| t6-legal-b | the same, LEGAL NOTICES at 244.6 s; B goes back to FINISH SETUP? (253 s) |

- FINISH SETUP? offers SETTINGS / CONTINUE (A) / BACK (B); CONTINUE opens LEGAL NOTICES, which
  shows only BACK (B), an empty COPYRIGHT panel, and text with missing glyphs ("Ph t iti ity H lth
  W i g"; FINISH SETUP? too). No platform call is pending while it waits (t5: networking
  connectivity hint, xapu results "none ever complete"); no XCRDAPI request after 214 s.
- **Hypothesis (testing in t7):** the screen waits for content in the 126 BCPack reads refused at
  ~38 s (fonts / text atlases; the missing letters are consistent per letter). Diagnostic
  XCRDAPI_TEST_BLOCK_CODEC=zero (42c7b44) answers them with zero blocks and success.
- **BCPack path ready (177fdaf):** options bits 1..4 = BcpackMode (Helios RAI-16); decode_block()
  = source (memory or staged file) -> optional zlib to intermediate_size -> block_decode() ->
  deliver(). No decoder linked (licensing decision on RAI-16): every mode refused before I/O.
  Fixtures wine_xcrdapi_block_codec_refused / _identity.

## Earlier (2026-11-30 20:10Z): past the read-planner int3; stop = d3d12_xs command-list slot 62

Boot ladder on the combination main + nexus + vulkan fcb4ec3 + helios bae3491 (own scratch merge,
detached worktree /home/raineri/fitgirl-work/nexus-int; DLL sets under out/dllsets/*-int-*):

| Boot | Nexus | Stop |
|---|---|---|
| Atlas v1 (nexus 9830c75) | sizing fix only | int3 0x144ffd879 at 37 s: ttdb_graphics record 381, mip 1 read inside mip 0 (tile order) |
| t1-tiling (5c77749) | + tile order | no int3; 630 texture reads refused (option bit 21); exit 86 at 42 s: stub d3d12_xs console-command-list slot 62 |
| t2-pages (c8a426c) | + physical-page destinations | zlib page reads delivered; 126 reads with codecs 1/5/7 refused; same slot-62 stub, exit 86 at 42 s |
| t3-b78 (caa9f30 + vulkan b78d32c) | + oracle 3D request model; Vulkan's layout sizing | oracle 87993/87993, 0 stops (control without b78d32c: record 901 stops); boot: same slot-62 stub at 37.5 s, 126 reads refused (6/100/20 for codecs 1/5/7) |

1. **GetResourceTiling tile order (5c77749, cross-owner: rt/texture_tiling.hpp is vulkan+nexus).**
   The title builds its level table from the start tiles (exe+0x1403441f0, packed mips at tile 0)
   and reads its packs level by level with it (exe+0x1443c4850). The console order is smallest
   mips first. tools/ttdb-resource-sizes now checks every level-streamed texture (e0b1765): 27034
   of 27046 would stop with mip 0 first, 0 now. Combination: 87993/87993 sizes exact, 0 stops.
2. **Physical-page destinations (c8a426c).** Option bit 21: destination = &pageTable[(address -
   heap) >> 16] (exe+0x144ffd8c0), page offset = address & 0xffff; entries are xmem page numbers
   (exe+0x1455aa6a0). New xmem host export XMemHostWritePhysicalPages; fixture
   wine_xcrdapi_physical_pages + control.
3. **Pack codecs (RAI-16, Helios identifies the decoder; Nexus wires it into xcrdapi):** the chunk
   compression value equals the texture's BC format (1 BC1, 3 BC3, 4 BC4, 5 BC5, 6 BC6H, 7 BC7; 8 zlib
   for all) over all 1,014,499 chunks of the 46 packs: a per-format block codec (BCPack-like:
   hypothesis). 126 reads refused in t2/t3 (not 159: "request failed" lines duplicate 33).
4a. **Next stop after slot 62 (Vulkan's scratch no-op, boot combined-diag-headless): xg_xs computer
   slot 6** = GetTexelElementOffsetBytes (exe+0x145151e7d: plane, mip, x, y, z_or_slice, sample ->
   UINT64 offset). Implemented in b1cbb9d (linear layout, fixture x7-x8; the previous DLL stops on
   the same stub in the fixture).
4. **Open, Vulkan:** console command-list slot 62 (vtable offset 0x1f0), called at exe+0x140979699
   as (list, dst = CPU pointer, src = 0x144ecc8f0(resource) = its GPU address 0xba6be0000, bytes
   0x4000, 0): a GPU-to-CPU copy shape. The stub exits 86 (that is our stub exit code, not the
   title's). It is called whether or not the texture reads succeed (t1 and t2).
5. Exit 3 (earlier stops) is the title's Breakpad handler after the int3 (crash log + minidump in
   T:, upload fails: no network), confirmed for v1.
6. Record 901 (256x32x8 R16_FLOAT): the title creates it as TEXTURE3D with Layout 0x105 and
   Alignment 0 (t1 log, GetResourceAllocationInfo #315); d3d12_xs answers 0x80000 (64 KiB), the
   pack footprint is 0x40000 (4 KiB 3D blocks). Not a stop yet. The oracle reported it exact
   because it asks small first for every texture; the title decides with its own estimate
   (exe+0x140343e80: 16 of 122 3D requests ask 4 KiB first). Open, Nexus: mirror that decision
   in the oracle. Open, Vulkan: size by desc.Layout (0x105 = SW_4KB_S? hypothesis).
7. Open, Nexus (Atlas): flaky wine_xmem_remap_window (view-split retry race, f0a10e7), with a
   stress test.

## State (2026-11-30, earlier)

The ~4 s-after-A boot failures were two distinct defects.

1. **Access violations on live title objects in scatter-mapped pages (xmem): fixed** in 76aee2e
   (unmaps inside a view hide pages with VirtualProtect instead of re-mapping their neighbours; a
   ring of recent remap windows in the fault handler). Reproducer `xmem_window_late` (fails 5/5 on
   74b85dd) and `xmem_hidden` with its `XMEM_HIDE=0` control. Boots n2, n4, b1-1..3 after the fix:
   no access violation in 5/5. Remaining exposure: a different page into one slot of a multi-page
   view still splits the view (counter `xmem: split maps shown pages again`, fires in every boot;
   no fault seen from it yet).

2. **The title's read-planner int3 (exe+0x144ffd879): root cause CONFIRMED, fix belongs to Vulkan
   (d3d12_xs texture sizing).** With (1) fixed it is deterministic: 5/5 boots stop at the same int3,
   same request (offset 0xe3a20000 of `data/ttdb/maps/ttdb_maps_5_7.ttpf`, 0x1000 bytes).
   Chain, from the stack dumps (`XCRDAPI_INT3_DUMP=1`) and the disassembly:
   - the planner (exe+0x144ffd520) splits a read along the pack's chunk table and stops when a
     compressed chunk would be read in part; chunk 37753 at page 0xe3a20 is zlib, 4 pages;
   - the read comes from the resource streamer (exe+0x1443c4850), which reads
     `typeTable[type].levelPages[k] * 4 KiB`; type 0x261 says 1 page;
   - the type table (BSS at exe+0x149c3e1d0) is filled by exe+0x1451fb7c7 from the pack's ETPF
     resource record (descriptor 0x012000581000c07f: 128x4, 1 mip, DXGI 11 R16G16B16A16_UNORM) with
     the size from **ID3D12Device::GetResourceAllocationInfo** (exe+0x140343e80, device slot 25,
     Alignment 4096 first);
   - d3d12_xs answers 0x1000 (`rt::resource_bound_bytes` treats mip 0 as a packed mip tail because
     its height 4 is below the 16-row 4 KiB block); the console's footprint is 4 KiB blocks of 32x16
     elements, 4 x 1 blocks = 0x4000, which is the pack's own span for that resource.
   Excluded: xcrdapi data delivery (no `request failed`; codec-8 chunks inflate to exactly their
   span), `destination_page_offset` (b1-3 logged none), a wrong shard (only shard 5 has a chunk
   boundary at that page), memory corruption (the offset is a real chunk start).

## Reproducer (CPU only)

`tools/ttdb-resource-sizes` (79437fc): decodes every RDS5 pack's chunk table and ETPF records,
sizes each resource with the layer's `rt::resource_bound_bytes` and runs the planner's checks.
`ctest -R ttdb_resource_sizes` after configuring with
`-DHARNESS_TTDB_DIR=/home/raineri/GTA6/GrandTheftAuto6/data/ttdb` (opt-in: game data outside the
repository; the test FAILS until the estimate is corrected).

| Size rule | Resources | Equal to pack footprint | Smaller | Larger | Planner stops |
|---|---|---|---|---|---|
| current (`main`) | 87993 | 84587 | 3384 | 22 | 3392 (incl. record 13651 = the boot failure) |
| candidate mip-tail rule (below) | 87993 | 87941 | 30 | 22 | 38 |

Candidate rule (tested only in a copy of the header, `out/rds5/candidate-tail-rule.diff`, not
committed: the file is Vulkan's): a 2D mip joins the packed tail only when it fits the tail in
both axes (`w <= blk.w / 2 && h <= blk.h`, AMD addrlib's mip-tail dimensions), not when it is
narrower than a block in either axis. The other 29 of the 30 smaller ones fit the D3D12 rule for
small placement: 4 KiB alignment only when mip 0 of one slice fits 16 4 KiB tiles (64 KiB), else
64 KiB alignment and blocks (1024x128 BC: 0x40000, not 0x20000). Open: 256x32 x8 R16_FLOAT
arrays (1 record), and 22 mipmapped BC1 64x64 / 128x128 that the layer sizes one page larger than
the pack (8 of them also stop the planner).

## Requested from Vulkan (RAI-7, by comment)

Correct `rt::resource_bound_bytes` / `small_resource` (libs/runtime/common/include/rt/
resource_size.hpp, d3d12_xs allocation.cpp) as above, and check it against
`ttdb_resource_sizes`. Expected after the fix: the boot passes exe+0x144ffd879.

## Tests

CPU-only subset (50 tests, GPU work refused by a wrapper set as `FITGIRL_GPU_RUN`) at 79437fc:
50/50. GPU-dependent tests not run: suspended by the board until Vulkan confirms the centralized
GPU lock. Last full suite: 116/116 at the start (needs DISPLAY=:1 for the swapchain fixtures).

## Next

0. When RAI-22 (Vulkan: depth-stencil formats + stencil DSV clear) lands: rebuild the scratch
   combination on vulkan/compat head (8af6398 or later) + nexus 28df936, boot the t15 route, find
   the stop after 322 s; then the >= 5 consecutive cold runs to the main loading screen (RAI-18).
1. (done) After the size fix: boot (GPU, once allowed and disk above the 12 GiB guard) and look for the
   next stop; then the progression items (stuck title states, platform services).
2. The remaining xmem split case (different page into a slot of a multi-page view). Host
   limits measured with out/scratch/host_window.c (Proton 10, CPU only): the plain split reads
   zeros without a fault (194 zero reads in 1 of 4 runs of 2000 splits); mapping the surviving
   parts inaccessible first is not possible here: MapViewOfFile3 with PAGE_GUARD | RW fails (87),
   and a view mapped PAGE_NOACCESS cannot be made PAGE_READWRITE (VirtualProtect 87). Left:
   avoid multi-page views where the title replaces single slots (XMEM_VIEW_PAGES cap; boot n3
   with cap 1: no split at all, but it died of a null write at exe+0x142215c35 in a title
   thread, cause unknown, one sample), or a Wine change.

## Coordination

The board's "multi-agent engineering architecture" brief was posted on RAI-6 but addresses the
technical director; forwarded to Atlas on RAI-5 (comment eba80392) with Nexus's evidence-based
input (consumer-owned contract tests like ttdb_resource_sizes, an ownership map for
libs/runtime/common, ctest LABELS gpu, boot stop signatures as a regression metric, tracked
handoffs, WIP commits before long runs).
