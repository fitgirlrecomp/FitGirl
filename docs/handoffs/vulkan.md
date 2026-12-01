# Vulkan workstream handoff (RAI-7): graphics compatibility, presentation, texture formats, descriptors

Date: 2026-11-30. Author: Vulkan agent (Claude). The repository ignores `*.md`, so this file is
untracked. A copy is kept in `/home/raineri/raineri/docs/handoffs/vulkan.md`.

## Where things are

| Item | Value |
| --- | --- |
| Worktree | `/home/raineri/fitgirl-work/vulkan` |
| Branch | `vulkan/compat` (local only; not pushed, not merged) |
| Base | `gfx-compat` 9e15ddf (persistent presenter), plus main 74b85dd merged at c5830e1 |
| Build | `cmake --preset release-with-asserts -DHARNESS_PE_WINE="$HOME/.local/share/Steam/steamapps/common/Proton 10.0/files/bin/wine64"` then `cmake --build build/release-with-asserts` (run it twice if a parallel `d3d12_xs.dll` copy races; that race is pre-existing) |
| Debug build for boots | `cmake --preset debug -DHARNESS_PE_WINE=...` (build/debug; `boot-gfx.sh` takes DLLs from there) |
| GPU tests | `DISPLAY=:1 XAUTHORITY=/run/user/1000/gdm/Xauthority /home/raineri/fitgirl-work/bin/gpu-run --agent vulkan -- ctest --test-dir build/release-with-asserts -R 'd3d12_xs\|vk_validation\|wine_vulkan' -j1` |
| Wine prefix | `build/<preset>/pe-test-prefix` (own) |
| Logs / outputs | `out/` (ignored): ctest logs, census tables (`out/census/`), measurement scripts (`out/measure/`), the recovered patch |

Do not wrap tests in a raw `flock /tmp/fitgirl-gpu.lock`. Since `apply-gpu-guards`, the test
scripts re-exec themselves through `gpu-run`. Its re-entrant path does not set
`FITGIRL_GPU_LOCK_HELD`, so under a raw flock the script and `gpu-run` exec each other forever
while holding the lock. This is reported on RAI-5. Use `gpu-run` as the outer wrapper.
`boot-gfx.sh` takes the lock itself: call it directly, not under `gpu-run`.

