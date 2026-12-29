<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# TurnipMetal

[中文](METAL.md)

Everything macOS draws, and GPU compute, goes through Metal. The tablet's GPU is Qualcomm's Adreno 830, and its Metal driver is this project's own [TurnipMetal](https://github.com/yzddmr6/TurnipMetal), which now has its own repository. Its design, implementation and measured results are in [Architecture](https://github.com/yzddmr6/TurnipMetal/blob/main/docs/ARCHITECTURE.en.md) there. This repository has the hardware driver of the Adreno 830 (`drivers/soc/gpu/`) and builds TurnipMetal as `pins/turnipmetal.lock.toml` pins it; see [Architecture: Graphics](ARCHITECTURE.en.md#graphics) and [Building: Graphics userland](BUILD.en.md#graphics-userland).
