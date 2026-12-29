# Sm8750Dpu

piano's display processor for native macOS 27: the SM8750 MDSS / DPU 12.0 that scans the boot framebuffer out to the NT36532 panel
through two bonded DSI 6G controllers. **Level 1**: a read-only survey of what the boot stages left driving the panel, so that the
zero-copy flips (B1b) and Night Light (B1d) start from measured facts. **Level 2 (B1b)**: the zero-copy
flips, a ladder of four steps (`sm8750-dpu-flip=1..4`), the last of which serves NativeGopDisplay (`native-gop-display-flip=1`).

- `sm8750-dpu=1`: the display clocks first (nothing of MDSS is loaded unless GCC's display AHB, the MDSS GDSC, its AHB and the MDP
  clock are on), then every pipe, CTL, layer mixer, DSPP (PCC/GC), MERGE_3D, DSC encoder, INTF, both DSI controllers and both DSI
  PHYs (a PLL only while the boot left it powered); the panel ID pin; the apps SMMU's entries and bank for the DPU's streams 0x800-0x803; the refresh measured from INTF1/INTF2's frame counters
  read twice; the path and what a zero-copy flip would write. Every MMIO access is a load; no store at all. NativeGopDisplay is not
  touched. `sm8750-dpu-ahb-vote=1|2` (`DpuAhbVote.h`) adds the one register level 1 may write, GCC_DISP_AHB_CBCR, before the survey,
  under Sm8750Gpu's GCC vote lock: 1 its enable if clear and the gate's GCC check by Linux's rule (enabled and hardware-gated counts
  as on, as the tablet reads it), 2 also hardware gating off (forced on, CLK_OFF must clear); undone after the survey unless a later
  stage reads MDSS.
- `sm8750-dpu=2`: level 1, then B1b on the same thread: the pipes the survey found on the boot framebuffer re-pointed by their
  source address and stride with one CTL flush, latched at the next frame (the vsync interrupt, SPI 83, enabled only around a flush);
  step 1 re-flushes their own addresses, step 2 shifts the boot framebuffer by 64 rows for 2 s, step 3 reprograms the DPU stream's own
  SMMU bank in place (identity blocks for 2-4 GiB plus four 32 MiB windows below 2 GiB, never moving the stream) and shows a test
  pattern through a window, step 4 maps each IOSurface NativeGopDisplay hands over into a window and flips to it. A missed latch
  refuses that frame (NativeGopDisplay copies it); an underrun or an SMMU fault is told and counted (`sm8750-dpu-underruns`,
  `sm8750-dpu-smmu-faults`) and the frame stays. Only a failed step of the ladder leaves flips off for the boot.
- Writing slices, each inert without its own argument (and all on top of `sm8750-dpu` >= 1): `sm8750-dpu-pcc=1|2` (B1d: Night
  Light in the DSPPs' PCC from macOS's colour matrices), `sm8750-dpu-panel=1` (B1e: the panel's light sleep with display sleep over the
  DSI command FIFO, the timing engines stopped slave first). One thread, its own page maps and a store guard that cannot reach TLMM.