The `apply-gpu-guards` edits in this worktree (tests/CMakeLists.txt, tests/runtime/*.sh,
tests/gpu/*) belong to the coordinator. They are left uncommitted on purpose.

## Commits on vulkan/compat (beyond main)

1. `9e15ddf` (gfx-compat, previous agent): persistent presenter and SRV census by layout.
2. `0c9c0e9`: the uncommitted gfx-compat work, recovered verbatim: texture-memory samples for
   the census (`D3D12XS_SRV_SAMPLE_DUMP=1`). `.worktrees/gfx` is untouched. `third_party/dxil-spirv`
   there is a symlink to main's fetched copy. It is MIT, recorded in `third_party/NOTICES.txt`
   and fetched by `scripts/fetch-dxil-spirv.sh`, so it is not committed (this worktree has the
   same symlink).
3. `c5830e1`: merge of main 74b85dd (clean).
4. `8f1247b`: presentation rebuild-storm guard; minimize, drag-resize and storm fixtures.
5. `0473731`: texture formats in the T# encoder and decoder, plus draw refusals counted by reason.
   The subject line says "36 more"; the correct count is 35 new DXGI formats (40 encodable
   against 5 before).
6. `9b7a6b9`: triangle strips on the RDNA draw path.
7. `eb5189d`: SRVs from a later mip or slice, encoded as the texture rebased at their first
   subresource.

8. `1f1f3ee`: tests take the shared GPU lock (byte-identical to Nexus's 6db8397).
9. `5dd6ef1` (RAI-9): linear texture layout at 256-byte subresource offsets (was 512), so the
   layout fits the console-exact sizes of `fcb4ec3`.
10. `fcb4ec3` (RAI-9): resource sizes as GFX10 addrlib computes them. See "Resource sizing" below.

Tests at eb5189d: `ctest -R 'd3d12_xs|vk_validation|wine_vulkan'` passes 22/22, including the
validation-layer runs (zero messages) and the negative controls (which fail as required).
`harness_tests` passes 145/145.

## What is achieved, and at which level

The levels are distinct claims: compiled, translated, recorded, executed on GPU, visible on screen.

### Presentation (executed on GPU and presented to a real X11 window, :1, RTX 4060, Proton 10)

The previous agent's presenter (9e15ddf) keeps one surface and swapchain per window, 3 frame
slots and no device-idle wait. It measured 0.4–2 ms per present in boot g3, against about 140 ms
before.

I measured the remaining cases myself:
- A minimized window reports a 0×0 surface. Presents are refused in 0.1–1 ms, the swapchain is
  kept, and after restore it is reused with no rebuild and the correct pixel.
- FIFO paces presents at about 16.5 ms.

Added in 8f1247b, the storm guard:
- A surface that keeps reporting SUBOPTIMAL at an unchanged extent is rebuilt at most twice,
  then kept (frames are still shown) until the extent changes or a present succeeds.
- Persistent OUT_OF_DATE gets exponential backoff: after 3 rebuilds that never presented,
  presents are skipped 2, 4 … 64 at a time.
- Fault injection: `D3D12XS_PRESENT_INJECT=s|o`. Negative control:
  `D3D12XS_PRESENT_NO_STORM_GUARD=1`.

Fixtures (graphics_test, also run under the Khronos validation layer with zero messages):

| Check | Result |
| --- | --- |
| 60 presents into one window | 1 swapchain, every frame shows its own content |
| Resize / new window | exactly 1 rebuild each |
| Drag resize through 8 extents, then 30 presents at a constant one | exactly 8 rebuilds, then 0 |
| Minimized | refused, under 250 ms each, swapchain kept; restore with at most 1 rebuild |
| Injected SUBOPTIMAL | at most 2 rebuilds in 20 presents, every frame shown (control: 9 or more in 10) |
| Injected OUT_OF_DATE | at most 8 rebuilds in 40 presents (control: 10 or more in 10); shown again after the backoff |

Not verified on the title: whether the title window ever reports SUBOPTIMAL or OUT_OF_DATE.
No boot was possible this session (disk; see Blockers).

Frame pacing on the title, from an existing run rather than a new measurement: boot
`derived/run/boot2-20261130T100436Z-g3-present` (previous agent, presenter 9e15ddf). Only
sampled present lines are logged (the first 64, then every 16th), so n = 66 of about 2100
presents; the 3 synchronous warm-up presents are excluded; quantiles are linear.

| Quantity | Median | IQR | P99 | Max |
| --- | --- | --- | --- | --- |
| Time inside a present (`present_us`) | 0.63 ms | 0.53 ms | 2.5 ms | 2.9 ms |
| Interval between presents (`frame_ms`) | 35.5 ms | 3 ms | (11.4 s) | 29.9 s |

The interval median is close to the title's own 30 Hz pacing (device slot 78: 33333 µs). The
P99 is dominated by the known loading frame of about 30 s, a progression issue on the xmem side
since fixed on main. VRAM was not sampled in that run.

### Texture formats and descriptors (unit-tested; GPU-sampled through the translated RDNA pixel shader)

- **Encoder** (`rt/rdna_descriptors.hpp`): DXGI → GFX10 IMG_FORMAT plus dst_sel. **Decoder**
  (`shader::rdna::describe_texture`): IMG_FORMAT → VkFormat plus element bytes.
  **Layout** (`objects.hpp guest_texture_shape`): VkFormat → a DXGI format of the same element size.
- Format numbers come from Mesa `src/amd/registers/gfx10-rsrc.json` and `gfx10_format_table.py`
  (main 34d4699a, fetched 2026-11-30, MIT). Copies and SHA-256 sums are in `out/ref/`. AMD names
  list channels most-significant first.
- `xsh_texture_view` keeps its layout, so there is no ABI bump. `texel_bytes` now means bytes
  per element (a 4×4 block for BC formats). The proposal is posted on RAI-8 (Helios).

Supported list: T# encodable and sampled (float class).

| DXGI | Format | GFX10 IMG | VkFormat | GPU-sampled in rdna_draw_test |
| --- | --- | --- | --- | --- |
| 2 | R32G32B32A32_FLOAT | 77 | R32G32B32A32_SFLOAT | yes (earlier fixture) |
| 10 / 11 / 13 | R16G16B16A16 FLOAT / UNORM / SNORM | 71 / 65 / 66 | R16G16B16A16_* | FLOAT, UNORM |
| 16 | R32G32_FLOAT | 64 | R32G32_SFLOAT | yes |
| 24 | R10G10B10A2_UNORM | 50 (2_10_10_10) | A2B10G10R10_UNORM_PACK32 | yes |
| 26 | R11G11B10_FLOAT | 36 (10_11_11_FLOAT) | B10G11R11_UFLOAT_PACK32 | yes |
| 28 / 29 / 31 | R8G8B8A8 UNORM / SRGB / SNORM | 56 / 130 / 57 | R8G8B8A8_* | UNORM, SRGB |
| 34 / 35 / 37 | R16G16 FLOAT / UNORM / SNORM | 29 / 23 / 24 | R16G16_* | FLOAT, UNORM |
| 41 | R32_FLOAT | 22 | R32_SFLOAT | yes (earlier) |
| 49 / 51 | R8G8 UNORM / SNORM | 14 / 15 | R8G8_* | both |
| 54 / 56 / 58 | R16 FLOAT / UNORM / SNORM | 13 / 7 / 8 | R16_* | FLOAT, UNORM |
| 61 / 63 / 65 | R8 UNORM / SNORM, A8_UNORM | 1 / 2 / 1 (sel 0,0,0,X) | R8_* | R8_UNORM (earlier) |
| 67 | R9G9B9E5_SHAREDEXP | 132 (5_9_9_9_FLOAT) | E5B9G9R9_UFLOAT_PACK32 | yes |
| 71 / 72 | BC1 UNORM / SRGB | 169 / 170 | BC1_RGBA_* | UNORM |
| 74 / 75 | BC2 UNORM / SRGB | 171 / 172 | BC2_* | unit test only |
| 77 / 78 | BC3 UNORM / SRGB | 173 / 174 | BC3_* | UNORM |
| 80 / 81 | BC4 UNORM / SNORM | 175 / 176 | BC4_* | UNORM |
| 83 / 84 | BC5 UNORM / SNORM | 177 / 178 | BC5_* | unit test only |
| 87 / 88 / 91 | B8G8R8A8 / B8G8R8X8 UNORM, B8G8R8A8 SRGB | 56 / 56 / 130 (sel B,G,R,A/1) | R8G8B8A8_* + swizzle | BGRA (earlier) |
| 95 / 96 | BC6H UF16 / SF16 | 179 / 180 | BC6H_* | unit test only |
| 98 / 99 | BC7 UNORM / SRGB | 181 / 182 | BC7_* | UNORM (mode 6) |

How the oracles are built:
- **GPU fixture:** for each format, `make_format_texture` in rdna_draw_test.c writes the bytes,
  an independent CPU reference decoder decodes them, and the pixel oracle is the decoded value
  times the shader constant, compared within ±1 LSB.
- **GPU control:** the R16_UNORM bytes under an R16_FLOAT T# must miss the oracle.
- **Unit test:** an oracle table covers all 40 formats (IMG number, VkFormat from vulkan_core.h,
  swizzle, element size equal to `rt::format_info`). Integer DXGI formats and IMG 20/155/156 are
  refused. Mutation check: mapping R11G11B10F to 11_11_10 fails the test.

Unsupported list (null T#, counted by the census):

| What | Why | Owner / next step |
| --- | --- | --- |
| Integer formats: R32_UINT (≈132 SRVs in g4), R8_UINT, R8G8_UINT, R16_UINT, R32G32_UINT, RGBA32_UINT, R16G16_UINT, RGBA8_UINT | need a uint/sint SPIR-V image type | Helios: proposed `numeric` field plus ABI bump (RAI-8) |
| 3D / 1D resources (≈260), Cube / CubeArray views | decoder takes T# types 9/13 only; no 3D image creation | ABI proposal on RAI-8: `type, depth, base_level, base_layer`; Vulkan side implements image/view creation |
| Array views of part of the mip chain from slice > 0; later-mip views of render-target/depth resources | not exact as a rebased texture; RT contents live in the VkImage, found by base address | needs BASE_LEVEL/BASE_ARRAY in the decoder (same ABI proposal) |
| Plane slice ≠ 0 (DXGI 21/22, depth/stencil planes), B5G5R5A1 / B5G6R5, multisampled | not implemented | low counts |

Later-mip / later-slice views (commit 7, unit-level plus d3d_test T# words): views whose
MostDetailedMip or FirstArraySlice is not 0 are encoded as the standalone texture at their first
subresource. This is exact in the linear layout for one slice (any mips) or for whole mip chains.
A property test over 5 shapes and more than 300 view ranges, plus a control for the refused case,
covers it. Render-target/depth resources are excluded.

Census coverage (prediction, not verified on the title): `out/census/*.md` tabulates the last
census dump of boots g4-texsample and s16-again against the new encoder. In g4 (4612 texture
SRVs, about 300 encoded before), the following move from null to encodable once format alone
was the reason:
- R16_UNORM 2D-array ×2081 and 2D ×126;
- R11G11B10F ×67, BC3 ×80, BC7 ×70, RGB9E5 ×53, R16F ×53, RGBA16F ×55, R10G10B10A2 ×41,
  BC1 ×39, RG8 ×34, RG16F ×29, sRGB ×24, RG32F ×24, …
- about 960 "first mip / slice not 0" views, where single-slice or whole-chain.

### Draw path (executed on GPU in fixtures)

- **TRIANGLESTRIP** (D3D topology 5, refused in boots s16-absent/s16-again): non-rect RDNA
  pipelines use `VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY`. Fixtures cover strip coverage of a quad,
  odd-triangle facing under cull back, a list control, and an indexed strip refused (whether
  the console enables primitive restart is not established).
- **Draw refusals by reason:** the stats summary now prints
  `d3d12_xs.dll: stats draw refused count=N reason=...` for every reason, including the decoder's
  message, so boots report totals that the rate-limited log hides. Nexus asked for this.

### Existing rendering-correctness fixtures (rdna_draw_test, GPU, validation clean)

| Area | Covered | Refused (not implemented) |
| --- | --- | --- |
| Blend | off, src-alpha / inv-src-alpha, additive, reverse subtract, blend factor (OMSetBlendFactor and default), write mask | unsupported blend factors |
| Depth | LESS / GREATER, write and no-write, tag-0 console blocks | stencil |
| Raster | cull none / back / front, front face, rect lists never culled, strips | wireframe |
| Other | texture point / bilinear / anisotropic, mips, 2D arrays, render-to-texture, feedback loop refused | — |

Not covered yet: depth bias, min/max blend ops, dual-source blending, stencil.

## Shared GPU scheduler (temporary ownership on the board's request, 2026-11-30)

- `bin/gpu-run` re-entrancy fix: a raw `flock` ancestor plus a guarded script used to exec-loop
  while holding the lock. Backup: `gpu-run.bak-20261130-reentry`.
- `bin/gpu-selftest` gained a raw-flock / legacy-holder case. It passes, and the old tool fails
  it (the control).
- `GTA6/derived/run/boot-v2.sh` and `boot.sh` now run under the lock (re-exec through `gpu-run`
  unless it is already held). Backups: `*.bak-20261130-gpulock`.
- Unguarded and untouched: the owner's trees (`/home/raineri/raineri` main, `.worktrees/gfx`,
  `shader-recompiler`).
- Details: RAI-7 progress comment and RAI-5.

## Interface with Helios (RAI-8)

- Helios's ABI 13 is agreed: `xsh_rdna_texture.dim`, `xsh_texture_view.depth` / `view_type`,
  T# type 10, and compute `tg_size_sgpr` / `lds_bytes`. Helios edits the compute path of
  `pipeline.cpp` on its branch.
- Vulkan implements 3D image/view creation and upload once Helios posts the ABI 13 commit.
- Expect a textual merge conflict in `describe_texture` between 0473731 (format table) and
  Helios's type-10 change. Keep both.

## Title boots of vulkan/compat (2026-11-30, after the disk was freed)

Booted through `out/measure/boot-measured.sh` (boot-gfx.sh, then boot-v2.sh under the GPU lock).
Debug DLLs built from this worktree at 1f1f3ee. Fresh prefix. BOOT_TIMEOUT 180 s.

| Run (GTA6/derived/run) | Switches | Result |
|---|---|---|
| boot2-20261130T151410Z-v1-formats | none | ran the full 180 s (exit 124 = timeout); originals unchanged |
| boot2-20261130T151755Z-v2-census | `D3D12XS_FRAME_DUMP_EVERY=40` (stats and SRV census every 40th present) | ran the full 180 s; originals unchanged |

**v2-census stats, at the last dump (around present 1680):**
- **Presentation:** `presents=1680`, `presents_shown=1679`.
- **Draws:** `rdna_draws_requested=33088`, `recorded=33086`, `refused=2`. The only refusal reason
  is "flat attributes with the rect list emulation" (×2).
- **Triangle strips:** no "topology not supported" refusal. The s16-again baseline had 6, all for
  topology 5 (TRIANGLESTRIP).
- **Indexed draws:** 29730 requested, 29728 recorded.
- **T# per SRV:** `srv_tsharp_encoded=3259`, `srv_tsharp_not_encoded=1436`.
  - Baseline boot2-20261130T110500Z-s16-again (main f0a10e7): 303 / 4146.
  - Caveat: that baseline died at 38 s (exit=3), so it covers a shorter boot.

**SRV census by outcome, last dump (4616 SRVs):**

| SRVs | Outcome |
|---|---|
| 3148 | encoded |
| 87 | encoded, rebased at the first mip / slice (eb5189d) |
| 868 | most detailed mip / first slice ≠ 0 of a render-target or depth resource (tiled; not rebased by design) |
| 248 | format, address or size outside the encoder (mostly the integer formats: R32_UINT ×107, R8G8_UINT ×32, R16_UINT ×30, R8_UINT ×29) |
| 246 | 1D / 3D resource (needs Helios ABI 13) |
| 10 | cube / cube-array / MS view dimension |
| 9 | plane slice ≠ 0 |

- R16_UNORM, the most frequent format: 2081 2D-array SRVs plus 126 2D SRVs now encoded. In the
  baseline these were refused as "format outside the encoder".
- Per-format table: `out/census/boot2-20261130T151755Z-v2-census.md`.

**Frame time, VRAM and presents** (`frame_ms` / `present_us` lines; 68–70 such lines are logged
per boot):
- frame_ms: p50 34, p90 35.
- p99 ≈ 5.6 s: one loading-time stall gap, not steady-state pacing.
- present: p50 0.49 ms.
- VRAM (whole GPU, desktop idle about 1.1 GiB): median 1350 MiB, peak 1443 MiB; GPU utilization
  median 22%. Source: `out/measure/vram-v1-formats-20261130T151409Z.json`, 728 samples over 193 s.

**Achieved level:** command recording and GPU execution of the draws above, with visible
presentation through the swapchain. The presented frame's centre pixel is a constant dark colour
(`center_rgba=0xff2c2020`). These boots did not check whether the title's menu content is correct.

## Boot storage (board request 2026-11-30, all agents)

`/home/raineri/fitgirl-work/bin/boot-storage` and `boot-storage-selftest`. The policy and its
integration are described in `/home/raineri/fitgirl-work/storage/README.md`.
- Retention: 5 most recent boot environments per agent, plus milestones.
- Free-space floor: 30 GiB.
- `game/` is hard-linked from a content cache.
- Evidence is rescued before any removal.
- Every operation is logged to `storage/cleanup.jsonl`.

## Resource sizing (RAI-9, critical path of the main loading screen)

`rt::resource_bound_bytes` / `rt::resource_alignment` (libs/runtime/common/include/rt/resource_size.hpp)
follow Mesa's `Gfx10Lib::ComputeSurfaceInfoMacroTiled`: mip tail only with mips, tail dims per
`GetMipTailDim`, `GetMaxNumMipsInTail` limit, tail = one block, no pow2 padding, addrlib block
shapes; small placement granted only when mip 0 of one slice fits 16 4 KiB thin tiles.
- Stage: compiled and unit-tested; **sized correctly on the corpus**: 87993/87993 ttdb resources
  equal the pack footprint, 0 planner stops (was 3392), with Nexus's tool reading 3D records as
  3D (patch `out/rai9/ttdb-resource-sizes-3d.diff`, type field bits 54-55; as committed the tool
  assumes 2D and reports 1 stop, ttdb_graphics record 901). Negative control: old header, 3392.
- Not booted by me: Nexus boots against `fcb4ec3` (RAI-6). Risk to watch: whether the title
  passes TEXTURE3D for the three type-1 records (inferred from pack data, not from its code).
- Scratch oracle tree: `/home/raineri/fitgirl-work/scratch/vulkan-rai9-oracle` (my branch +
  cherry-picked 79437fc + the patch; build dir inside). Experiments: `out/rai9/`.
- MSAA block shapes not modelled (samples multiply), ASSUMED.

## Depth-stencil formats (RAI-22, critical path; 2026-12-01)

Commit `ea6a122` on vulkan/compat. Stop it fixes: Nexus boot t15 (exit 86 at 322.5 s), the title's
first ClearDepthStencilView (flags 2, stencil only) on a 256x256 R32G8X24_TYPELESS resource.
- Images: DXGI 19/20 -> VK_FORMAT_D32_SFLOAT_S8_UINT, 53/55 -> VK_FORMAT_D16_UNORM, 39/40 D32 as
  before (typeless members only with ALLOW_DEPTH_STENCIL).
- `dsv_target` (views.cpp): mip / slices / aspects / read-only flags of a DSV; TEXTURE2D, 2D array,
  and MS dimensions on single-sampled images (the title's DSV #1 is TEXTURE2DMS).
- ClearDepthStencilView: flags 1/2/3 on the view's mip and slices; stencil of D32/D16 skipped (logged).
- Draws: D32 / D32S8 / D16 DSVs at their mip and slice; D32S8 attached as depth + stencil (load/store,
  no stencil test); read-only-depth DSV disables writes. Title pipelines still carry no depth state
  (pipeline.cpp), so title draws ignore their DSVs (stat `rdna_draws_depth_ignored`).
- Fixtures: rdna_draw_test +20 checks (readback through `XRuntimeProbeDepthStencil`), validation run
  clean; negative control `rdna_draw_depth_control` fails on the stencil-only check. GPU suite 27/27.
- Boot `out/rai22/runs/boot-20261201T112105Z-v1-depth` (Nexus t15 DLL set + d3d12_xs/xshader from
  ea6a122, launcher `out/rai22/boot-vulkan.sh`, Nexus's driver and route): the clear passes (image
  vk_format 130 created); **next stop: console list slot 129** (rdx 0x34, r8 1, r9 1, return
  exe+0x14325b658), right after binding a pipeline whose VS did not translate. With vulkan HEAD the
  route's frame hashes differ from 49dd195's, so each hash wait times out (60 s) and the driver
  presses blind; it still reached every screen and wrote the saves.
- Not done: SRVs of depth resources (format 21 R32_FLOAT_X8X24 gets no T#: null texture, samples 0;
  41 views of D32 resources read guest memory, not the depth image). D24S8 (44/45), MS depth.
- Follow-ups (2026-12-01): Nexus builds on ea6a122 directly (RAI-24). Nexus reconciled the
  duplicate xg_xs slot-2 fixes (my 3062037/ba0c37e, their f305a17) as merge `37eca73` on
  nexus/progression: one `rt/xg_layout.hpp`, plane +0x10 is now the array-slice stride (lock
  exe+0x145121854 multiplies it by the slice; single slice = whole resource, so the Bink planes are
  unchanged), depth formats get no layout (GetResourceLayout stops). Reviewed: consistent with ea6a122
  (depth data lives in Vulkan images). `git merge-tree vulkan/compat 37eca73` conflicts only in the
  same two files as color-load.
- **RAI-26 fold of vulkan/color-load into compat:** conflicts in `rt/rdna_draw_rules.hpp` and
  `d3d12_xs/src/rdna_draw.cpp`. Nexus's scratch resolution (nexus-int 9d31fcc): take color-load's
  `view_format` / `color_target_format` path in rdna_draw.cpp, keep both rule sets in
  rdna_draw_rules.hpp, and change compat's `d.format = target_format` to `img.format`.
- Helios (RAI-25) will raise the RDNA push range 128 -> 256 B (PS user SGPRs to s20) as a
  cross-owner d3d12_xs commit; review it after it lands.

## Blockers and open items

1. **ABI proposals pending Helios (RAI-8):**
   - Integer formats (`numeric`): about 200 SRVs in the census.
   - 3D / 1D (ABI 13): 246 SRVs.
2. **Next draw-path items, by boot evidence:**
   - "flat attributes with the rect list emulation" (2 draws): the geometry shader needs to pass
     flat outputs from the provoking vertex.
   - "a stage did not translate": Helios.
   - 868 SRVs at mip/slice ≠ 0 of render-target/depth resources: need the tiled layout.
3. **Compute:** "no runnable compute pipeline" refusals (about 4450 dispatches in v1-formats).
   This is Helios's track.

## Hypotheses (not verified)

- An all-zero T# samples 0 on AMD hardware (existing assumption, rdna_draw.cpp).
- The title's texels are linear at every Layout. This was seen for one R8 sample at Layout 0x102
  (glyph atlas, `GTA6/derived/texview`), not for others.
- Strip indices without cuts: primitive restart disabled. Indexed strips are refused until this
  is established.
