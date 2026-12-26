<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# TurnipMetal: design and implementation

[中文](METAL.md)

Everything macOS draws, and everything it computes on the GPU, goes through Metal. The tablet's GPU is a Qualcomm Adreno 830, for which Apple has no driver, so this project supplies that layer. Since 0.15.0 it is TurnipMetal, named after what it does: it implements Metal on Mesa's Turnip. Shaders are compiled from Metal's intermediate code straight to Adreno machine code, and the driver records draws and computations by calling Mesa's Turnip directly. The translation layer that used to sit in between is gone. Since 0.17.0 the same code also provides Metal 4, and PyTorch, MLX and llama.cpp run on the GPU.

This page explains why it is designed as it is, how it works, how it differs from the other approaches in the community, and what we measured. For where the code is and how it is built, see [Architecture: graphics](ARCHITECTURE.en.md#graphics) and [Building](BUILD.en.md).

## Results

### 0.15.0: the rewrite

The same tablet (OPD2413, macOS 27.3), the same scripts, default settings, each desktop scene twice:

| Measure | 0.14.1 | 0.15.0 | Change |
| --- | ---: | ---: | --- |
| Scrolling a web page | 84 frames/s | 115 frames/s | +37% |
| Scrolling, GPU cycles per frame | 8.2 M | 4.5 M | −45% |
| Dragging a window, GPU cycles per frame | 3.5 M | 2.4 M | −31% |
| 1080p60 video, GPU cycles per frame | 5.8 M | 4.5 M | −22% |
| MotionMark 1.3.1 (Safari) | 1,015 | 3,471 | 3.4× |
| Recording one compute dispatch | 12.3 µs | 1.6 µs | −87% |
| Submitting a job and waiting for it | 204 µs | 24 µs | −88% |
| An application's first use of the GPU | about 480 ms | 20 ms | −96% |
| Graphics code in user space | 53,864 lines | 12,451 lines | −77% |
| Changes to Mesa's Turnip | 55 patches, 6,688 lines | 19 patches, 1,654 lines | −75% |

Lines include blank lines and comments. The 0.14.1 column includes metal2vulkan, the translator it depended on; neither column includes Mesa or LLVM.

### 0.17.0: compute and Metal 4

The same tablet, macOS 27.3.1:

| Measure | 0.16.0 | 0.17.0 | Change |
| --- | ---: | ---: | --- |
| Qwen3 0.6B in 4 bits with MLX | its shaders do not compile | 75 tokens/s | |
| 2048×2048 matrix product in single precision with MLX | its shaders do not compile | 286 GFLOPS | |
| How long a job of 0.16 ms waits while another program computes without a break (median) | 2.0 s | 4.4 ms | −99.8% |
| Functions of the system's shaders that compile (27,578 in all) | 24,749 | 26,522 | +1,773 |

## How it came about

From 0.6 to 0.14, graphics were translated:

```text
application → Metal front end (Objective-C++) → Rust bridge → metal2vulkan → Vulkan → Turnip → GPU
```

That route brought up the desktop first, and at the time it was the quickest one that worked. But as we kept repairing it, the same kinds of problem came back:

- **Too many layers.** One draw call passed four of them. While recording 256 draws, an application spent 26–28% of its CPU time in metal2vulkan, and only about 4% in Turnip itself ([#474](https://github.com/yzddmr6/onepluspad-2pro-macos/issues/474)).
- **Several records of the same fact.** Whether a piece of memory was still in use was recorded separately by the front end, the bridge, the runtime and the kernel. When they disagreed, the mild outcome was an old picture on screen (occasional garbling); the severe ones were memory that only grew, or a window server that crashed and put the user back at the login window.
- **Rewriting what the system already has.** Metal.framework has the command buffer's state machine, function libraries, reflection and a shader cache. The translation layer had its own of each, and applications waited for graphics to initialize at every launch.
- **Gaps that said nothing.** Methods without an implementation returned empty values while queries still answered "supported": something was missing on screen and the log had no trace of it.

None of these is a fault in one function; they come from the structure. So instead of adding more patches, 0.15.0 first measured where the limits were, one by one, and then rewrote the driver with a new structure.

## Design principles

1. **One owner for each fact.** Only the kernel decides when memory can be reclaimed; only one header defines the state that affects machine code; there is one table of what the device supports.
2. **Do not write what the system or upstream has.** State machines, reflection and caching belong to Metal.framework, shader parsing to LLVM, and the details of Adreno hardware to Mesa. This project writes only the layer missing between them.
3. **Refuse what cannot be done.** A query for an unsupported feature answers no; if the feature is reached all the same, that command buffer ends with an error naming the method. There is no silent downgrade and no empty implementation.
4. **One path.** No runtime switches in user space, and no branches by model or application name. The one exception is the compositor, WindowServer: its picture goes straight to the display controller, so it uses compressed frames and no extended-range formats, and every other process the reverse. A given symptom can only come from one piece of code.
5. **Data first, then the decision.** What each trade-off rests on is given below where it applies.

## Structure

```mermaid
flowchart TB
    subgraph app["Application process / WindowServer"]
        framework["Metal.framework (system)<br/>state machines, libraries, reflection, shader cache"]
        driver["Driver<br/>Metal's rules: resources, encoders, barriers"]
        backend["Back end<br/>Adreno's rules: Mesa's Turnip as a library"]
        framework --> driver
        driver -- "adreno.h" --> backend
    end
    subgraph service["The system's Metal compiler service"]
        compiler["Compiler plug-in<br/>AIR → NIR → Adreno machine code"]
    end
    subgraph kernel["XNU kernel"]
        gpu["GPU driver<br/>who owns memory, what is done, who runs first"]
    end
    framework -- "shaders not in the cache" --> compiler
    compiler -- "machine code, shader_abi.h" --> driver
    backend -- "gpu_abi.h" --> gpu
    gpu --> hw["Adreno 830"]
```

| Module | Responsible only for | Does not know | Size |
| --- | --- | --- | ---: |
| Driver `userland/metal/driver/` | Metal's semantics: resources, encoders, read and write conflicts | registers, kernel calls, shader intermediate code | about 9,400 lines, about 1,100 of them for Metal 4 |
| Back end `userland/metal/backend/` | turning what is to be drawn into Adreno commands | Metal's objects | about 1,800 lines |
| Compiler `userland/metal/compiler/` | translating shaders | devices, processes, caches | about 4,200 lines |
| Kernel `drivers/soc/gpu/` | Memory, timelines, order, power and frequency | Shaders, render passes | Memory, timelines and order (`Sm8750Gpu/core/`) about 2,900 lines; the rest is the hardware layer |

Only three headers lie between the modules, about 520 lines together. Whoever changes a module has one or two headers beside it to read, and no other outside contract.

## Key designs

### Inheriting the system's base classes

Metal.framework has a set of base classes for GPU drivers (`_MTLDevice`, `_MTLCommandBuffer`, `_MTLRenderPipelineState` and others), from which Apple's own drivers inherit too. With them, the system handles a command buffer's states, completion callbacks, labels, function libraries and function constants. Of the protocols' 1,500 or so methods the driver implements about 680 itself, about 140 of them for Metal 4.

The host test `tests/metal/driver_contract.py` checks the built driver one by one against the system's protocols: each required method is either implemented or registered as refused; an optional one may also be left unanswered on purpose, but then has to be listed in the test's `UNANSWERED`. None may be missing, and the argument types have to agree.

### The compiler lives in the system's compiler service

When an application creates a pipeline, Metal.framework first looks in the system's shader cache. Only when the shader is not there does the system's compiler service load this project's compiler plug-in. As a result:

- the system does the specialization of function constants, linking, reflection, the cache on disk and the sandbox;
- a compiler error affects that one compilation and does not take the application with it;
- there is no compiler in the application's process, so the driver itself is less than half the size and has nothing of it to initialize at launch.

In the plug-in, upstream LLVM reads Metal's intermediate code, AIR, whose function constants the system has already specialized; a layer of about four thousand lines translates it to Mesa's NIR; and Mesa's ir3 compiler generates machine code. Parsing, optimization, the reconstruction of control flow and register allocation are all mature upstream code.

The compiler's identity is the digest of the built plug-in and `shader_abi.h`, and is part of the cache's identity. When the source, Mesa, its patches or LLVM change, the plug-in changes with them and old machine code is no longer found. There is no version number to maintain by hand, and no way to use the wrong code.

### Turnip as a library, not as a Vulkan driver

Turnip is Mesa's open source driver for Adreno. Tiled rendering, framebuffer compression, low-resolution depth culling and the known hardware errata of the A8xx are all in it and maintained upstream. This project links it in statically, and the driver calls its functions directly to create resources and record commands.

These functions are Turnip's Vulkan interface, so names such as `vkCmdDraw` appear in the source. What went away is the translation layer in front of it:

- shaders do not pass through SPIR-V; what Turnip receives is machine code already;
- shaders find their resources by the convention in `shader_abi.h`, so no descriptor sets are updated for each draw;
- there is no Vulkan loader and no validation layer, and memory, synchronization and submission use this project's kernel interface.

Before deciding whether to write the command stream ourselves as well, we worked out what it would bring. A frame of the desktop has about 26 render passes and 67 draws; with the published cost of each in both implementations, our own would save at most about another 0.07 ms of CPU and less than 0.14 ms of GPU per frame, and would cost close to thirty thousand lines that have to follow every hardware detail by themselves. The gain is not worth it, so we did not.

### Barriers only where they are needed

Metal lets applications leave out barriers and has the driver guarantee order. `Hazards.h` (about 200 lines) is the only place in the repository that decides when the GPU has to wait for itself. It records which memory each scope reads and writes, adds a barrier only where two really conflict, waits only for the hardware units that conflict, and never waits twice for the same thing.

### Two Metal interfaces, one recording layer

Shaders and the rules of drawing are the same in Metal 4. Four things are not: resources are given by GPU address, the application states the order, command buffers can be used again, and a compiler object makes pipelines. So Metal 4 is not a second driver here but a second way into the same recording layer:

```text
encoders and queue of Metal 3 ─┐
                               ├→ Draws · Dispatches · Transfers → Recording → Submissions → back end
encoders and queue of Metal 4 ─┘
```

- The recording layer is five C++ classes. `Draws`, `Dispatches` and `Transfers` record drawing, compute and copies as commands; a `Recording` holds the commands, waits and signals of one command buffer; `Submissions` submits them in order and tells when they are done. None of them knows which interface it is called from: the encoders of both only pass calls on;
- commands take all memory by GPU address, which is how Metal 4 names it. An argument table is read when a draw needs it, so what an application changes between two draws takes effect;
- the application's barriers and fences are carried out by the same `Hazards.h`, and wait only for the hardware units concerned;
- a render pass recorded in parts (suspend and resume) runs as one pass, so what is in tile memory need not be written out and read back;
- if anything in a commit could not be recorded, none of that commit runs, and the feedback gives the application the error.

### Draws that the GPU writes

A shader may write the commands of an indirect command buffer, and the same pass may then execute them. A command is therefore stored as the hardware packets of one draw. The CPU and shaders write them by the one definition in `shader_abi.h`, and the GPU jumps to them and runs them; nothing translates in between. That makes the buffer ordinary memory: copies, resets and conflicts follow the rules that exist already. Safari's WebGPU uses it for render bundles.

### Compute: right, then fast

- **8×8 matrices.** The matrix products of MLX, PyTorch and Metal Performance Shaders rest on `simdgroup_float8x8`. Each of a simdgroup's 32 threads holds two of the elements, and a product uses the GPU's instruction for exchange between threads, without going through memory. Which thread holds what is not free to choose: the shaders of these frameworks work out row and column from the thread's number, and another layout gives wrong products;
- **Unrolled loops.** Metal's front end leaves loops marked for the driver to unroll. Once they are, temporary arrays fit in registers. The compiler builds such functions twice and keeps the one that uses less memory;
- **Precise maths.** Outside fast math, Metal says how many units in the last place each function may be off, and the hardware's own instructions miss that. Division, `sqrt`, `sin`, `exp`, `pow` and others correct the hardware's result, and all of them meet it. Fast math and half precision still use the hardware's instructions.

### Several programs share the GPU

The GPU has four hardware queues. The desktop's compositor has the first and always goes ahead. Each of the other three holds the jobs of one program, and the GPU goes to the program that has used the least time, never more than 4 ms ahead. A program that has just got work interrupts a running computation at once, and that one later continues where it stopped. So the desktop and other applications stay smooth while a model trains in the background, and when the desktop is busy all the time, other programs still have a guaranteed share.

### Memory and order belong to the kernel

The kernel's interface has twelve methods and three kinds of object: memory, timelines and queues. Two of the methods are for OpenGL's windows only.

- A process may free memory at any time; the kernel reclaims it once the GPU is done with it. User space has no deferred freeing and no cache keyed by address, so the structure leaves no room for stale pictures and leaked memory;
- a submission names the IOSurfaces it uses and whether it reads or writes them. The kernel runs a reader after the writer, across processes too, and the display driver waits for a picture to be finished by the same rule;
- when a job is done, the kernel writes the progress to a page of memory; each process has a page of its own, mapped read-only. A waiting thread sees it directly, without a system call;
- when a program hangs the GPU, only the unfinished jobs of that queue are skipped. The GPU is back in about 7 ms, and other applications and the program's other queues go on. A computation may take as long as it likes: every second the kernel asks it to make room for others for a moment, and only a job that has not done so within five seconds counts as hung. A program that hangs the GPU three times, each within a minute of the last, gets no more of it; the compositor is exempt.

### How a picture reaches the screen

The compositor writes its picture in Qualcomm's bandwidth compression format (UBWC), and the display controller reads that format directly, with no decompression or copy in between. Of the extended-range formats that HDR and wide-gamut layers use, those with no direct counterpart on Adreno are drawn by the driver in a private half-precision copy and written back.

### OpenGL and OpenCL

On Macs with Apple silicon, macOS's OpenGL and OpenCL are applications of Metal: the system's renderer turns their calls into Metal, and their shaders become the same AIR. TurnipMetal adds only what they use and Metal has no public word for: logic operations on colours, sample masks, which way a point's coordinates go, the width of lines, and the images of windows. The driver connects OpenGL's vertex and fragment functions by the names of their variables.

The kernel brings the two sides of a window together. The window server's library, in the application's process, says how big the window is; the driver leaves the image it drew under that window; and when the application flushes, the library takes the image to show it. Several OpenGL contexts may draw in one window, and all draw in the same image.

### A smooth desktop, and sparing with power

- Whether a render pass uses tile memory or writes to memory directly is decided by Turnip from the memory traffic it estimates for each kind of pass, corrected by the number of samples earlier runs really drew; a multisampled attachment that is not stored always uses tile memory;
- the GPU's clock follows the time each frame really takes. The first frame of an animation starts at a clock that is high enough, and content with a fixed frame rate, such as video, may use its whole refresh interval instead of raising the clock;
- the display, the CPU and the GPU each say how much memory bandwidth they need, and it drops to a low level when nobody does.

## Compared with other approaches

There are roughly three ways in the community to give macOS the use of an Adreno GPU:

| | Translation | Own command stream | This project |
| --- | --- | --- | --- |
| Examples | this project 0.6–0.14, [UniXNU/AdrenoMetal](https://github.com/UniXNU/AdrenoMetal) | [UniXNU/NativeMetal](https://github.com/UniXNU/NativeMetal) and its Adreno 830 ports | since 0.15.0 |
| Shaders | AIR → SPIR-V → NIR | AIR → NIR, with its own parser and optimizer | AIR → NIR, parsed by upstream LLVM |
| Where they are compiled | the application's process | the application's process | the system's compiler service |
| Recording | calls into Turnip through a translation layer and a Rust bridge | its own planning layer and PM4 emitter | the driver calls Turnip directly |
| Command buffers, reflection, cache | its own | its own | the system's |
| Runtime switches | 38 | about 330 | none |
| Code in user space | about 54,000 lines | about 179,000 lines | about 14,000 lines |

Snapintosh's [SnapMetal](https://github.com/Snapintosh/SnapMetal) lies between the last two: the way it reads shaders and inherits the system's base classes is closest to this project's, while it writes its own command stream and its kernel part uses Apple's IOGPU framework. It targets the Adreno X2-90 and was not measured on this tablet.

On December 22, 2026 we measured an Adreno 830 port of NativeMetal ([#93](https://github.com/UniXNU/NativeMetal/pull/93), commit `2b40615`, default settings) on the same tablet and the same kernel, with the same scripts:

| Measure | Translation (0.14.1) | Own command stream | This project (0.15.0) |
| --- | ---: | ---: | ---: |
| Dragging a window | 108–110 frames/s | 111–112 frames/s | 112 frames/s |
| Scrolling a web page | 80–91 frames/s | 67–73 frames/s | 115 frames/s |
| 1080p60 video | 60 frames/s | 53 frames/s, with drops | 60 frames/s |
| Recording one compute dispatch | 12.3 µs | 2.2 µs | 1.6 µs |
| Submitting a job and waiting for it | 204 µs | 67 µs | 24 µs |

That project is developing quickly, and these numbers stand only for that commit. It showed that the native route works on Adreno, and which optimizations matter. We did not merge it, for engineering reasons:

- **A second hardware layer.** It replaces Turnip with its own emitter, tile memory management, compression and depth culling. Every hardware erratum has to be discovered again, and upstream's improvements do not carry over. By the estimate above, on a desktop this layer brings nothing one could notice.
- **Size.** With about 180,000 lines and more than three hundred switches, one symptom can come from many combinations. For a project that has to be maintained for years and wants contributors, it matters more that one person can read all of it.
- **The problem was structure, not speed.** Garbled pictures, growing memory and the return to the login window came from keeping the same fact in several places. A faster front end does not solve that; ownership had to move into the kernel.

Each route has its strengths. An own command stream uses less CPU when recording very many small draws, which favours games with thousands of them; translation can use existing Vulkan tools and suits supporting a new GPU quickly.

## Verification

- **Conformance**: 236 cases run on the tablet and cover resources, blending, multisampling, tessellation, indirect commands, argument buffers, events, Metal 4 and recovery from faults. Their results are compared with references computed independently from the specification, in `tests/metal/conformance/`;
- **Shaders**: of the 27,578 vertex, fragment and compute functions in the 186 shader libraries on the system volume of macOS 27.3, 26,522 compile (96.2%); without those for ray tracing it is 98.3%. Every function that is refused says why;
- **Compute frameworks**: MLX's own tests, one by one; 17 operations and a training run of PyTorch, with the same results as on the CPU;
- **The system's compute libraries**: about 480 operations of MPSGraph, Metal Performance Shaders, Core Image, Vision and Core ML, each compared with a reference on the CPU and with the previous version;
- **Host tests**: conflicts, the return of memory, the command streams the back end records and the kernel's scheduling each have tests that need no tablet; `tools/pr-check` runs them when a file they cover changes;
- **The desktop**: scrolling, dragging, Mission Control, video playback, sleep and wake, and ten rounds of long running, checked for frame rates, memory growth, GPU errors and crash reports.

## Not supported

- Ray tracing, mesh shaders, tile shaders, sparse resources, function pointers, dynamic libraries, rasterization rate maps, vertex amplification and GPU counter sampling, and the tensors and texture view pools of Metal 4. The queries for them answer no, and applications and the system's own components take other paths;
- imageblocks beyond programmable blending, raster order groups outside the framebuffer, and tessellation whose arguments the GPU writes;
- an `fma()` that rounds once: this GPU rounds a multiplication and its addition separately, also in `a * b + c` of halves, so the last place may differ from an Apple GPU's;
- draws in an indirect command buffer that are tessellated or set a stride, and compute commands that a shader writes.

The GPU families reported are Apple 1–3, Mac 1–2, Common 1–3 and Metal 4.

## Sources and thanks

TurnipMetal is not a port of an existing project, is a separate code base from [UniXNU/NativeMetal](https://github.com/UniXNU/NativeMetal), and is not an official part of Mesa. Its code in user space was written anew for the structure above, and compared passage by passage with the public Metal drivers of the community about 1% is the same, all of it method declarations and forwarding that Metal's interface dictates. But every part of it stands on the work of others:

| Part | Code used directly | Approaches learned from others |
| --- | --- | --- |
| Back end | Turnip in [Mesa](https://mesa3d.org/); three patches take changes by [Leo Zhang](https://github.com/lenzhang/UniXNU-xiaomipad8pro), [HuJK](https://github.com/Droid-VM/UniXNU) and [Thxsry](https://github.com/Thxsry/unixnu-elden) | Drawing in order only for shaders that really read the attachments: the Adreno 830 ports of NativeMetal |
| Compiler | The bitcode reader of [LLVM](https://llvm.org/); NIR and ir3 in Mesa | Reading AIR with LLVM and generating NIR directly, refusing what cannot be reproduced exactly, and a versioned binding convention: Snapintosh's [air2ir3](https://github.com/Snapintosh/air2ir3); compiling outside the application's process: Leo Zhang |
| Driver | | Inheriting the system's base classes: Snapintosh's [SnapMetal](https://github.com/Snapintosh/SnapMetal) |
| Kernel | Power-up, firmware and command ring of the GPU: Shad0w23333's [Adreno830](https://github.com/Shad0w23333/Adreno830) and [UniXNU-Pagani_SM8750](https://github.com/Shad0w23333/UniXNU-Pagani_SM8750); page tables and command packets: UniXNU's [ArmSmmu4K](https://github.com/UniXNU/ArmSmmu4K) and [AdrenoPM4](https://github.com/UniXNU/AdrenoPM4); the accelerator object: [macOS-DroidVM](https://github.com/Droid-VM/macOS-DroidVM) | An interface of one small table: Asahi and NVK in Mesa |

Thanks also to:

- the contributors of freedreno: without their long work on Adreno this driver would not exist;
- the authors of [metal2vulkan](https://github.com/steelbrain/metal2vulkan) and [UniXNU/AdrenoMetal](https://github.com/UniXNU/AdrenoMetal), on which the graphics of 0.6 to 0.14 were built;
- the authors of [UniXNU/NativeMetal](https://github.com/UniXNU/NativeMetal), and @deanu, @BapiGso, @stmtc233 and @Pidbid for the Adreno 830 ports and measurements they published.

The commits the code comes from and their licences are in [NOTICE](../NOTICE) and in the patches of `userland/metal/mesa/`.
