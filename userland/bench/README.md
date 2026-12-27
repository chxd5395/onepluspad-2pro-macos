<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[English](README.en.md)

`erhai-bench cpu 5 8` 先跑单线程、再跑八线程，输出整数依赖链的百万次迭代/秒，数值越大越好。这是微基准，不是综合 CPU 得分。线程统一起跑，打印 checksum 防止编译器删除工作。

在项目钉住的构建容器内运行 `python3 userland/bench/build.py OUTPUT`；设置 `MACOS_SDK`、`LD`（`/opt/apple-toolchain/bin/aarch64-apple-darwin-ld`）、`SIGNER`（`/usr/local/bin/rcodesign`）。Linux 目标需要 aarch64 glibc 头文件和链接库，Clang 从 `/usr` 的交叉 GCC 工具链读取。输出 macOS arm64e、Linux aarch64 及 `cdhash.txt`，后者每个 macOS 二进制一行：SHA-256 CodeDirectory 的 20 字节摘要和文件名；把这些摘要交给现有 `trust_bundle`，与原信任清单合并。两平台均用 Clang 21、`-O2`。Ubuntu 本机也可 `gcc -O2 -pthread erhai-bench.c -o erhai-bench`，但 GCC 与 Clang 结果不应混为同编译器对比。

`erhai-bench freq` 读取 Sm8750Thermal 的 SCMI 读回档位或 Linux cpufreq sysfs。这些是固件报告的档位，不是周期计数器测出的瞬时频率。

Sm8750Thermal 的 `kern.erhai_cpu.mode`：0 恢复启动档，1 固定档，2 负载 governor（默认）。`fixed0_khz`、`fixed1_khz` 选择固定频率；`cap0_khz`、`cap1_khz` 限上限。0 表示固件最高档；非零向下取可用档位，低于最低档时取最低档。所有模式保留温度保护。打开 macOS 低电量模式（系统设置 → 电池，或控制中心）时，两簇另外限在 2.4 GHz，向下取各自档位（Perf 2.4 GHz、Prime 2.2464 GHz），GPU 限在 342 MHz；与 `cap0_khz`、`cap1_khz` 取较低者。`ioreg -r -n Sm8750Thermal -l` 可读回 `low-power-mode` 和生效的上限（`cpu<d>-cap-khz`，0 表示没有）。配置下一次采样生效，通常 100 ms，若固件要求更长间隔则遵守固件值。

默认 governor 按每簇的 CPU 需求调频。需求取两者中较大的一个：每核 100 ms 窗口的忙碌率，以及跟随线程的利用率。后者来自调度器的上下文切换回调，按 32 ms 半衰期衰减，做法同 Linux PELT；线程换核时利用率跟着走，所以在几个核之间迁移的单线程不会被误判为不忙。目标利用率 80%，达到 90% 时直接请求固件最高档，空闲时取最低档；没有按电源限频、持续档上限或延迟降档。100 ms 和负载阈值是可调整的软件策略，不是硬件额定值。最高档来自本机 SCMI 表；固件仍可施加硬件保护。`ioreg -r -n Sm8750Thermal -l` 可读回每档停留时间（`cpu<d>-residency-ms`）、每核忙碌格数（`cpu-busy-ticks`）和跟随线程抬高档位的次数（`cpu<d>-task-raised-samples`）。

`erhai-bench frames 10` 在 macOS 读取 NativeGopDisplay 的 `frames-shown` 增量，需显示驱动导出该累计属性；没有属性时明确失败。它对应真正提交到显示硬件的新内容：DPU 目标在 vsync 锁存成功，或全部复制线程完成向面板缓冲的写入；切回面板缓冲时还须确认目标锁存。重复刷新、未锁存的原目标重显、未完成任务及失败复制不计数；成功重试只计一次。它不是完整面板扫描结束的计数，不能用 vblank 数代替。在 Linux 输出 DRM trace 命令；root 下可直接运行 `erhai-bench drmframes 10`，用 `trace_clock=mono` 采集 `drm:drm_vblank_event_delivered` 事件，输出与 macOS `trace capture` 同结构的帧间隔 p50/p95/p99 与长帧占比。

扩展子命令（两端同一源码、同一编译器）：

