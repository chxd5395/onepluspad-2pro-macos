# Adreno830

A830 (Gen8, chip id `0x44050001`) kernel GPU driver for UniXNU (XNU, iPadOS 17.7.11 / 21H461) on SM8750, first board the
OnePlus 13T (PKX110). Source-level: every power, SMMU, GMU, command-processor and ZAP step is in this repository; no
closed binary is patched. User space talks to it through `../gpu_abi.h`.

Design notes live in upstream Adreno830 (`ARCHITECTURE.md`, `IMPLEMENTATION_PLAN.md`, `PROGRESS.md`). Measured hardware facts win over every other source.

## Bring-up

The board (device repository, `package/PaganiGpuBoard.cpp`) fills `Adreno830Board` (`Adreno830Board.h`) from its
generated device-tree constants and the embedded gen80000 firmware, parses the `pagani-gpu-*` boot arguments
(`Adreno830ParseKnobs`) and calls `adreno830_start()` once, synchronously, from `native_legacy_display_late_probe()` when
`pagani-gpu=1`. The orchestrator (`Adreno830Start.cpp`, device object `g830`) runs the stages of ARCHITECTURE 3.4:

| Stage | Overlay | Work |
| --- | --- | --- |
| S0 | `INPUTS` | board and firmware pins, cmd-db snapshot, SMEM socinfo (SoC 618), speed-bin fuse, level table, vote tables, GMU image |
| S1 | `POWER` | optional AOSS QMP ACD message, host mx/cx votes, `Sm8750GpuPowerOn`, CX_AHB timeouts (`pagani-gpu-ahbto=1`), `CM3_SYSRESET` recorded |
| S2 | `SECCX` | SCM wait-queue interrupt, `GPU_INIT_REGS`, host CN0 and DDR votes, software fuses recorded |
| S3 | `SMMU` | survey, sACR/sGFSR, CB2/CB0 reset, 710/712, GMU context (CB2), GPU context (CB0, LPAC), aperture |
| S4 | `FWMEM` | CX timer seed (once per boot), GMU DDR blocks, SQE/AQE, ring/memptrs/pwrup |
| S5 | `GMU-HFI` | B1-B8 (at most 3 cold boots), HFI M1-M9, host DDR floor, OOB_GPU, GX confirmation, GMU counters |
| S6 | `CP` | Gen8 hw_init, microcode bases, ring, `CP_SQE_CNTL`, `CP_ME_INIT` |
| S7 | `ZAP` | PAS 13, `CP_SET_SECURE_MODE 0`, GMEM_PROTECT, pwrup list, HWCG, OOB_GPU cleared |
| S8 | `FENCE` | interrupt 332, fences, GMU AO timer, self-test (CP_MEM_WRITE, IRQ or polled fence, the coherence the mappings rely on: V4, V9a, V9b, V9c) |
| S9 | `METAL` | `GpuPublish`: the device starts and the service programs open appears |
| S10 | `DCVS` | power state machine, recovery and the DCVS service thread (`pagani-gpu-dcvs=0`: one fixed vote) |

