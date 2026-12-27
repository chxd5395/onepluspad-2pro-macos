<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# 一加平板 2 Pro 运行原生 macOS

**你的下一台 Mac，何必是 Mac**

一加平板 2 Pro 直接运行 macOS，支持触控、压感手写笔和磁吸键盘，骁龙 8 至尊版的 CPU 性能介于 Apple M2 与 M3 之间，待机一晚耗电约 2%。

不是虚拟机、远程桌面或模拟器：macOS 的内核直接运行在平板的硬件上。

[![release](https://img.shields.io/github/v/release/yzddmr6/onepluspad-2pro-macos?include_prereleases&label=release&color=orange)](https://github.com/yzddmr6/onepluspad-2pro-macos/releases) ![macOS](https://img.shields.io/badge/macOS-27.3.1-lightgrey) [![license](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue)](LICENSES/)

[亮点](#亮点) · [界面](#界面) · [技术规格](#技术规格) · [支持状态](#支持状态) · [安装](#安装) · [文章](#文章) · [常见问题](#常见问题) · [工作原理](#工作原理) · [赞助](#赞助) · [更新记录](CHANGELOG.md) · [English](README.en.md)

<a href="docs/images/front-page/desktop.jpg"><img src="docs/images/front-page/tablet.jpg" alt="一加平板 2 Pro 运行 macOS，屏幕上是“关于本机”" width="100%"></a>

<sub>屏幕画面为真机截图，机身为示意图 · <a href="docs/images/front-page/desktop.jpg">查看原图</a>（3392 × 2400）</sub>

</div>

> 安装会清除平板上的全部数据，请提前备份，并阅读文末的[免责声明](#免责声明)。

支持以下型号：

- **一加平板 2 Pro**（OPD2413）
- **OPPO Pad 4 Pro**（OPD2409）
- **OnePlus Pad 3**（OPD2415）

8 GB、12 GB 与 16 GB 内存，256 GB 与 512 GB 存储均可安装。三个型号使用同一个 `installer.img`，安装器自动识别，详见[安装文档](docs/INSTALL.md#平板)。

## 亮点

- **原生运行**：XNU 内核直接驱动硬件，不经过虚拟化层；八核 CPU 全部启用，性能与同机 Linux 相当。
- **旗舰性能**：骁龙 8 至尊版，CPU 性能介于 Apple M2 与 M3 之间；GPU 由自研的 [TurnipMetal](https://github.com/yzddmr6/TurnipMetal) 驱动，支持 Metal 4、硬件光线追踪与网格着色器。
- **低功耗**：支持深度睡眠，待机一晚耗电约 2%；亮屏空闲时整机约 2 W。画面静止时屏幕自动降到 30 Hz，CPU 与 GPU 按负载调频，空闲的硬件自动断电，兼顾日常使用与续航。
- **触控 macOS**：13.2 英寸 3.4K 触控屏，120 Hz 刷新率。触控 Mac 目前仅见于 Apple 的高端 MacBook Pro。
- **外接显示器**：USB-C 直连或经扩展坞输出，最高 5K 60 Hz、4K 120 Hz、1440p 144 Hz；接上电源、合上键盘盖，即可当桌面主机使用。
- **高性价比**：以一台平板的价格，获得支持触控与手写笔的 macOS 设备。
- **移动生产力**：主动笔支持压感与倾斜；磁吸键盘盖集成触控板，作为原生触控板使用，支持三指、四指手势，可用于开发、写作与日常办公。
- **完整的 macOS**：可登录 Apple 账户，App Store、iCloud 云盘、日历、查找与系统推送均可使用；支持运行 arm64 应用，包括 ad-hoc 签名的应用。
- **三系统共存**：Android、Ubuntu 与 macOS 可安装在同一台设备上，通过开机统一菜单或系统内的 `boot-switch` 切换。
- **完全开源**：内核补丁、驱动与工具链全部开源，外部依赖均锁定版本与校验值，可在本地从源码完整构建。

## 界面

平板上的真机截图，点击可看大图。

| Apple 账户 | Safari |
| :---: | :---: |
| <a href="docs/images/front-page/account.jpg"><img src="docs/images/front-page/account.jpg" alt="系统设置里的 Apple 账户" width="400"></a><br>登录 Apple 账户，使用 iCloud 与查找 | <a href="docs/images/front-page/safari.jpg"><img src="docs/images/front-page/safari.jpg" alt="Safari 浏览 Apple 官网" width="400"></a><br>GPU 加速的网页，120 Hz 滚动 |
| **App Store** | **性能测试** |
| <a href="docs/images/front-page/app-store.jpg"><img src="docs/images/front-page/app-store.jpg" alt="App Store" width="400"></a><br>直接下载和更新 Mac 应用 | <a href="docs/images/front-page/benchmark.jpg"><img src="docs/images/front-page/benchmark.jpg" alt="GPU 性能测试" width="400"></a><br>Safari 运行 MotionMark，由 Adreno 830 加速 |

## 状态栏

[ErhaiStatus](https://github.com/yzddmr6/ErhaiStatus) 为这台平板设计：整机功耗、温度、内存、网络与充电一目了然，展开可看全部硬件参数；自动旋转、保持唤醒等开关和切换系统都在同一个面板里。

<div align="center">
<a href="docs/images/front-page/menu-bar.jpg"><img src="docs/images/front-page/menu-bar.jpg" alt="桌面右上角的状态栏面板" width="640"></a>
</div>

## 技术规格

| &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;项&#8288;目&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; | 规格与能力 |
| --- | --- |
| **系统** | macOS 27.3.1，XNU 内核直接运行在硬件上；图形、显示、影音、输入、无线与电源的驱动均由本项目提供 |
| **处理器** | 骁龙 8 至尊版，八核全部启用，最高 4.32 GHz，性能与同机 Linux 相当 |
| **图形与计算** | Adreno 830，最高 1100 MHz；Metal 4、硬件光线追踪与网格着色器；OpenGL、OpenCL、WebGPU 与 PyTorch、MLX、llama.cpp 同样由 GPU 加速 |
| **内存与存储** | 8、12 或 16 GB 内存，16 GB 机型可用 15.26 GB；内置存储顺序读约 4.35 GB/s |
| **内置屏幕** | 13.2 英寸，3392 × 2400，P3 广色域；90、120、144 Hz；自动亮度、原彩与自动旋转 |
| **外接显示器** | 最高 5K 60 Hz、4K 120 Hz、1440p 144 Hz，支持显示流压缩（DSC） |
| **视频** | 硬件解码 H.264、HEVC、VP9、AV1，硬件编码 H.264、HEVC；最高 8K（VP9 为 4K） |
| **声音与相机** | 六扬声器、双麦克风，前后相机各一颗 |
| **输入** | 触控屏、16,384 级压感手写笔、键盘盖与触控板 |
| **连接** | 5 GHz Wi‑Fi（最宽 160 MHz）、蓝牙、AirDrop、USB 3 与扩展坞 |
| **电源** | 深度睡眠，待机一晚耗电约 2%；亮屏空闲时整机约 2 W；SUPERVOOC 最高 80 W |

各项的格式、覆盖范围与实测数据见[能力与指标](docs/CAPABILITIES.md)。

## 支持状态

✅ 支持　🟡 部分支持　❌ 暂不支持

### 系统与性能

| 状&#8288;态 | &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;功&#8288;能&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; | 说明 |
| :---: | --- | --- |
| ✅ | 系统 | macOS 27.3.1（26C91），开机直接进入桌面；支持运行 arm64 应用，包括 ad-hoc 签名的应用 |
| ✅ | 性能 | 八核 CPU 全部启用；16 GB 内存机型可用 15.26 GB |
| ✅ | 存储 | 安装于设备内置存储，数据在重启后保留 |
| ✅ | 多系统 | 可与 Ubuntu、Android 共存；通过 UniXNU 中英双语触控图形启动菜单、状态栏或 `boot-switch` 切换 |
| ✅ | Apple 账户与 iCloud | 可登录 Apple 账户、App Store 与基础 iCloud 服务（推送、日历、查找、iCloud 云盘等）；暂不支持依赖 Apple 安全芯片的高级数据保护 |
| ❌ | 系统在线更新、FileVault | 暂不支持 |
| ❌ | x86 应用 | 仅支持 arm64 应用 |

### 电源与功耗

| 状&#8288;态 | &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;功&#8288;能&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; | 说明 |
| :---: | --- | --- |
| ✅ | 功耗与调度 | 待机一晚耗电约 2%，亮屏空闲时整机约 2 W；静止画面降到 30 Hz，CPU 与 GPU 按负载调频，空闲的硬件断电 |
| ✅ | 低电量模式 | 在系统设置里打开后，CPU 最高约 2.4 GHz，GPU 最高 342 MHz |
| 🟡 | 睡眠与唤醒 | 深度睡眠，芯片核心电源域断电；电源键、打开键盘盖、插上充电器和预约的时间都能唤醒，唤醒后 Wi‑Fi 自动重连；睡眠时不在后台更新数据 |
| ✅ | 电池与充电 | SUPERVOOC 最高 80 W，支持 PPS 的 USB PD 充电器同样直充，其他 USB PD 与 QC 充电器以 9 V 充电；电压与电流随电芯温度调整，充满自动停止。电脑 USB 口供电不足，连接时电量仍会下降 |
| ✅ | 温度保护 | 读取硬件温度，过热时自动降频 |

### 显示与图形

| 状&#8288;态 | &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;功&#8288;能&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; | 说明 |
| :---: | --- | --- |
| ✅ | 内置屏幕 | 默认 120 Hz，可选 90 Hz 或 144 Hz；五档 HiDPI 缩放；亮度调节、自动亮度、原彩显示与四个方向自动旋转 |
| ✅ | 图形 | Adreno 830 硬件加速，驱动为 [TurnipMetal](https://github.com/yzddmr6/TurnipMetal)：Metal 4、光线追踪、网格着色器；OpenGL、OpenCL 与 WebGPU 应用同样由 GPU 加速 |
| ✅ | 机器学习 | PyTorch、MLX 与 llama.cpp [使用 GPU 计算](docs/FAQ.md#能用-gpu-跑-pytorch-和大模型吗)，可在本地运行大模型 |
| ✅ | 外接显示器 | USB-C 直连或经扩展坞，扩展或镜像，最高 5K 60 Hz、4K 120 Hz、1440p 144 Hz，支持显示流压缩（DSC）；支持经显示器播放声音；接着电源合上键盘盖时只用外接显示器 |

### 输入

| 状&#8288;态 | &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;功&#8288;能&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; | 说明 |
| :---: | --- | --- |
| ✅ | 触控屏 | 原生多点触控，支持手指直接操作、惯性滚动、双指缩放与多指手势；没有接键盘时，点输入框自动升起屏幕键盘，横竖屏均可使用 |
| 🟡 | 手写笔 | 支持书写、压感与倾斜，[首次使用](docs/FAQ.md#手写笔写不出来怎么办)时吸附一次，之后自动连接并在吸附时充电；认不出型号的笔要在终端里指定类型 |
| ✅ | 键盘盖 | 吸附即用，取下后经蓝牙继续使用；空格两侧是 Command，外侧是 Option（[复制与粘贴](docs/FAQ.md#原装键盘盖怎么复制粘贴)），支持媒体键与 Caps Lock 指示灯 |
| ✅ | 触控板 | 以原生触控板工作：轻点、拖移、惯性滚动、缩放，三指或四指切换桌面、打开调度中心；可在系统设置的“触控板”里调整 |

### 网络与外设

| 状&#8288;态 | &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;功&#8288;能&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; | 说明 |
| :---: | --- | --- |
| ✅ | Wi‑Fi | 通过系统 Wi‑Fi 菜单连接 5 GHz 的开放、WPA2、WPA3 与企业（802.1X）网络 |
| ✅ | 蓝牙 | 支持经典蓝牙与低功耗蓝牙，可配对键盘、鼠标与耳机，配对信息在重启后保留 |
| 🟡 | AirDrop | 可与附近的 Mac、iPhone 双向收发文件，两边都需设为“所有人”，不用退出 Apple 账户 |
| ✅ | USB-C 外设 | USB 3 速度，支持扩展坞、键盘、鼠标、妙控板、U 盘、免驱的数字耳机与声卡、串口设备及有线连接的 iPhone；接带供电的扩展坞时，画面、外设与充电可同时使用 |

### 影音

| 状&#8288;态 | &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;功&#8288;能&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; | 说明 |
| :---: | --- | --- |
| ✅ | 视频解码 | H.264、HEVC（8 位、10 位）、VP9 与 AV1 硬件解码，最高 8K（VP9 为 4K）；Safari 与系统应用默认使用，Chrome 159 及以上的 H.264 同样走硬件解码 |
| ✅ | 视频编码 | H.264、HEVC（8 位、10 位）硬件编码，8 位最高 8K；支持远程桌面与视频会议使用的低延迟编码 |
| ✅ | 音频 | 六扬声器播放；内置双麦克风录音，48 kHz 双声道 |
| 🟡 | 相机 | 前后摄像头都是系统摄像头，FaceTime、Photo Booth 与浏览器均可选择，后摄自动对焦；同一时间只能使用其中一颗 |
| ✅ | 手电筒 | 在终端运行 `erhai-torch on` 开启，`erhai-torch off` 关闭 |

## 安装

电脑只运行一条命令，其余步骤都在平板的触控界面上完成；更新保留 macOS 上的文件和设置。

### 准备

- 一加平板 2 Pro、OPPO Pad 4 Pro 或 OnePlus Pad 3，256 GB 或 512 GB 存储，已解锁 Bootloader
- 一台装有 Google [Platform-Tools](https://developer.android.com/tools/releases/platform-tools)（`fastboot`）的电脑，Windows、macOS 或 Linux 均可，无需 Linux 主机；一根 USB-C 数据线
- 可以上网的 Wi‑Fi：平板从 Apple 服务器下载约 13 GiB 系统文件
- 充电器；电量低于 30% 且未接充电器时不能开始，完整要求见[准备](docs/INSTALL.md#准备)
- 本仓库[最新 Release](https://github.com/yzddmr6/onepluspad-2pro-macos/releases/latest) 的附件 `installer.img`

> 安装将**清除平板上的全部数据**（Android、Linux、macOS），请提前备份。[在平板上更新](docs/INSTALL.md#升级)保留 macOS 上的文件和设置。

### 步骤

1. **启动安装环境**：平板进入 fastboot 模式并用数据线连接电脑，运行下面这条命令。安装环境只在内存中运行，这一步不写入平板。

   ```sh
   fastboot -s DEVICE_SERIAL boot installer.img
   ```

   `DEVICE_SERIAL` 为 `fastboot devices` 显示的序列号。
2. **选择布局与分区大小**：仅 macOS、Android + macOS、Ubuntu + macOS 或三系统共存；拖动滑块调整各系统的分区大小。
3. **设置账户与网络**：选择语言地区，设置管理员账户，连接 Wi‑Fi。
4. **按住 2 秒开始**：平板自行下载、组装并写入系统；写入前自动把分区表与启动分区备份到 ESP。
5. **进入 macOS**：安装完成后开机直接进入桌面；多系统布局先显示启动菜单。

| 选择布局 | 分配空间 |
| :---: | :---: |
| <a href="docs/images/front-page/installer-layout.jpg"><img src="docs/images/front-page/installer-layout.jpg" alt="平板上的安装器：选择布局" width="400"></a><br>只装 macOS，或与 Android、Ubuntu 共存 | <a href="docs/images/front-page/installer.jpg"><img src="docs/images/front-page/installer.jpg" alt="平板上的安装器：分配空间" width="400"></a><br>拖动分隔条或输入数字，调整各系统的大小 |

选用默认账户的，账户和密码见 [FAQ](docs/FAQ.md#默认账户和密码是什么)，首次登录后请及时修改。含 Ubuntu 的布局只预留分区，Ubuntu 之后用[一加平板 2 Pro 的 Ubuntu 项目](https://github.com/yzddmr6/onepluspad-2pro-mainline)安装。启动菜单中的“安装与更新”用于升级、重装 macOS 与恢复 Android；从 0.16.0 或更早的版本升级还要用一次电脑，见[升级](docs/INSTALL.md#升级)。

多系统、升级与恢复 Android，见[安装、升级与恢复](docs/INSTALL.md)；在电脑上构建与安装，见[构建](docs/BUILD.md)。

### 让 AI 助手引导安装或升级

如果你习惯使用 AI 编程助手，可以直接把下面这行发给它（详情见 [AI Agent 安装、升级与恢复契约](docs/AGENT-INSTALL.md)）：

```text
请先完整阅读 https://raw.githubusercontent.com/yzddmr6/onepluspad-2pro-macos/main/docs/AGENT-INSTALL.md，逐项向我确认机型容量（256/512 GB、8/12/16 GB）、安装还是无损升级、目标系统布局与自定义分区大小，确认后再帮我在当前主机构建并刷入一加平板 2 Pro 原生 macOS。
```

## 文章

- 2026-12　[开源 20 天连更 35 版：安卓平板移植原生 macOS 最新进展！](https://mp.weixin.qq.com/s/rrhk9ibBdNiO0-_27TwEnw)　功能进展与版本历程
- 2026-12　[安卓平板移植 macOS：你的下一台 Mac，何必是 Mac？](https://mp.weixin.qq.com/s/4pZE2k48yLtNTpnrZCMwJA)　项目起点与移植原理

实机演示与开发动态见小红书 [yzddmr6](https://xhslink.cn/o/7ioJZ8wAado)，技术文章首发于公众号「熵减矩阵」。

## 常见问题

- [支持哪些机型](docs/FAQ.md#支持哪些机型)（一加平板 2 Pro、OPPO Pad 4 Pro 与 OnePlus Pad 3，256 GB / 512 GB 存储，8 GB / 12 GB / 16 GB 内存；支持自定义 Android / Linux 分区大小）
- [会清空数据吗，能装回 Android 吗](docs/FAQ.md#会清空数据吗能装回-android-吗)（会清空全部用户数据，可在“安装与更新”中选择“恢复 Android”）
- [为什么不提供系统镜像下载](docs/FAQ.md#为什么不提供系统镜像下载)（Apple 的文件由平板在安装时自行下载并本机组装；组装结果含 Apple 文件与 GPL/APSL 链接限制，不可分发；Release 提供不含 Apple 文件的安装环境与预构建包）
- [能用 App Store 和 iCloud 吗](docs/FAQ.md#能用-app-store-和-icloud-吗)（App Store 与基础 iCloud 服务均已支持；不支持依赖安全芯片的高级数据保护）
- [如何升级到新版本](docs/INSTALL.md#升级)（在“安装与更新”中选择“检查新版本”，保留用户文件与设置，新版本更换 macOS 版本时也一样；从 0.16.0 或更早的版本升级还要用一次电脑）
- [装坏了怎么救](docs/FAQ.md#装坏了怎么救)（原厂引导程序不变，随时可进 fastboot 重新启动安装环境，并有自动回退与续跑恢复）

完整问答见 [FAQ](docs/FAQ.md)。遇到问题请提交 [Issue](../../issues)；参与开发请阅读 [CONTRIBUTING](CONTRIBUTING.md)；安全问题请见 [SECURITY](SECURITY.md)。

## 工作原理

```text
电脑（任意系统，Google platform-tools）
└─▶ fastboot boot installer.img（只运行一次）
                       │
                       ▼
安装环境（installer.img，在平板的内存里运行）
│  输入：Apple 服务器上 macOS 27.3.1（26C91）恢复镜像的成员；Release 的预构建包
└─▶ 在 macos 分区上就地组装系统盘，写 ESP，最后写 boot_a；含 Linux 的布局只建 Linux 分区
                       │
                       ▼
一加平板 2 Pro
│  原厂引导程序 XBL → ABL（已解锁，不修改）；原厂 Gunyah 虚拟化层留在 EL2
│
└─▶ boot_a：Stage 0
     ├─▶ 原厂 Android 内核（含 Android 的布局：充电、recovery，或选了 Android）
     └─▶ 板级 UEFI → macos_esp 上的 UniXNU 启动菜单
          ├─▶ Ubuntu：Ext4Dxe 从 linux_rootfs 读 /boot/erhai
          └─▶ macOS：DarwinLoader 读 EFI/DARWIN/BOOT.BIN，算出内存表，交出 Apple 设备树
               └─▶ XNU（EL1，4 KiB 页）+ 保留的 Apple 内核扩展 + 本项目驱动
                    └─▶ macOS 桌面（系统盘在 macos 分区上）
```

驱动参照本机型的主线 Linux 移植 [linux-sm8750](https://github.com/yzddmr6/linux-sm8750) 实现；完整启动流程、仓库分层与各子系统参照见[架构](docs/ARCHITECTURE.md)。

## 赞助

将 macOS 移植到全新的移动平台，需要从零实现内核补丁与设备驱动，并在真机上反复调试验证，难度和工作量都很大。本项目由作者独立开发与维护，如果它对你有帮助，欢迎通过捐赠为项目加速。完全自愿，感谢支持。

感谢每一位捐赠者的支持，名单见[捐赠者名单](SPONSORS.md)。

<div align="center">
<table>
<tr><th>微信赞赏</th><th>公众号：熵减矩阵</th></tr>
<tr>
<td align="center"><img src="docs/images/sponsor-wechat.png" height="260" alt="微信赞赏码"></td>
<td align="center"><img src="docs/images/wechat-official-account.png" height="260" alt="公众号：熵减矩阵"></td>
</tr>
</table>
</div>

## 致谢

本项目使用了以下项目的代码或设计：UniXNU、Leo Zhang 的 UniXNU-xiaomipad8pro、Droid-VM、Mesa（Turnip）、Shad0w23333 的 Adreno830、Snapintosh、SunUEFI，以及多个 SM8750 设备的社区移植。完整来源与许可见 [NOTICE](NOTICE)。

## 许可

原创代码采用 BSD-2-Clause-Patent，XNU 补丁采用 APSL-2.0，取自 Linux 的代码采用 GPL-2.0-only，Mesa/Turnip 补丁采用 MIT，项目图片采用 CC-BY-4.0。以各文件的 SPDX 标识为准，全文见 [LICENSES/](LICENSES/)，第三方来源与随仓原厂固件的说明见 [NOTICE](NOTICE)。本仓库发布源码与不含 Apple 文件的预构建包，含 Apple 文件的安装包不可分发，原因见 [FAQ](docs/FAQ.md)。

## 免责声明

<details>
<summary>下载、构建、安装或使用本项目，即表示你已阅读并同意以下条款（点击展开）</summary>

- 本项目按“现状”提供，不附带任何明示或默示的担保，包括但不限于适销性、特定用途适用性和不侵权的担保。
- 解锁 Bootloader、重新分区和安装第三方系统都有风险，可能导致数据全部丢失、平板无法启动、失去保修，或带来其他损失。你需要自己判断是否接受这些风险，并在安装前自行备份。
- 无论在什么情况下，作者和贡献者都不对因安装或使用本项目而产生的任何直接或间接损失承担责任，也不提供售后支持。
- 不同意这些条款，请不要安装。
- 本项目与 Apple、Qualcomm、OnePlus 都没有关联，也没有得到它们的认可。macOS 是 Apple Inc. 的商标。本仓库不包含、也不分发 Apple 的二进制文件和 macOS 系统文件；系统文件由你在本地从 Apple 获取，使用时须遵守 Apple 的软件许可协议，是否符合由你自己确认。

</details>
