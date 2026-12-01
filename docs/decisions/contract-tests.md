# Contract tests (consumer-owned interface oracles)

Status: proposed by Nexus, 2026-11-30 (RAI-10), under ADR-0001 section 3.4
(`/home/raineri/fitgirl-work/arch/ARCHITECTURE.md`). Registry of interfaces and their oracles:
`/home/raineri/fitgirl-work/arch/INTERFACES.md`.

## Context

Owners test their own code against their own understanding of it. A semantic error at an interface
passes those tests: `rt::resource_bound_bytes` (Vulkan) treated mip 0 of a 128x4 texture as a packed
mip tail and answered 0x1000 where the console footprint is 0x4000. Every owner's tests were green;
the title read 1 page of a 4-page compressed chunk and its read planner stopped at
`int3 rip=0x144ffd879` in 5 of 5 boots (n2, n4, b1-1..3). The error was found by a test written by
the *consumer* of the interface (Nexus: the title's read planner consumes the sizes), on real title
data: `ttdb_resource_sizes`.

## Decision

1. **When to write one.** The consumer of a shared interface (a row of `arch/INTERFACES.md`) writes a
   contract test when (a) a defect crossed the interface (mandatory, as part of the incident), or
   (b) it starts depending on behaviour the producer's own tests do not pin down. The oracle must be
   independent of the producer's code: real title data, the title's own expectations, a reference
   implementation, or a specification table. Re-using the producer's function as its own oracle is
   not a contract test.
2. **What it checks.** The interface's observable result (sizes, layouts, bytes, ABI), not internals,
   so the producer may change the implementation freely. It must be able to fail: add a negative
   control (`*_control_*`) when the oracle is synthetic; with real data, record the known failing
   case (here: record 13651 of `ttdb_maps_5_7`, 0x1000 vs 0x4000).
3. **Registration and naming.** One ctest per oracle, named after the interface or data it checks
   (`ttdb_resource_sizes`, `xsh_abi_snapshot`, ...), labelled `contract` plus `cpu` or `gpu` in
   `cmake/TestLabels.cmake` (one table; `test_labels` fails on a test without cpu/gpu).
   Tests that need data outside the repository are **always registered** and exit 77 (ctest
   *Skipped*, `SKIP_RETURN_CODE 77`) when the data is not configured, so a missing input is visible
   in every run instead of the test silently not existing. The data location is a cache variable
   that an environment variable of the same name overrides at test time.
4. **Ownership.** The consumer owns the test (code, data selection, expected values) and its row in
   `arch/INTERFACES.md`; the producer owns keeping it green. A failing contract test is fixed in the
   producer's code, or, if the oracle is wrong, by the consumer, after a comment on the producer's
   task with the evidence. Nobody deletes or weakens a contract test of another owner; changing the
   expectation needs the consumer's agreement on the task.
5. **How producers run them.** Before asking for a merge of a change to a shared interface:

       ctest -L contract --output-on-failure                         # all contract tests
       HARNESS_TTDB_DIR=/home/raineri/GTA6/GrandTheftAuto6/data/ttdb \
           ctest -L contract --output-on-failure                     # with the title's packs

   `ctest -L contract -LE gpu` needs no GPU lock. The integration gate (`bin/fg-integrate`) configures
   the data directories and runs them in every cycle; a contract test that passes on main and fails
   on the candidate is a REGRESSION assigned to the owner of the changed code.

## Alternatives considered

* *Producer-owned tests only.* The status quo; it missed the sizing defect (section Context).
* *Register data-dependent tests only when the data is configured* (the previous
  `if(HARNESS_TTDB_DIR)`). Rejected: the test vanished from listings and from `ctest -L contract`
  without a trace on machines without the data.
* *Commit the title data needed by the oracle.* Not allowed: game files and their analysis never
  enter the repository (README, legal section). The oracle reads the data where it is installed.

## Evidence

* `ttdb_resource_sizes` (`tools/ttdb-resource-sizes`, 79437fc) on the 46 packs of
  `data/ttdb` at main's sizing rule: 87993 resources, 3384 sized smaller than the pack footprint,
  3392 reads the planner would stop on (including record 13651, the boot stop). It fails today and
  is expected to pass after Vulkan's fix (RAI-9); run on 2026-11-30 with `ctest -L contract`
  (`HARNESS_TTDB_DIR` from the environment): Failed, the same counts.
* Without `HARNESS_TTDB_DIR`: `ttdb_resource_sizes ... Skipped` (exit 77).

## First instances and planned ones

| Test | Consumer (owner) | Producer | Interface | Data |
|---|---|---|---|---|
| `ttdb_resource_sizes` | nexus | vulkan | `rt::resource_bound_bytes`, `small_resource` | title `data/ttdb` packs (`HARNESS_TTDB_DIR`) |
| shader-ABI snapshot (planned) | vulkan | helios | `XSH_ABI_VERSION`, `xsh_*` structs | in-repo golden file |
| texture decode oracle (planned) | helios | vulkan | T#/V# formats, decode | synthetic + title textures |
| xmem view semantics (planned) | vulkan | nexus | guest memory import over xmem views | in-repo fixtures |
