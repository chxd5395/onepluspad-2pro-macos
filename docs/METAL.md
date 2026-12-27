<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# TurnipMetal

[English](METAL.en.md)

macOS 的画面和 GPU 计算都经过 Metal，平板的 GPU 是高通 Adreno 830，它的 Metal 驱动是本项目自研的 [TurnipMetal](https://github.com/yzddmr6/TurnipMetal)，现在有自己的仓库。设计、实现和实测结果见那边的[架构](https://github.com/yzddmr6/TurnipMetal/blob/main/docs/ARCHITECTURE.zh-CN.md)。本仓提供 Adreno 830 的硬件驱动（`drivers/soc/gpu/`），构建时按 `pins/turnipmetal.lock.toml` 取得 TurnipMetal，见[架构：图形](ARCHITECTURE.md#图形)和[构建：图形用户态](BUILD.md#图形用户态)。
