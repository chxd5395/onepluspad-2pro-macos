<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# 一加平板 2 Pro 运行原生 macOS

**你的下一台 Mac，何必是 Mac**

一加平板 2 Pro 直接运行 macOS，支持触控、压感手写笔和磁吸键盘，骁龙 8 至尊版的 CPU 性能介于 Apple M2 与 M3 之间。

不是虚拟机、远程桌面或模拟器：macOS 的内核直接运行在平板的硬件上。

[![release](https://img.shields.io/github/v/release/yzddmr6/onepluspad-2pro-macos?include_prereleases&label=release&color=orange)](https://github.com/yzddmr6/onepluspad-2pro-macos/releases) ![macOS](https://img.shields.io/badge/macOS-27.3.1-lightgrey) [![license](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue)](LICENSES/)

[亮点](#亮点) · [界面](#界面) · [支持状态](#支持状态) · [安装](#安装) · [常见问题](#常见问题) · [工作原理](#工作原理) · [赞助](#赞助) · [更新记录](CHANGELOG.md) · [English](README.en.md)

<a href="docs/images/front-page/desktop.jpg"><img src="docs/images/front-page/tablet.jpg" alt="一加平板 2 Pro 上的 macOS 桌面" width="100%"></a>

<sub>屏幕画面为真机截图，机身为示意图 · <a href="docs/images/front-page/desktop.jpg">查看原图</a>（3392 × 2400）</sub>

</div>

> **预览版**：部分功能仍在开发中。安装会清除平板上的全部数据，请提前备份，并阅读文末的[免责声明](#免责声明)。

目前支持一加平板 2 Pro（OPD2413）256 GB 与 512 GB 版本（内存 12 GB 或 16 GB）。另外支持 OPPO Pad 4 Pro（OPD2409）与 OnePlus Pad 3（OPD2415），为社区适配，维护者未实机验证；安装器自动识别型号，详见[安装文档](docs/INSTALL.md#平板)。

## 亮点

- **原生运行**：XNU 内核直接驱动硬件，不经过虚拟化层；八核 CPU 全部启用，性能与同机 Linux 相当。
- **旗舰性能**：骁龙 8 至尊版，CPU 性能介于 Apple M2 与 M3 之间；Adreno 830 GPU 提供硬件图形加速。
- **触控 macOS**：13.2 英寸 3.4K 触控屏，120 Hz 刷新率。触控 Mac 目前仅见于 Apple 的高端 MacBook Pro。
- **高性价比**：以一台平板的价格，获得支持触控与手写笔的 macOS 设备。
- **移动生产力**：主动笔支持压感与倾斜；磁吸键盘盖集成触控板，作为原生触控板使用，支持三指、四指手势，可用于开发、写作与日常办公。
- **完整的 macOS**：可登录 Apple 账户，App Store、iCloud 云盘、日历、查找与系统推送均可使用；支持运行 arm64 应用，包括 ad-hoc 签名的应用。
- **三系统共存**：Android、Ubuntu 与 macOS 可安装在同一台设备上，通过开机统一菜单或系统内的 `boot-switch` 切换。
- **完全开源**：内核补丁、驱动与工具链全部开源，外部依赖均锁定版本与校验值，可在本地从源码完整构建。

当前的功能限制见[支持状态](#支持状态)。

技术细节见公众号文章[《安卓平板移植 macOS：你的下一台 Mac，何必是 Mac？》](https://mp.weixin.qq.com/s/4pZE2k48yLtNTpnrZCMwJA)，最新进展见[《开源 20 天连更 35 版：安卓平板移植原生 macOS 最新进展！》](https://mp.weixin.qq.com/s/rrhk9ibBdNiO0-_27TwEnw)。

实机演示与开发进展发布在小红书 [yzddmr6](https://xhslink.cn/o/7ioJZ8wAado)，欢迎关注。

## 界面

以下均为平板上的真机截图，点击可看大图。

| 系统设置 · 关于本机 | 系统信息 · 硬件概览 |
| :---: | :---: |
| <a href="docs/images/front-page/settings.jpg"><img src="docs/images/front-page/settings.jpg" alt="系统设置 · 关于本机" width="400"></a><br>型号、芯片和内存按本机识别；可登录 Apple 账户 | <a href="docs/images/front-page/system-information.jpg"><img src="docs/images/front-page/system-information.jpg" alt="系统信息 · 硬件概览" width="400"></a><br>8 核（2 性能 + 6 能效），固件版本即本项目的版本 |
| **状态栏 · 展开全部参数** | **平板上的安装与更新** |
| <a href="docs/images/front-page/menu-bar.jpg"><img src="docs/images/front-page/menu-bar.jpg" alt="状态栏 · 展开全部参数" width="240"></a><br>处理器、内存、网络、充电和硬件参数，快捷开关，一键切换系统 | <a href="docs/images/front-page/installer.jpg"><img src="docs/images/front-page/installer.jpg" alt="平板上的安装与更新" width="400"></a><br>电脑只运行一条命令，其余在平板的触控界面上完成；更新保留数据 |

## 支持状态

✅ 支持　🟡 部分支持　❌ 暂不支持

### 系统与性能

| 状&#8288;态 | &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;功&#8288;能&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; | 说明 |
| :---: | --- | --- |
| ✅ | 系统 | macOS 27.3.1（26C91），开机直接进入桌面；支持运行 arm64 应用，包括 ad-hoc 签名的应用 |
| ✅ | 性能 | 八核 CPU 全部启用；16 GB 内存机型可用约 15.2 GiB |
| ✅ | 存储 | 安装于设备内置存储，数据在重启后保留 |
| ✅ | 多系统 | 可与 Ubuntu、Android 共存；通过 UniXNU 中英双语触控图形启动菜单、状态栏或 `boot-switch` 切换 |
| ✅ | 状态栏 | [ErhaiStatus](https://github.com/yzddmr6/ErhaiStatus)：图标化顶栏；展开面板显示 CPU、内存、充电协议与功率及全量硬件参数；快捷开关：自动旋转、保持唤醒、鼠标与触控板分别反转滚动方向；一键重启到 Ubuntu 或 Android；检查更新 |
| ✅ | Apple 账户与 iCloud | 可登录 Apple 账户、App Store 与基础 iCloud 服务（推送、日历、查找、iCloud 云盘等）；暂不支持依赖 Apple 安全芯片的高级数据保护 |
| ❌ | 系统在线更新、FileVault | 暂不支持 |
| ❌ | x86 应用 | 仅支持 arm64 应用 |

### 显示与输入

| 状&#8288;态 | &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;功&#8288;能&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; | 说明 |
| :---: | --- | --- |
| ✅ | 显示与图形 | Adreno 830 硬件加速，Metal 驱动为本项目自研的 [TurnipMetal](docs/METAL.md)，默认 120 Hz，可在系统设置的“显示器”里选 90 Hz 或 144 Hz，支持硬件光标与五档 HiDPI 缩放；支持 Metal 4，使用 OpenGL、OpenCL、WebGPU 的应用同样由 GPU 加速；PyTorch、MLX 和 llama.cpp [可以用 GPU 计算](docs/FAQ.md#能用-gpu-跑-pytorch-和大模型吗) |
| ✅ | 亮度与旋转 | 支持亮度调节、原生自动亮度、原彩显示与四个方向自动旋转，触控方向随之调整；状态栏面板顶部可以一键开关自动旋转 |
| ✅ | 触控屏 | 原生多点触控，支持手指直接操作、惯性滚动、双指缩放与多指手势；没有接键盘时，点输入框就升起屏幕键盘，横竖屏都能用，接上键盘自动收起；锁屏和登录窗口用系统的屏幕键盘 |
| 🟡 | 手写笔 | 支持书写、压感与倾斜，[首次使用](docs/FAQ.md#手写笔写不出来怎么办)时吸附一次，之后自动连接，认不出型号的笔要在终端里指定类型；吸附在平板上时为手写笔充电 |
| ✅ | 键盘盖 | 空格两侧是 Command，外侧是 Option（[左 Alt+C 复制、左 Alt+V 粘贴](docs/FAQ.md#原装键盘盖怎么复制粘贴)），放大镜键短按是 🌐 键，按住是 fn；支持媒体键、Caps Lock 指示灯与触控板。吸附后在系统提示里同意连接，之后取下也能经蓝牙继续使用 |
| ✅ | 触控板 | 键盘盖触控板以原生触控板工作：轻点、拖移、辅助点按、惯性滚动、缩放；三指或四指切换桌面、打开调度中心；可在系统设置的“触控板”里调整 |
| ✅ | 外接显示器 | 经 USB-C 线或扩展坞输出画面，扩展或镜像，最高 4K 60 Hz、1440p 144 Hz；合上键盘盖且接着电源时只用外接显示器；支持经显示器播放声音 |

### 网络与外设

| 状&#8288;态 | &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;功&#8288;能&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; | 说明 |
| :---: | --- | --- |
| ✅ | Wi‑Fi | 通过系统 Wi‑Fi 菜单连接 5 GHz 的开放、WPA2、WPA3 与企业（802.1X）网络 |
| ✅ | 蓝牙 | 支持经典蓝牙与低功耗蓝牙，可配对键盘、鼠标与耳机，配对信息在重启后保留 |
| 🟡 | AirDrop | 可与附近的 Mac、iPhone 双向收发文件，两边都需设为“所有人”，不用退出 Apple 账户 |
| ✅ | USB-C 外设 | 支持外接 USB 设备与扩展坞（键盘、鼠标、妙控板、U 盘、免驱的数字耳机与声卡、串口设备等）及有线连接的 iPhone，USB 3 速度，支持 5 V OTG 供电；接带供电的扩展坞时，画面、外设与充电可同时使用 |

### 电源

| 状&#8288;态 | &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;功&#8288;能&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; | 说明 |
| :---: | --- | --- |
| ✅ | 电池与充电 | 显示电量，低电量时提示并在电量耗尽前自动进入睡眠；SUPERVOOC 充电器（最高 80 W）与支持 PPS 的 USB PD 充电器经两颗电荷泵直充，其他 USB PD 与 QC 充电器以 9 V 充电；充满后自动停止，充电电压与电流随电芯温度调整。电脑 USB 口供电不足，连接时电量仍会下降 |
| ✅ | 低电量模式 | 在系统设置里打开后，CPU 两簇最高约 2.4 GHz（超大核约 2.25 GHz），GPU 最高 342 MHz |
| 🟡 | 睡眠与唤醒 | 支持深度睡眠，睡眠时芯片核心电源域断电，屏幕和显示链路关闭；唤醒后 Wi‑Fi 自动重连；合上键盘盖时睡眠。电源键、打开键盘盖、插上充电器，以及应用或 `pmset` 预约的时间都能唤醒；睡眠时系统不在后台更新数据 |
| ✅ | 温度保护 | 读取硬件温度，过热时自动降频 |

### 影音

| 状&#8288;态 | &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;功&#8288;能&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; | 说明 |
| :---: | --- | --- |
| ✅ | 音频 | 六扬声器播放；内置双麦克风录音，48 kHz 双声道 |
| 🟡 | 相机 | 前后摄像头都是系统摄像头，FaceTime、Photo Booth、浏览器等应用均可选择，默认用前摄；同一时间只能使用其中一颗；后摄自动对焦 |
| ✅ | 手电筒 | 在终端运行 `erhai-torch on` 开启，`erhai-torch off` 关闭，无需管理员权限 |
| ✅ | 视频播放 | H.264、HEVC（8 位、10 位）、VP9 与 AV1 硬件解码，含 4K，经 VideoToolbox 提供给应用；Safari 默认使用，Chrome 159 及以上的 H.264 视频也走硬件解码；Chrome 158 及更早版本使用软件解码 |
| ✅ | 视频编码 | H.264（avc1）、HEVC 8 位（hvc1）与 HEVC 10 位 Main 10（P010）硬件编码，支持 640×480 至 4K，经 VideoToolbox 提供给系统与应用 |

## 安装

### 让 AI 助手引导安装或升级

如果你习惯使用 AI 编程助手，可以直接把下面这行发给它（详情见 [AI Agent 安装、升级与恢复契约](docs/AGENT-INSTALL.md)）：

```text
请先完整阅读 https://raw.githubusercontent.com/yzddmr6/onepluspad-2pro-macos/main/docs/AGENT-INSTALL.md，逐项向我确认机型容量（256/512 GB、12/16 GB）、安装还是无损升级、目标系统布局与自定义分区大小，确认后再帮我在当前主机构建并刷入一加平板 2 Pro 原生 macOS。
```

**准备**

- 一加平板 2 Pro（OPD2413）256 GB 或 512 GB 版本（内存 12 GB 或 16 GB），已解锁 Bootloader；OPPO Pad 4 Pro（OPD2409）与 OnePlus Pad 3（OPD2415）为社区适配，安装器自动识别型号
- 一台装有 Google [Platform-Tools](https://developer.android.com/tools/releases/platform-tools)（`fastboot`）的电脑，Windows、macOS 或 Linux 均可，无需 Linux 主机；一根 USB-C 数据线
- 可以上网的 Wi‑Fi：平板从 Apple 服务器下载约 13 GiB 系统文件
- 充电器；电量低于 30% 且未接充电器时不能开始，完整要求见[准备](docs/INSTALL.md#准备)
- 本仓库[最新 Release](https://github.com/yzddmr6/onepluspad-2pro-macos/releases/latest) 的附件 `installer.img`

> 安装将**清除平板上的全部数据**（Android、Linux、macOS），请提前备份。[在平板上更新](docs/INSTALL.md#升级)保留 macOS 上的文件和设置。

将平板置于 fastboot 模式，并通过数据线连接电脑。`DEVICE_SERIAL` 为 `fastboot devices` 显示的序列号。

1. **启动安装环境**：安装环境只在内存中运行，这一步不写入平板。

   ```sh
   fastboot -s DEVICE_SERIAL boot installer.img
   ```

2. **在平板上安装**：在触控界面上依次选择布局（仅 macOS、Android + macOS、Ubuntu + macOS 或 Android + Ubuntu + macOS）与语言地区、设置管理员账户、连接 Wi‑Fi，确认屏按住 2 秒开始。平板自行下载、组装并写入；含 Ubuntu 的布局只预留 Ubuntu 的分区，Ubuntu 之后用[一加平板 2 Pro 的 Ubuntu 项目](https://github.com/yzddmr6/onepluspad-2pro-mainline)安装。写入前，安装器将分区表与启动分区备份到 ESP。

3. **首次启动**：开机默认进入 macOS（多系统布局显示 UniXNU 启动菜单，单系统布局可在开机时按住音量键打开菜单）。选用默认账户的，账户和密码见 [FAQ](docs/FAQ.md#默认账户和密码是什么)，首次登录后请及时修改。启动菜单中的“安装与更新”用于升级到新版本、重装 macOS 与恢复 Android；从 0.16.0 或更早的版本升级还要用一次电脑，见[升级](docs/INSTALL.md#升级)。

多系统、升级与恢复 Android，见[安装、升级与恢复](docs/INSTALL.md)；在电脑上构建与安装，见[构建](docs/BUILD.md)。

## 常见问题

- [支持哪些机型](docs/FAQ.md#支持哪些机型)（支持 OPD2413 256 GB / 512 GB 与 12 GB / 16 GB 内存，OPD2409 与 OPD2415 为社区适配；支持自定义 Android / Linux 分区大小）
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

技术文章发布于公众号「熵减矩阵」。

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

- 本项目是实验性的预览版，按“现状”提供，不附带任何明示或默示的担保，包括但不限于适销性、特定用途适用性和不侵权的担保。
- 解锁 Bootloader、重新分区和安装第三方系统都有风险，可能导致数据全部丢失、平板无法启动、失去保修，或带来其他损失。你需要自己判断是否接受这些风险，并在安装前自行备份。
- 无论在什么情况下，作者和贡献者都不对因安装或使用本项目而产生的任何直接或间接损失承担责任，也不提供售后支持。
- 不同意这些条款，请不要安装。
- 本项目与 Apple、Qualcomm、OnePlus 都没有关联，也没有得到它们的认可。macOS 是 Apple Inc. 的商标。本仓库不包含、也不分发 Apple 的二进制文件和 macOS 系统文件；系统文件由你在本地从 Apple 获取，使用时须遵守 Apple 的软件许可协议，是否符合由你自己确认。

</details>
