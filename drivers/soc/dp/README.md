<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->

SM8750 经 USB-C 的 DisplayPort：在管这个口的 Sm8750UsbHost 的线程上运行（`Sm8750UsbcPort.h`），管 QMP PHY 的显示那一半、AUX、EDID、链路训练和视频流；PHY 的公共部分和 USB 3 那一半归 Sm8750UsbHost（`ComboPhy.h`）。`DpOutput.h` 排步骤，`DpSource.h` 写寄存器；扫描输出由 Sm8750Dpu 做（`Sm8750DpuOutput.h`），NativeGopDisplay 把显示器交给 macOS（`Sm8750DpClient.h`）。

引导参数 `sm8750-dp`：0 不工作；1 按插拔工作（默认）；2 不接显示器，在开路的链路上输出一台测试用的显示器，有 4K60 和 1440p60 两个模式，写 `machdep.sm8750_dp_test_plug` 模拟拔（0）插（1）。

声音：EDID 说显示器能出声时，同一个线程按音频驱动的要求开、关链路上的声音（`Sm8750DpSoundClient`），固定 48 kHz 双声道。链路要停时（换模式、重新训练、休眠、拔出）先等音频驱动停下，再停链路；流回来后由音频驱动重新要求。测试用的显示器也报有声音。服务属性 `sm8750-dp-sound` 是当前状态，出声时附寄存器读回。