A failure stops at its stage with step, reason code, IOReturn and register (no retry but the S5 cold boot, no publication);
`pagani-gpu-stop=N` stops after S_N. With `pagani-gpu-trace=1` (the default while the bring-up runs on hardware;
`A830Trace.h`, ARCHITECTURE 8.7) every register access and SMC of S0-S10, of the power operations that re-run a stage body
and of a recovery is written to BootProgress's ramoops log before it is made (`g<S>.<step> <block> w|r <phys> ...`, polls
and long sequential blocks counted), so after a hang and a manual reset the last access line names the register that hung
the bus; `=2` writes every access, `=0` turns it off, and nothing is written while the ramoops log is off. The status block `adreno830_status` (`Adreno830Status.h`, ARCHITECTURE 8) is written
by the stages and modules, laid out as overlay rows (BootProgress, text rows 10-13; `pagani-gpu-status=0..2`) and, after
S9, the registry property `Adreno830Status` of `NativeAdrenoGpuPublished`. After the bring-up the power state machine
(`A830PowerState`) and the recovery (`A830Recovery`) re-run the stage bodies through the operations the orchestrator binds.
The default power policy is P0 (no slumber, no IFPC); `pagani-gpu-slumber=1|2` (P1, full collapse or keeping CX),
`pagani-gpu-ifpc=1` (P2) and `pagani-gpu-ahbto=1` (CX_AHB timeout detection) switch the M13 single-variable cases on.
The board-wide `pagani-screenoff` (default 0) adds the screen rule with its bit 1: while the system keeps the display off
(PaganiPanel's `pagani_screen_state`) and the GPU has been quiet for 1 s, the GPU slumbers (CX kept; bit 3: the full
collapse); submissions wake it as always, the display coming back wakes it at once at the touch level, touches on the dark
display are ignored, and a failed entry or wake ends the rule for the boot (ARCHITECTURE 4.17). Its bits 0 and 2 belong to
the CPU governor and the panel.
Submissions hold the GPU awake through `A830PowerState::acquire/release`. The clock is `A830Governor.h`'s: what the work and the
frames the display waits for need, no more; `machdep.sm8750_gpu_busy` shows the time spent at each clock.

### Bring-up

The stages follow ARCHITECTURE (Linux/KGSL defaults): 332 is the one hard interrupt of S8, OOB_GPU is cleared at the end of S7,
and the GMU gets the whole fuse-selected level table. The DCVS ceiling is the table top unless ACD did not come up (then the
fastest level without an ACD value); Sm8750Thermal and the power profile lower it through the ceiling slots. The GPU sensors are
reported only (`adreno830_thermal_state()`). `pagani-gpu-irq=1` makes fence waits wake on 332; a refused attach or a fence
interrupt that never arrives falls back to polled fences for the boot, never an S8 failure (the RUN row then ends with `i0`).

`pagani-gpu-hwsched` is reserved for the GMU hardware scheduler, the proven fallback if the ring buffer fails after
CP_INIT on the 13T: only 0 exists in this build, and any other value stops S0 (step `0x49`, reason 24, `kIOReturnUnsupported`).

## Layout

- `../core/`: what programs see. `GpuDevice` (clients, handles, queues, events, recovery), `GpuScheduler` (which job goes on the ring
  next, what is done, what runs again after a hang), `GpuSpace` (addresses, page tables, TLB), `GpuMemory`, `GpuResidency` (when pages are the GPU's), `GpuUserClient` (IOKit).
- Generation-independent: `NativeAdrenoRing` (one ring), `Firmware`, `Sha256`, the SMMU contexts and the GMU's memory.
- Gen8: `A830Rings` (the four rings, whose turn it is and the switch between them), `A830Smmu`, `A830Gmu`, `A830GmuFirmware`, `A830Hfi`, `A830Votes`,
  `A830Cp`, `A830Zap`, `A830Irq`, `A830Fence`, `A830SelfTest`, `A830Dcvs`, `A830PowerState`, `A830Recovery`, `A830HwInit.h` (generated),
  `A830Regs.h`.
- Orchestration and diagnostics: `Adreno830Start`, `Adreno830Status`, `Adreno830Board.h`, `Adreno830Device.h`.
- SM8750 platform layer: `platform/sm8750/` (power, RPMh, SCM, SoC info, AOSS QMP, TSENS).

## Build and tests

- The kext: `tools/build` (`tools/build-support/drivers.py`, group `gpu`).
- Host tests: the repository's `tests/host-tests.toml` (the `gpu-*` entries, ASan/UBSan over the host doubles in `tests/`).
- Board inputs and the board glue are checked in the device repository (`scripts/test-gpu-inputs.py`).

Firmware (`gen80000_gmu.bin`, `_sqe.fw`, `_aqe.fw`, `_zap.mbn`) is never committed: the device build embeds the local copies
after checking their pinned lengths and SHA-256.

License: MIT.
