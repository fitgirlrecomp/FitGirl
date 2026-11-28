# FitGirl

**An experimental Xbox Series X|S → PC compatibility project for Grand Theft Auto VI.**

![Status](https://img.shields.io/badge/status-experimental-orange)
![Graphics](https://img.shields.io/badge/graphics-Vulkan-AC162C)
![Platform](https://img.shields.io/badge/platform-Linux%20%2F%20Wine-555555)
![Shaders](https://img.shields.io/badge/shaders-DXIL%20%2B%20RDNA2-blue)
[![Discord](https://img.shields.io/badge/Discord-Join%20Community-5865F2?logo=discord&logoColor=white)](https://discord.gg/dmruDMr9h)

FitGirl is an independent engineering project exploring how the Xbox Series X|S version of GTA VI can run on PC hardware through a custom compatibility runtime, a Vulkan graphics backend, and shader recompilation.

The goal is not simply to make the game boot. We aim to achieve accurate rendering, efficient memory management, consistent frame pacing, stable gameplay, and competitive performance across PC hardware.

> **Development status — Experimental, not playable.** The executable initializes under Wine/Proton, and synthetic graphics rendering and presentation have been validated. A genuine game-rendered frame, the intro, the main menu, and gameplay have not yet been demonstrated by this project.

## Project at a glance

| | |
| --- | --- |
| Target | Xbox Series X\|S to PC compatibility |
| Current development platform | Linux x86-64, Wine/Proton |
| Graphics backend | Custom D3D12.x-to-Vulkan runtime |
| Shader frontends | DXIL → SPIR-V and RDNA2 ISA → SPIR-V |
| Implementation | C / C++ |
| Initial technical reference | VIctory / Marvisak |
| Reported test hardware | NVIDIA RTX 4060 8 GB, Tesla T4 16 GB, NVIDIA L4 |
| Long-term hardware targets | NVIDIA, AMD and Intel (support not yet established) |
| Current milestone | First genuine game-rendered frame |

## Architecture

The graphics compatibility layer translates Xbox graphics operations directly into Vulkan rather than relying on desktop Direct3D 12 and VKD3D-Proton as the primary graphics translation path. Wine remains part of the current Linux runtime environment.

```mermaid
flowchart TD
    GAME[Original Xbox Series x86-64 executable]
    WINE[Wine / Proton and Xbox compatibility runtime]
    GAME --> WINE
    WINE --> GFX[Custom D3D12.x runtime]
    WINE --> STORAGE[Storage and asynchronous runtime]
    GFX --> DXIL[DXIL frontend]
    GFX --> RDNA[RDNA2 ISA frontend]
    GFX --> RES[Memory, descriptors and command execution]
    DXIL --> SPV[SPIR-V]
    RDNA --> SPV
    SPV --> PIPE[Vulkan pipeline engine]
    RES --> PIPE
    PIPE --> VK[Custom Vulkan backend]
    VK --> HOST[Host Vulkan driver / GPU]
    VK --> PRESENT[Swapchain and presentation]
```

The diagram represents the intended architecture, not a fully implemented execution path. Some interfaces and integration points are still under development.

### Graphics runtime

The custom Vulkan backend provides an initial foundation for GPU memory ownership, shared allocation imports, checked address resolution, descriptor binding, command submission, synchronization, resource lifetime management, graphics pipelines and presentation.

Synthetic tests have demonstrated textured geometry, indexed and non-indexed draws, vertex and fragment execution, color and depth targets, blending, viewport and scissor state, and deterministic pixel verification.

### Shader recompilation

The shader system uses two complementary frontends:

- **DXIL → SPIR-V:** based on `dxil-spirv`, with project-specific extensions for observed Xbox shader intrinsics. A Windows-compatible DLL (`xshader.dll`) provides a versioned C ABI for integration into the runtime.
- **RDNA2 ISA → SPIR-V:** an experimental frontend with an instruction decoder, an independently implemented CPU interpreter, and a SPIR-V translator. Compute execution and initial wave64 emulation have been validated on NVIDIA hardware. Graphics-stage translation remains incomplete.

The CPU interpreter and independently computed expectations are used to validate translated GPU execution. Successful SPIR-V validation alone is not treated as proof of semantic correctness.

### Memory and storage

The project is developing a hybrid memory model to account for the differences between console unified memory and discrete PC GPU memory. Allocation ownership, address resolution, aliasing and GPU submission lifetimes are tested independently.

The DirectStorage compatibility layer has demonstrated synthetic file and memory queue execution as well as successful reads and zlib decompression of observed game data during initialization. Full world streaming, additional compression formats, and asynchronous runtime behavior are not yet established.

## Development status

### User-facing progress

| Milestone | Status |
| --- | --- |
| Executable initialization under Wine/Proton | Demonstrated |
| Game window creation | Demonstrated |
| Initial game data reads and decompression | Demonstrated |
| Synthetic textured graphics and presentation | Demonstrated |
| First genuine game-rendered frame | In progress |
| Intro sequence / loading screen | Not demonstrated |
| Main menu | Not demonstrated |
| Open world and gameplay | Not demonstrated |
| Stable gameplay and performance targets | Not measured |

### Technical evidence

| Metric | Reported result |
| --- | --- |
| DXIL compute pipeline translation during boot | 52/53 requests in 106 ms total |
| RDNA2 decoder comparison against LLVM | 202,010 decoded instructions matched in name and length within the tested set |
| RDNA2 compute execution | One original title kernel validated with synthetic linear images |
| Wave64 compute emulation | Tested on RTX 4060 |
| Graphics pipeline registrations during initialization | 9,955 observed; not evidence of successful execution |
| Synthetic graphics output | Deterministic pixel verification |
| Latest reported integration candidate | `4f2b148` |
| Configured integration tests | 69/69 passed, zero CTest skips |
| Core and synchronization validation | Passed for the configured suite |
| Strict GPU-assisted validation | Failed due to an unresolved teardown abort |
| External shader-corpus tests | Five unconfigured in the integration candidate |

These are reported engineering checkpoints from separate development and integration runs, not a performance benchmark or a claim of complete compatibility. The integration candidate has not been merged into the main development branch at the reported checkpoint.

## Roadmap

| Gate | Objective | Status |
| --- | --- | --- |
| G0 | Research foundation and reproducible tooling | Established |
| G1 | Executable and Xbox runtime initialization | Partial implementation demonstrated |
| G2 | Graphics device and command infrastructure | Partial implementation demonstrated |
| G3 | GPU memory, resource ownership and descriptors | Advanced; integration gaps remain |
| G4 | Shader recompilation and graphics pipeline architecture | Active development |
| G5 | First genuine game-rendered frame | Immediate target |
| G6 | Intro, loading screen and interactive menu | Planned |
| G7 | World streaming and gameplay | Planned |
| G8 | Rendering fidelity and stability | Planned |
| G9 | Performance parity at comparable visual quality | Planned |
| G10 | Competitive performance against other compatibility approaches | Planned |
| G11 | Enhanced PC experience and hardware-specific optimizations | Long-term research |

Gates may overlap. Completion is determined by reproducible evidence, not by the number of methods implemented or tests added.

## Current engineering priorities

- Complete RDNA2 vertex and fragment shader translation, including stage I/O, interpolation, sampling and export semantics.
- Validate graphics-stage wave64 behavior, quad operations, derivatives and helper invocations.
- Complete console-specific graphics and resource adapters and connect the compiler to the runtime.
- Validate original texture layouts, resource bindings and GPU-visible memory behavior.
- Resolve the GPU-assisted validation teardown failure and enable the remaining corpus tests with authorized inputs.
- Advance initialization toward a genuine rendered frame and subsequently validate real asset streaming, video, audio and gameplay.

## Performance and correctness

A direct Vulkan architecture provides control over resource management, pipeline compilation, scheduling and future optimizations. It does not inherently guarantee higher performance than an established Direct3D 12 or Vulkan compatibility implementation.

Once gameplay is available, comparisons should use equivalent hardware, scenes, resolution and visual quality. The project will evaluate FPS, frame-time consistency, RAM/VRAM usage, shader compilation stutter, rendering fidelity and stability. No gameplay FPS or performance superiority is claimed today.

## Building and testing

This is a developer-stage project, not an end-user game release. The development environment uses Linux, Wine/Proton, Vulkan, CMake/CTest, LLVM and MinGW-w64 tooling.

Build and test instructions will be published once the supported setup and dependency requirements are finalized. Some corpus-dependent tests require separately supplied, authorized inputs; proprietary game binaries and assets are not included.

The development process prioritizes reproducible builds, independent CPU/GPU comparisons, positive and negative controls, Vulkan validation, incremental commits and explicit reporting of failures and unsupported behavior.

## Contributing

Contributions that improve correctness, compatibility, diagnostics, tests, and maintainability are welcome when the repository is available for collaboration. Changes should include reproducible evidence where practical and preserve existing regression coverage.

Useful areas include Vulkan, shader compiler engineering, GPU memory management, asynchronous I/O, platform compatibility and test infrastructure. Please keep credentials, proprietary binaries, extracted shaders and game assets outside version control.

## Legal notice

FitGirl is an independent, unofficial compatibility research project. It is not affiliated with, endorsed by, or sponsored by Rockstar Games, Take-Two Interactive, Microsoft, or any other third-party project. Grand Theft Auto and Xbox are trademarks of their respective owners.

This project does not distribute the game, proprietary game assets, or extracted shader binaries. Any testing involving proprietary materials requires lawful access and applicable authorization. The project name is used here solely to identify this independent effort.