- `sm8750-dpu-cold=0|1|2|3` (`DpuCold.h`, default 3): a system sleep with the internal display off powers the display off after the
  timing engines stop, the way Linux does: 1 the panel (display-off, sleep-in, reset, LCD bias, vddio), 2 also both DSI hosts' link
  clocks, the DSI PLL and both PHYs, 3 also MDSS (VBIF halted, its clocks, the GDSC, the DISPCC PLLs) with MMCX's sleep vote at 0. At
  wake MMCX is voted back and confirmed, then the display is rebuilt from the words read at sleep entry (the boot's link, PHY, PLL
  and clock words, the DPU's configuration) and the panel re-initialised with the board's on-commands. A power-off step that fails
  puts back what it took down (the panel keeps its power); a failed rebuild leaves the display dark without touching unpowered
  blocks; either turns the cold path off for the boot. 0 keeps the panel powered through the sleep (only the timing engines stop).
  `sysctl machdep.sm8750_dpu_cold=N` sets the depth of the next sleeps, from 0 up to the boot's value, so one boot can compare
  depths. Lines: `cold #N: off to depth ...`, `cold #N: on from depth ...`.

Design, hardware facts, the staged plan, the boot arguments and the test plan with the expected lines: `docs/drivers/dpu.md` in
UniXNU-xiaomipad8pro, where this driver comes from (revision 2438556, see `NOTICE`):
<https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/2438556c77c90c22c7b76e57eb8b40c44b35f1af/docs/drivers/dpu.md>. It was
written for the Xiaomi Pad 8 Pro; the comments that cite `docs/drivers/dpu.md` mean that document. The cold path (`sm8750-dpu-cold`)
is described above and in `DpuCold.h`.

| File | What |
|---|---|
| `Sm8750Dpu.cpp` | the IOService on IOPlatformExpertDevice; the survey thread, its log lines and the `sm8750-dpu-survey` property; level 2 hands over to `DpuFlip.cpp` and forwards `callPlatformFunction` |
| `DpuSurvey.h` | portable: what level 1 reads (no store in the file), the clock gate, the decoders, the path and route verdicts, the walk |
| `DpuAhbVote.h` | portable: `sm8750-dpu-ahb-vote`, the GCC display AHB branch's enable / hardware gating under the GCC vote lock, and its undo |
| `DpuHw.h` | the facts, each with its source, including the blocks level 1 does not read |
| `DpuSmmu.h` | portable (B1b): the DPU's SMMU bank in place: geometry and plan (stage 1 or 2 from the bank), the table and windows, the enable and its exact undo, the TLB sync, the window slots |
| `DpuFlip.h` | portable (B1b): the flip path from the survey, program and latch, the ladder steps and their revert, the `Sm8750DpuFlip` service, the rate-limited log |
| `DpuFlip.cpp`, `DpuFlipKernel.h` | B1b's kernel side: MMIO and SMMU pages, SPI 83, table and surface memory, cache cleans, the test pattern, the watch, the boot arguments |
| `Sm8750DpuFlipClient.h` | the `Sm8750DpuFlip` request NativeGopDisplay sends (header only, no link dependency) |
| `tests/dpu_host.cpp` | host tests of level 1 against register models (the gate, what is and is never loaded, decoders, verdicts, SMMU, walk) |
| `tests/dpu_flip_host.cpp` | host tests of B1b against DPU/MDSS/SMMU/RAM models (`dpu_flip_host N` prints step N's lines) |
| `DpuSlices.h` | portable: what B1d/B1e share: the Io, the store guard, the live path, frame edges, line windows, latches, the rate |
| `DpuCommand.h` | portable: who sends a command-mode panel's frames and when: autorefresh, CTL_START, the frame-done wait and the way back to autorefresh |
| `DpuCommandPanel.h` | portable: such a panel's identity, refresh rate, brightness, off and on over DCS, between two frames |
| `DpuBacklight.cpp` | the board's backlight service for a panel whose brightness is a DCS command |
| `DpuPcc.h`, `DpuPanel.h` | portable: B1d's conversion and stores, B1e's DCS FIFO packets and sleep/wake |
| `DpuUcsc.h`, `DpuNightShift.h` | portable: True Tone's and Night Shift's matrix in linear light in the UCSC of the panel's pipes, the brightness correction in the PCC |
| `DpuSlices.cpp` | the slices in the kernel: arguments, the worker thread, page maps, the platform functions NativeGopDisplay calls; the sleep actions and the cold path's maps, RPMh votes and log lines |
| `DpuCold.h` | portable: the cold path's capture, power-off and rebuild by depth, its store list (host tests: `../tests/cold-path.cpp`) |
| `tests/dpu_command_host.cpp` | host tests of the command-mode panel against a model of its link (autorefresh, TE, START, transfer time, done interrupt) |
| `tests/dpu_model.h`, `tests/dpu_{pcc,panel}_host.cpp` | a timed register model and the slices' host tests |

Build: `tooling/k27/build-native-sm8750-dpu.sh` (all host tests, the objects, the import check). Sm8750Dpu is in
`configs/k27-native-kexts.txt` and inert without `sm8750-dpu`. Sources and licences: `UPSTREAM`, `LICENSE` (BSD-2-Clause-Patent).