- `erhai-bench wakeup [s=10] [interval_us=1000] [stress=0]`：cyclictest 式周期性绝对时间唤醒延迟（macOS `mach_wait_until`，Linux `clock_nanosleep(TIMER_ABSTIME)`），支持空闲（`stress=0`）与满载（`stress=8`）。
- `erhai-bench stream [mb=64] [iters=10] [threads]`：标准 McCalpin STREAM（Copy、Scale、Add、Triad）多线程内存带宽测试，输出中位数与最佳值（MB/s）。
- `erhai-bench storage <dir> [mb=256] [rand_ops=4000]`：在指定目录的临时文件上测 1 MiB 顺序写/读与 4 KiB 随机读/写（macOS `F_NOCACHE`，Linux `O_DIRECT` + `fsync`），完后删除临时文件。
- `erhai-bench trace <on|off|dump|capture [s=10] [prefix]|analyze <gpu.bin> <disp.bin>>`：开关并读取 `Sm8750Gpu` 与 `NativeGopDisplay` 的默认关闭时间戳环（`machdep.erhai_trace_{gpu,display}[_on]`），输出 JSON 格式的帧间隔与每帧各段耗时分解（提交、GPU 提交至完成、等栅栏、翻页锁存、GPU 频率）。帧率和帧间隔只算新画面；指针的更新另计为 `pointer_updates` 和 `pointer_ms`，不管它是否与新画面同时上屏。
  `gpu_render_ms` 统计显示所等栅栏从提交到驱动记录完成的总时间。若该栅栏单独完成且有连续的前一次完成记录，`gpu_prior_overlap_ms` 统计提交后至前序栅栏完成的重叠时间（前序已完成时为零），`gpu_final_tail_ms` 统计余下时间。两者依据驱动时间戳，无法确定硬件执行起点。请分别查看样本数 `n`，各项分位数不能直接相加。
- `erhai-bench touchlat [samples=50] [settle_ms=150] [x y dx [pen]]`：手指（macOS 上也可以是笔）移动注入到首个上屏帧锁存的延迟（macOS `machdep.erhai_touch_inject` `move_abs` 到首个 `kErhaiTraceShown`；Linux `uinput` 移动到首个 `drm_vblank_event_delivered`）。
- `erhai-bench telemetry [s=10]`：采集 CPU 各簇频率驻留增量、GPU 频率、电池电流/电压/温度。
- `erhai-bench modes [WxH]`（macOS）：列出主屏的全部显示模式（含 HiDPI 档位），带 `WxH` 时把当前会话切到该尺寸的 HiDPI 模式；要在控制台用户的会话里运行。

比较时固定分辨率、刷新率、供电、温度起点、线程数、工具版本和操作脚本；每种配置至少三次，保留每次结果并报告中位数。先测 mode=0，再测 mode=2，最后用相同二进制工作负载测 Ubuntu；另记温度及频率读回。帧数在相同操作时间窗内独立测，不与 CPU 压力测试同时跑。

Metal 的一致性测试 `metal-conformance`、计时工具 `metal-bench` 和光线追踪场景 `metal-rays` 随 [TurnipMetal](https://github.com/yzddmr6/TurnipMetal) 交付，构建和用法见它的 [docs/TESTING.zh-CN.md](https://github.com/yzddmr6/TurnipMetal/blob/main/docs/TESTING.zh-CN.md)。

`build.py` 也生成 [Snapdragon-Hackintosh](https://github.com/sqlsec/Snapdragon-Hackintosh) 的测量工具，原样放在 `snapdragon-hackintosh/`（见其 `ORIGIN.toml`），结果可与它公布的 Snapdragon X Elite 数据对比：

- `erhai-mem-bw-macos` 与 `erhai-mem-bw-linux`（`cpu_mem_bw.c`，两端均 `-O3`）：在三个各 `--mb` MiB（默认 256）的数组上测 Read、Write、Copy、Triad 内存带宽，对 `--threads` 中每个线程数（默认 1,4,8,12；本 SoC 八核，请用 `--threads=1,2,8`）取 `--reps` 次的最佳值与中位数。
- `erhai-gpu-microbench`（`gpu_microbench.mm`）：Metal 设备限制、缓冲带宽、FP32 吞吐、dispatch 与提交开销、1024 SGEMM、3K 纹理六遍模糊；OpenCL 报告 GPU 时附带其设备信息。
- `erhai-pixel-regression [dir]`（`pixel_regression.m`）：以小尺寸渲染一组固定的 Metal、Core Image、CARenderer、IOSurface 用例，各存为 PNG 到 `dir`（默认 `/tmp/pixel-reg`）；与同版本 macOS 的 Mac 上同样运行的结果比对。
- `frame-pacing.html` 在任意浏览器里记录 `requestAnimationFrame` 间隔，负载为滚动长列表、移动大块元素、毛玻璃动画或 canvas 粒子；`?auto=scroll,drag&seconds=30&label=名称&post=http://主机:8000/` 依次运行并把每次结果发给主机上的 `receive.py 输出目录`。`report.py` 汇总这些 JSON（平均帧率、分位数、错过的 vblank）。同一页面在 macOS 的 Safari 与 Ubuntu 的浏览器中运行，即得对比的两个数。
- `erhai-mouse-drag` 用合成鼠标事件拖动最大的 Safari 窗口标题栏，`erhai-window-drag` 在每次 display link 回调移动自己的半透明窗口，`erhai-safari-drag` 用 Apple 事件移动 Safari 窗口并按 `report.py` 的格式记录 display link 间隔：作为 `erhai-bench trace capture` 的合成器负载。须在控制台用户的会话里运行；`erhai-mouse-drag` 需要“辅助功能”权限，`erhai-safari-drag` 需要控制 Safari 的权限。
