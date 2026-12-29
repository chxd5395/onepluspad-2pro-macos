<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# Native macOS on the OnePlus Pad 2 Pro

**Your next Mac doesn't have to be a Mac**

The OnePlus Pad 2 Pro runs macOS directly, with touch, a pressure-sensitive stylus and the magnetic keyboard; the CPU performance of its Snapdragon 8 Elite sits between Apple M2 and M3, and a night of sleep uses about 2% of the battery.

Not a virtual machine, a remote desktop or an emulator: the macOS kernel runs directly on the tablet's hardware.

[![release](https://img.shields.io/github/v/release/yzddmr6/onepluspad-2pro-macos?include_prereleases&label=release&color=orange)](https://github.com/yzddmr6/onepluspad-2pro-macos/releases) ![macOS](https://img.shields.io/badge/macOS-27.3.1-lightgrey) [![license](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue)](LICENSES/)

[Highlights](#highlights) · [Screenshots](#screenshots) · [Tech specs](#tech-specs) · [Status](#status) · [Install](#install) · [Articles](#articles) · [FAQ](#faq) · [How it works](#how-it-works) · [Sponsor](#sponsor) · [Changelog](CHANGELOG.en.md) · [中文](README.md)

<a href="docs/images/front-page/desktop.en.jpg"><img src="docs/images/front-page/tablet.en.jpg" alt="macOS on the OnePlus Pad 2 Pro, showing About This Mac" width="100%"></a>

<sub>The screen is a capture from the device, the body is an illustration · <a href="docs/images/front-page/desktop.en.jpg">full size</a> (3392 × 2400)</sub>

</div>

> Installing erases all data on the tablet; back it up first and read the [disclaimer](#disclaimer) at the end.

Supported models:

- **OnePlus Pad 2 Pro** (OPD2413)
- **OPPO Pad 4 Pro** (OPD2409)
- **OnePlus Pad 3** (OPD2415)

Versions with 8 GB, 12 GB or 16 GB of RAM and 256 GB or 512 GB of storage can be installed. All three models use the same `installer.img`, and the installer recognises the model by itself; see the [installation guide](docs/INSTALL.en.md#tablet).

## Highlights

- **Native execution**: the XNU kernel drives the hardware directly, with no virtualization layer; all eight CPU cores are enabled, with performance on par with Linux on the same device.
- **Flagship performance**: Snapdragon 8 Elite, with CPU performance between Apple M2 and M3; the GPU runs on this project's own driver, [TurnipMetal](https://github.com/yzddmr6/TurnipMetal), with Metal 4, hardware ray tracing and mesh shaders.
- **Low power**: deep sleep uses about 2% of the battery overnight, and the whole tablet draws about 2 W when idle with the display on. The display drops to 30 Hz on a still picture, the CPU and GPU scale with the load, and idle hardware is powered off.
- **Touch-enabled macOS**: a 13.2-inch 3.4K touchscreen at 120 Hz. Touchscreen Macs are currently found only in Apple's high-end MacBook Pro.
- **External displays**: over USB-C directly or through a dock, up to 5K at 60 Hz, 4K at 120 Hz and 1440p at 144 Hz; connected to power with the keyboard cover closed, the tablet serves as a desktop computer.
- **Exceptional value**: a macOS device with touch and stylus support for the price of a tablet.
- **Mobile productivity**: the active stylus supports pressure and tilt; the magnetic keyboard cover has an integrated trackpad that works as a native trackpad, with three- and four-finger gestures, suited to development, writing and everyday office work.
- **Complete macOS**: sign in to an Apple Account and use the App Store, iCloud Drive, Calendar, Find My and push notifications; runs arm64 apps, including ad-hoc signed ones.
- **Three operating systems**: Android, Ubuntu and macOS can be installed on the same device and switched from the unified boot menu or via `boot-switch`.
- **Fully open source**: kernel patches, drivers and toolchain are all open source; every external dependency is pinned by version and checksum, and the whole system builds locally from source.

## Screenshots

All captured on the tablet; click one to enlarge it.

| Apple Account | Safari |
| :---: | :---: |
| <a href="docs/images/front-page/account.en.jpg"><img src="docs/images/front-page/account.en.jpg" alt="Apple Account in System Settings" width="400"></a><br>Signed in to an Apple Account, with iCloud and Find My | <a href="docs/images/front-page/safari.en.jpg"><img src="docs/images/front-page/safari.en.jpg" alt="Apple's website in Safari" width="400"></a><br>GPU-accelerated pages, scrolling at 120 Hz |
| **App Store** | **Benchmark** |
| <a href="docs/images/front-page/app-store.en.jpg"><img src="docs/images/front-page/app-store.en.jpg" alt="App Store" width="400"></a><br>Mac apps downloaded and updated directly | <a href="docs/images/front-page/benchmark.en.jpg"><img src="docs/images/front-page/benchmark.en.jpg" alt="GPU benchmark" width="400"></a><br>MotionMark in Safari, accelerated by the Adreno 830 |

## Menu bar

[ErhaiStatus](https://github.com/yzddmr6/ErhaiStatus) is made for this tablet: power, temperature, memory, network and charging at a glance, every hardware reading one tap away, with auto-rotation, keep-awake and switching systems in the same panel.

<div align="center">
<a href="docs/images/front-page/menu-bar.en.jpg"><img src="docs/images/front-page/menu-bar.en.jpg" alt="The status panel at the top right of the desktop" width="640"></a>
</div>

## Tech specs

| &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;Item&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; | Specification |
| --- | --- |
| **System** | macOS 27.3.1, with the XNU kernel running directly on the hardware; the drivers for graphics, display, audio and video, input, wireless and power are this project's own |
| **Processor** | Snapdragon 8 Elite, all eight cores enabled, up to 4.32 GHz, with performance on par with Linux on the same device |
| **Graphics and compute** | Adreno 830, up to 1100 MHz; Metal 4, hardware ray tracing and mesh shaders; OpenGL, OpenCL, WebGPU, PyTorch, MLX and llama.cpp are accelerated by the GPU too |
| **Memory and storage** | 8, 12 or 16 GB of memory, 15.26 GB of it available on the 16 GB model; about 4.35 GB/s sequential reads from the internal storage |
| **Built-in display** | 13.2 inches, 3392 × 2400, P3 wide colour; 90, 120 and 144 Hz; auto-brightness, True Tone and auto-rotation |
| **External displays** | Up to 5K at 60 Hz, 4K at 120 Hz and 1440p at 144 Hz, with Display Stream Compression (DSC) |
| **Video** | Hardware decoding for H.264, HEVC, VP9 and AV1, hardware encoding for H.264 and HEVC; up to 8K (VP9 up to 4K) |
| **Sound and cameras** | Six speakers, two microphones, front and rear cameras |
| **Input** | Touchscreen, stylus with 16,384 pressure levels, keyboard cover and trackpad |
| **Connections** | 5 GHz Wi‑Fi (up to 160 MHz wide), Bluetooth, AirDrop, USB 3 and docks |
| **Power** | Deep sleep, with about 2% of the battery used overnight; about 2 W for the whole tablet when idle with the display on; SUPERVOOC up to 80 W |

Formats, coverage and measurements for each area are in [Capabilities and figures](docs/CAPABILITIES.en.md).

## Status

✅ supported　🟡 partially supported　❌ not yet supported

### System and performance

| Status | Feature | Notes |
| :---: | --- | --- |
| ✅ | System | macOS 27.3.1 (26C91), boots straight to the desktop; runs arm64 apps, including ad-hoc signed ones |
| ✅ | Performance | All eight CPU cores enabled; 15.26 GB of memory on the 16 GB model |
| ✅ | Storage | Installed on the internal storage; data persists across restarts |
| ✅ | Multi-boot | Coexists with Ubuntu and Android; switches via the bilingual EN/ZH touch UniXNU boot picker, the menu bar or `boot-switch` |
| ✅ | Apple Account and iCloud | Signing in to an Apple Account, the App Store and core iCloud services (push notifications, Calendar, Find My, iCloud Drive) works; Advanced Data Protection requiring Apple's security chip is not supported |
| ❌ | Online system updates, FileVault | Not yet supported |
| ❌ | x86 apps | Only arm64 apps are supported |

### Power

| Status | Feature | Notes |
| :---: | --- | --- |
| ✅ | Power use and scheduling | About 2% of the battery overnight in standby, about 2 W for the whole tablet when idle with the display on; 30 Hz on a still picture, CPU and GPU frequencies that follow the load, idle hardware powered off |
| ✅ | Low Power Mode | When turned on in System Settings, the CPU runs at up to about 2.4 GHz and the GPU at up to 607 MHz |
| 🟡 | Sleep and wake | Deep sleep with the chip's core power domain off; the power key, opening the cover, plugging in a charger and a scheduled time wake it, and Wi‑Fi reconnects after wake; no background updates during sleep |
| ✅ | Battery and charging | SUPERVOOC up to 80 W, direct charging with USB PD chargers that support PPS, other USB PD and QC chargers at 9 V; voltage and current follow the cell temperature, and charging stops when full. A computer's USB port supplies too little power, so the battery still drains |
| ✅ | Thermal protection | Reads hardware temperatures and throttles automatically when overheating |

### Display and graphics

| Status | Feature | Notes |
| :---: | --- | --- |
| ✅ | Built-in display | 120 Hz by default, 90 Hz or 144 Hz to choose; five HiDPI scales; brightness control, auto-brightness, True Tone and auto-rotation in all four orientations |
| ✅ | Graphics | Adreno 830 hardware acceleration with [TurnipMetal](https://github.com/yzddmr6/TurnipMetal): Metal 4, ray tracing and mesh shaders; OpenGL, OpenCL and WebGPU apps are accelerated by the GPU too |
| ✅ | Machine learning | PyTorch, MLX and llama.cpp [compute on the GPU](docs/FAQ.en.md#can-i-run-pytorch-and-language-models-on-the-gpu), so language models run locally |
| ✅ | External displays | Over USB-C directly or through a dock, extended or mirrored, up to 5K at 60 Hz, 4K at 120 Hz and 1440p at 144 Hz, with Display Stream Compression (DSC); sound through the display; only the external display is used when the cover is closed on power |

### Input

| Status | Feature | Notes |
| :---: | --- | --- |
| ✅ | Touchscreen | Native multi-touch: direct manipulation, inertial scrolling, pinch to zoom and multi-finger gestures; without a keyboard attached, tapping a text field raises the on-screen keyboard, in portrait and landscape |
| 🟡 | Stylus | Writing, pressure and tilt; [attach it once first](docs/FAQ.en.md#what-if-the-stylus-does-not-write), after which it connects by itself and charges while attached; a pen whose model is not recognised needs its type set in Terminal |
| ✅ | Keyboard cover | Works when attached and over Bluetooth when detached; Command next to the space bar and Option outside it ([copy and paste](docs/FAQ.en.md#how-do-i-copy-and-paste-on-the-official-keyboard-cover)); media keys and the Caps Lock light work |
| ✅ | Trackpad | Works as a native trackpad: tap, drag, inertial scrolling, zoom, and three- or four-finger swipes between desktops and to Mission Control; adjustable in System Settings |

### Network and peripherals

| Status | Feature | Notes |
| :---: | --- | --- |
| ✅ | Wi‑Fi | Connects to 5 GHz open, WPA2, WPA3 and enterprise (802.1X) networks from the system Wi‑Fi menu |
| ✅ | Bluetooth | Classic and LE Bluetooth; pairs with keyboards, mice and headphones, and keeps pairings across restarts |
| 🟡 | AirDrop | Sends and receives files with nearby Macs and iPhones, with both set to Everyone; no need to sign out of the Apple Account |
| ✅ | USB-C peripherals | USB 3 speed, with docks, keyboards, mice, the Magic Trackpad, flash drives, class-compliant headsets and sound cards, serial devices and wired iPhones; on a powered dock the picture, the peripherals and charging work at once |

### Audio and video

| Status | Feature | Notes |
| :---: | --- | --- |
| ✅ | Video decoding | Hardware decoding for H.264, HEVC (8-bit and 10-bit), VP9 and AV1, up to 8K (VP9 up to 4K); used by default in Safari and system apps, and for H.264 in Chrome 159 or later |
| ✅ | Video encoding | Hardware encoding for H.264 and HEVC (8-bit and 10-bit), up to 8K in 8-bit; low-latency encoding for remote desktop and video conferencing |
| ✅ | Audio | Playback on six speakers; recording on the two built-in microphones, 48 kHz stereo |
| 🟡 | Camera | Both cameras are system cameras that FaceTime, Photo Booth and browsers can select, and the rear one focuses by itself; one of them can be used at a time |
| ✅ | Flashlight | Run `erhai-torch on` or `erhai-torch off` in Terminal |

## Install

The computer runs one command, and everything else happens on the tablet's touch screen; updates keep the files and settings on macOS.

### Requirements

- A OnePlus Pad 2 Pro, OPPO Pad 4 Pro or OnePlus Pad 3 with 256 GB or 512 GB of storage and an unlocked bootloader
- A computer with Google's [Platform-Tools](https://developer.android.com/tools/releases/platform-tools) (`fastboot`), running Windows, macOS or Linux, with no Linux host required; a USB-C data cable
- Wi‑Fi with internet access: the tablet downloads about 13 GiB of system files from Apple
- A charger; installation does not start below 30% battery without one. Full requirements in [Preparation](docs/INSTALL.en.md#preparation)
- The asset `installer.img` of this repository's [latest release](https://github.com/yzddmr6/onepluspad-2pro-macos/releases/latest)

> Installing **erases all data on the tablet** (Android, Linux and macOS). Back it up first. [Updating on the tablet](docs/INSTALL.en.md#upgrade) keeps the files and settings on macOS.

### Steps

1. **Start the installer**: put the tablet in fastboot mode, connect it to the computer with the cable and run the command below. The installation environment runs in memory only; this step writes nothing to the tablet.

   ```sh
   fastboot -s DEVICE_SERIAL boot installer.img
   ```

   `DEVICE_SERIAL` is the serial number shown by `fastboot devices`.
2. **Choose the layout and the partition sizes**: macOS only, Android + macOS, Ubuntu + macOS or all three; drag the slider to set how much each system gets.
3. **Set the account and the network**: choose a language and region, set an administrator account and join Wi‑Fi.
4. **Hold for 2 seconds to start**: the tablet downloads, assembles and writes the system by itself, after backing up the partition table and the boot partitions to the ESP.
5. **Use macOS**: the tablet then boots straight to the desktop; layouts with more than one system show the boot menu first.

| Choose a layout | Divide the storage |
| :---: | :---: |
| <a href="docs/images/front-page/installer-layout.en.jpg"><img src="docs/images/front-page/installer-layout.en.jpg" alt="The installer on the tablet: choosing a layout" width="400"></a><br>macOS alone, or alongside Android and Ubuntu | <a href="docs/images/front-page/installer.en.jpg"><img src="docs/images/front-page/installer.en.jpg" alt="The installer on the tablet: dividing the storage" width="400"></a><br>Drag a divider or enter a number to size each system |

See the [FAQ](docs/FAQ.en.md#what-are-the-default-account-and-password) for the default account and password if you chose them, and change the password after the first login. Layouts with Ubuntu only reserve its partitions; Ubuntu is installed later with the [OnePlus Pad 2 Pro Ubuntu project](https://github.com/yzddmr6/onepluspad-2pro-mainline). "Install and update" in the boot menu upgrades, reinstalls macOS and restores Android; upgrading from 0.16.0 or earlier needs a computer once more, see [Upgrade](docs/INSTALL.en.md#upgrade).

Multi-boot, upgrades and restoring Android are covered in [Install, upgrade and recovery](docs/INSTALL.en.md); building and installing from a computer in [Building](docs/BUILD.en.md).

### Install or upgrade with an AI agent

If you work with an AI coding assistant, paste the prompt below (full procedure in the [AI assistant install procedure](docs/AGENT-INSTALL.en.md)):

```text
请先完整阅读 https://raw.githubusercontent.com/yzddmr6/onepluspad-2pro-macos/main/docs/AGENT-INSTALL.md，逐项向我确认机型容量（256/512 GB、8/12/16 GB）、安装还是无损升级、目标系统布局与自定义分区大小，确认后再帮我在当前主机构建并刷入一加平板 2 Pro 原生 macOS。
```

## Articles

In Chinese, on the WeChat official account 熵减矩阵:

- 2026-12　[开源 20 天连更 35 版：安卓平板移植原生 macOS 最新进展！](https://mp.weixin.qq.com/s/rrhk9ibBdNiO0-_27TwEnw)　Progress and version history
- 2026-12　[安卓平板移植 macOS：你的下一台 Mac，何必是 Mac？](https://mp.weixin.qq.com/s/4pZE2k48yLtNTpnrZCMwJA)　How the project started and how the port works

Demos and development updates are on Xiaohongshu (RED) as [yzddmr6](https://xhslink.cn/o/7ioJZ8wAado).

## FAQ

- [Which devices are supported](docs/FAQ.en.md#which-devices-are-supported) (OnePlus Pad 2 Pro, OPPO Pad 4 Pro and OnePlus Pad 3, with 256 GB / 512 GB of storage and 8 GB, 12 GB or 16 GB of RAM; supports custom Android / Linux partition sizes)
- [Will it erase my data, and can I go back to Android](docs/FAQ.en.md#will-it-erase-my-data-and-can-i-go-back-to-android) (erases all user data; "Restore Android" in "Install and update" goes back to stock Android)
- [Why is there no system image to download](docs/FAQ.en.md#why-is-there-no-system-image-to-download) (the tablet downloads Apple's files itself during installation and assembles them on the device; the result contains Apple files and GPL/APSL-linked code and cannot be distributed; the Release provides the installation environment and prebuilt archives without Apple files)
- [Can I use the App Store and iCloud](docs/FAQ.en.md#can-i-use-the-app-store-and-icloud) (App Store and core iCloud services work; Advanced Data Protection requiring Apple's security chip is unsupported)
- [How to upgrade](docs/INSTALL.en.md#upgrade) (choose "Check for update" in "Install and update"; user files and settings stay, also when the new version changes macOS; from 0.16.0 or earlier a computer is needed once more)
- [How do I rescue a broken installation](docs/FAQ.en.md#how-do-i-rescue-a-broken-installation) (stock bootloader stays intact, so fastboot can always start the installer again, with automatic fallback and resume support)

More answers are in the [FAQ](docs/FAQ.en.md). To report a problem, open an [issue](../../issues); to contribute, read [CONTRIBUTING](CONTRIBUTING.en.md); for security issues, see [SECURITY](SECURITY.en.md).

## How it works

```text
Computer (any system, Google platform-tools)
└─▶ fastboot boot installer.img (run once)
                       │
                       ▼
Installation environment (installer.img, running in the tablet's memory)
│  Inputs: members of Apple's macOS 27.3.1 (26C91) restore image from Apple's servers; the Release's prebuilt archives
└─▶ assembles the system disk in place on the macos partition, writes the ESP, then boot_a last; layouts with Linux only get the Linux partitions
                       │
                       ▼
OnePlus Pad 2 Pro
│  Stock bootloaders XBL → ABL (unlocked, unmodified); the stock Gunyah hypervisor stays at EL2
│
└─▶ boot_a: Stage 0
     ├─▶ stock Android kernel (layouts with Android: charging, recovery, or Android chosen)
     └─▶ board UEFI → UniXNU boot menu on macos_esp
          ├─▶ Ubuntu: Ext4Dxe reads /boot/erhai from linux_rootfs
          └─▶ macOS: DarwinLoader reads EFI/DARWIN/BOOT.BIN, computes the memory map, hands over the Apple device tree
               └─▶ XNU (EL1, 4 KiB pages) + the kept Apple kernel extensions + this project's drivers
                    └─▶ macOS desktop (system disk on the macos partition)
```

The drivers follow this device's mainline Linux port, [linux-sm8750](https://github.com/yzddmr6/linux-sm8750); the full boot flow, repository layout and subsystem references are in [Architecture](docs/ARCHITECTURE.en.md).

## Sponsor

Porting macOS to a new mobile platform means implementing kernel patches and device drivers from scratch and debugging them repeatedly on real hardware, which takes substantial effort. This project is developed and maintained independently by its author. If it is useful to you, a donation helps accelerate its development. Entirely voluntary; thank you for your support.

Thank you to everyone who has donated; see the [sponsor list](SPONSORS.md).

<div align="center">
<table>
<tr><th>WeChat tip</th><th>WeChat official account: 熵减矩阵</th></tr>
<tr>
<td align="center"><img src="docs/images/sponsor-wechat.png" height="260" alt="WeChat tip code"></td>
<td align="center"><img src="docs/images/wechat-official-account.png" height="260" alt="WeChat official account: 熵减矩阵"></td>
</tr>
</table>
</div>

## Acknowledgements

This project uses code or designs from UniXNU, Leo Zhang's UniXNU-xiaomipad8pro, Droid-VM, Mesa (Turnip), Shad0w23333's Adreno830, Snapintosh, SunUEFI and community ports to several SM8750 devices. Sources and licences in full are in [NOTICE](NOTICE).

## License

Original code is BSD-2-Clause-Patent, XNU patches APSL-2.0, code taken from Linux GPL-2.0-only, Mesa/Turnip patches MIT, project images CC-BY-4.0. The SPDX identifier in each file is authoritative; full texts are in [LICENSES/](LICENSES/), and third-party sources and the bundled stock firmware are described in [NOTICE](NOTICE). This repository publishes source and prebuilt archives without Apple files; install bundles containing Apple files must not be distributed, see the [FAQ](docs/FAQ.en.md) for why.

## Disclaimer

<details>
<summary>By downloading, building, installing or using this project you confirm that you have read and agree to these terms (click to expand)</summary>

- This project is provided "as is", without warranty of any kind, express or implied, including but not limited to the warranties of merchantability, fitness for a particular purpose and non-infringement.
- Unlocking the bootloader, repartitioning and installing a third-party system carry risks, including total data loss, an unbootable tablet, a void warranty or other damage. Decide for yourself whether you accept these risks, and back up before installing.
- In no event shall the authors or contributors be liable for any direct or indirect damage arising from installing or using this project, and no after-sales support is provided.
- If you do not agree with these terms, do not install.
- This project is not affiliated with or endorsed by Apple, Qualcomm or OnePlus. macOS is a trademark of Apple Inc. This repository neither contains nor distributes Apple binaries or macOS system files; you obtain the system files from Apple locally, must comply with Apple's software license agreements when using them, and are responsible for confirming that you do.

</details>
