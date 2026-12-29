<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 安装、升级与恢复

[English](INSTALL.en.md)

安装在平板上完成：电脑只运行一条 `fastboot boot installer.img`，之后在平板的触控界面上选布局、连 Wi‑Fi、确认，平板自己从 Apple 和本仓的 Release 下载文件、组装系统盘并写盘。本页按顺序讲：准备、安装、装好以后、升级、多系统、恢复，最后是出错时怎么办。

想在电脑上构建安装包、从电脑安装的开发者，见[构建](BUILD.md)。

> [!CAUTION]
> 全新安装会清空平板上 Android、Linux 和 macOS 的全部用户数据。安装器只备份分区表和启动分区，不备份你的文件。请先自己备份。

## 准备

### 平板

| 项目 | 要求 |
| --- | --- |
| 型号 | 一加平板 2 Pro（OPD2413）、OPPO Pad 4 Pro（OPD2409）或 OnePlus Pad 3（OPD2415）。刷了海外版 OxygenOS、项目号变为 24976 的 OPD2413 也可以。三个型号用同一个 `installer.img`，安装器从分区表认出型号，不用另外选 |
| 内存与存储 | 8 GB、12 GB 或 16 GB 内存，256 GB 或 512 GB 存储 |
| Bootloader | 已解锁 |
| 活动槽 | A。`fastboot getvar current-slot` 显示 `a` |
| 原厂系统 | 开发和测试用 ColorOS 16 `OPD2413_11.C.34_1340_202607031844`，随仓的原厂固件也取自这个更新包；在 ColorOS 15（`A.25`）上也装成过。不要升级到 ColorOS 17，原因见[不要接收 Android 的系统更新](#不要接收-android-的系统更新) |
| 电量 | 不低于 30%，或接着充电器。电量低于 30% 又没接充电器时，安装器不开始写盘 |

不需要先装 Ubuntu。解锁 Bootloader 本身会清空平板，请在解锁之前备份；本项目不讲解锁方法。已经升级到 ColorOS 17 的平板，先确认还能进入 bootloader fastboot（见[进入 fastboot](#进入-fastboot)）。

安装之前活动槽是 B 时（接收过系统更新的平板常见），不要用 `fastboot --set-active=a` 切换：A 槽的启动分区还是旧版 Android 的，和已经更新的系统不匹配，装好后菜单里的 Android 启动不了。请在 B 槽的原厂系统里，从“设置 → 软件更新 → 本地安装”安装同一版本的完整系统包，系统会写入 A 槽并从 A 槽重启。确认 `current-slot` 为 `a` 后再开始。装好以后活动槽变成 B 的，见[常见问题](FAQ.md#开机停在-fastboot或者没有启动菜单直接进了-android)。

### 电脑、网络和充电器

| 项目 | 要求 |
| --- | --- |
| 电脑 | Windows、macOS 或 Linux 都可以，只用来运行一次 `fastboot boot` |
| 程序 | Google 的 [Android SDK Platform-Tools](https://developer.android.com/tools/releases/platform-tools)，其中的 `fastboot` |
| 连接 | 一根 USB-C 数据线 |
| 网络 | 一个能上网的 Wi‑Fi（开放、WPA2 或 WPA3 个人网络）。平板从 GitHub（`github.com`、`objects.githubusercontent.com`）下载本版的预构建包和 `installer.img`，约 110 MiB；从 Apple 下载系统文件（`updates.cdn-apple.com`）和它们的解密密钥（`wkms-public.apple.com`），约 13 GiB。Wi‑Fi 屏上会写明这次要下载多少。访问不了 GitHub 的网络，见[平板连不上 GitHub 或下载很慢](FAQ.md#平板连不上-github-或下载很慢怎么办) |
| 充电器 | 安装过程中一直接着 |

### 进入 fastboot

安装和恢复都从 bootloader fastboot 开始，不能用 fastbootd。进入方法：

- 平板在 Android 里：打开 USB 调试后在电脑上运行 `adb reboot bootloader`，或者用解锁 Bootloader 时进入 fastboot 的方法；
- 平板在 Ubuntu 里：运行 `sudo reboot bootloader`；
- 已装本项目的 macOS：开机时按住音量键打开启动菜单，选 `Fastboot`；
- 任何状态下（包括开机循环、没有反应）：同时按住电源键和音量下键约 10 秒，屏幕出现 fastboot 界面后松开。

连上电脑后核对（`fastboot getvar` 的结果打印在标准错误上）：

```sh
fastboot devices
fastboot -s SERIAL getvar is-userspace 2>&1
fastboot -s SERIAL getvar current-slot 2>&1
fastboot -s SERIAL getvar unlocked 2>&1
```

`SERIAL` 是 `fastboot devices` 第一列的序列号，下文的命令都把它换成你的序列号。三项应分别是 `is-userspace: no`（bootloader fastboot）、`current-slot: a`、`unlocked: yes`。显示 `is-userspace: yes` 时平板在 fastbootd，先运行 `fastboot -s SERIAL reboot bootloader`，再重新核对上面三项。

`fastboot devices` 没有输出，或者平板停在 fastboot、电脑却连不上时，换一根 USB 2.0 的数据线，或者换一个接口、一台电脑再试。

**如果 fastboot 界面一闪就回到 Android，请停止安装。** 即使电脑显示 `OKAY`，也只表示平板接受了重启请求。只有在 bootloader fastboot 里核对通过才能继续。不要在 fastbootd 里把 `installer.img` 刷入任何分区。

## 安装

### 启动安装环境

从本仓[最新 Release](https://github.com/yzddmr6/onepluspad-2pro-macos/releases/latest) 下载附件 `installer.img`，平板停在 fastboot、连上电脑后运行：

```sh
fastboot -s SERIAL boot installer.img
```

这条命令只把安装环境临时启动到内存里，不写平板。几秒后平板显示安装界面，之后可以拔掉数据线，接上充电器。电脑的事到这里就做完了。

`installer.img` 只装它所在 Release 的版本：它带着这一版其余预构建包的 SHA-256 清单，下载后逐个核对。

### 在平板上安装

界面是触控的，欢迎屏上的“English”或“中文”按钮切换界面语言。依次是：

1. **欢迎**：右边列出这台平板的型号、内存与存储、现有系统、电量和 Bootloader 状态，左边是“项目版本”。平板上还没装过本项目时，点“开始”；装过时，这里是几张选项卡，见[装好以后](#装好以后)。
2. **选择布局**：四种布局各一张卡片，条上按比例画出各系统的大小，见下面的[布局](#布局)。下面一行是“语言与地区”：简体中文 · 中国大陆、繁體中文 · 台灣、English · US、English · UK、日本語 · 日本、한국어 · 대한민국。它决定装好的系统的语言、区域和时区，也决定 Wi‑Fi 按哪个国家的规定工作。选好后点“继续”；想给各系统换个大小，先点“调整大小”。
3. **macOS 管理员**：填自己的用户名和密码（密码输两遍），或点“使用默认账户”，用公开的 `erhai` / `yzddmr6`。用户名以小写字母开头，只含小写字母、数字和下划线，最多 31 位。
4. **连接 Wi‑Fi**：左边是扫描到的网络，选一个，用屏幕键盘输入密码，点“连接”。连不上时显示“密码不对，请重新输入。”、“已连上，但没有拿到网络地址。”或“连接超时。”。
5. **确认安装**：琥珀色的“将清空”列出要清空的内容，“保留”列出不动的内容，下面是各系统分到的大小和“预计约 N 分钟”；含 Linux 的布局另有一行，写明 Ubuntu 只预留分区，之后用一加 Linux 项目安装。看清楚后**按住“按住 2 秒开始”两秒**，安装才开始；点“返回”可以回去改。
6. **安装中**：左边是百分比、剩余时间、进度条，以及电量和有没有接电源，右边是各步骤：检查设备、分区、下载（带已下载、总量和速度）、组装系统盘、写入启动。安装期间请一直接着充电器，不要关机。下载太慢时点“更换网络或代理”：下载停下，回到 Wi‑Fi 屏；换好后再次确认，就接着装，已经下载的内容还能用。
7. **安装完成**：点“重启进入 macOS”，或等 10 秒自动重启。含 Linux 的布局在这里再提示一次 Ubuntu 之后用一加 Linux 项目安装。

装好的系统开机自动登录第 3 步的账户，界面语言按第 2 步选的地区。自动登录要求系统以可还原的形式保存密码，请不要用别处在用的密码。在“确认安装”之前什么都没写；停在某一屏 15 分钟不操作，平板会正常重启，回到原来的系统。

### 布局

安装器默认把 Android 的 `userdata` 缩到 16 GiB；含 Linux 的布局把剩下的空间在 Linux 和 macOS 之间对半分。

| 布局 | 装的系统 | 512 GB 机型 | 256 GB 机型 |
| --- | --- | --- | --- |
| macOS | 只有 macOS（`userdata` 留 16 GiB 占位） | macOS 约 443 GiB | macOS 约 201 GiB |
| Android + macOS | 原厂 Android 和 macOS | Android 16 GiB，macOS 约 443 GiB | Android 16 GiB，macOS 约 201 GiB |
| Ubuntu + macOS | macOS，为 Ubuntu 预留分区 | Linux 系统 60 GiB、数据约 162 GiB，macOS 约 221 GiB | Linux 系统 60 GiB、数据约 41 GiB，macOS 约 100 GiB |
| Android + Ubuntu + macOS | 原厂 Android 和 macOS，为 Ubuntu 预留分区 | Android 16 GiB，Linux 同上一行，macOS 约 221 GiB | Android 16 GiB，Linux 同上一行，macOS 约 100 GiB |

macOS 一栏是系统盘的大小；另有 1 GiB 的 `macos_esp` 和 8 MiB 的 `macos_nvram`。含 Ubuntu 的布局只留出 Ubuntu 的分区，见[含 Linux 的布局：Ubuntu](#含-linux-的布局ubuntu)。

表里是默认值，全新安装时可以改。在平板上点“调整大小”，拖动条上的分隔条，或选一个系统再输入数字，其余归 macOS。Android 至少 16 GiB，Ubuntu 至少 61 GiB，macOS 至少 64 GiB；以后要在平板上[换 macOS 版本](#换-macos-版本)，建议留 100 GiB 以上。再次全新安装时，布局不变就从现有的大小开始。更新和“重装 macOS”不改分区。电脑路线用 `--android-gib` 和 `--linux-gib`，见[构建](BUILD.md#容量与分区)。

### 会写哪些分区

| 分区 | 全新安装时 |
| --- | --- |
| 分区表 | `userdata` 之后的空间重新划分：含 Linux 时建 `linux_rootfs`（60 GiB）和 `linux_data`；然后是 `macos_esp`（1 GiB）、`macos_nvram`（8 MiB）和 `macos` |
| `userdata`、`metadata` | 擦除。`userdata` 缩到 16 GiB 或选定的大小 |
| `macos_esp` | 格式化为 FAT32，写入启动文件、本机身份、传感器校准包、安装环境和安装器的备份（见[恢复](#恢复)） |
| `macos_nvram` | 清零 |
| `macos` | 在分区上直接组装系统盘 |
| `linux_rootfs`、`linux_data` | 含 Linux 的布局：重新建立并擦除，原有的 Ubuntu 数据会丢失；不写入系统 |
| `boot_a` | 最后写入，写完整分区读回核对；随后在它所在磁盘的分区表里标记为“启动成功”，只改 `boot_a` 这一项的 A/B 属性位和校验值，改之前的扇区存进 ESP |
| `init_boot_a`、`vendor_boot_a` | 不写。含 Android 的布局要求它们是原厂内容，否则拒绝安装 |
| 原厂引导程序和固件（xbl、abl、tz、hyp、aop、devcfg、uefi）、Android 系统分区、B 槽、vbmeta、persist 和校准分区、dtbo、recovery、misc | 不写 |

写盘之前，安装器把分区表和 A 槽的 `boot_a`、`init_boot_a`、`vendor_boot_a` 备份到 ESP 的 `EFI/erhai-installer/backup/`，“恢复 Android”用它。同一处的 `bootloader/` 目录另存这台平板自己的 `abl_a`、`abl_b`、`engineering_cdt_a`、`engineering_cdt_b`，只备份，安装器不写这几个分区，也不提供把它们写回的操作。以后再安装时保留第一次的备份；其间重新装过 Android 的，换成现在这份 Android 的。

### 中途断电或复位

`boot_a` 是最后一步才写的。在那之前断电、复位或强制重启，平板会启动 `boot_a` 里原来的系统，它可能起不来；正在写 `boot_a` 时断电，平板不能从它启动，处理方法相同。安装做到哪一步记在 ESP 的 `EFI/erhai-installer/state.json` 里。这时：

1. [进入 fastboot](#进入-fastboot)，再运行一次 `fastboot -s SERIAL boot installer.img`；
2. 欢迎屏的第一项就是中断的那个操作，选它，再走一遍后面的屏，按住开始；
3. 安装器核对分区表和上次计划的一致后，从中断的地方接着做，已经做完的步骤不重做。布局屏已选好上次的布局和地区；改选地区会重新组装系统盘，改选布局则从头安装。

“macOS 管理员”屏不记得上次填的账户，要重新填；点“使用默认账户”，装好的就是默认账户。上次或这次填了自己的账户，也会重新组装系统盘。重新组装时，上次还没组装完的沿用已下载的文件，已经组装完的要重新下载约 13 GiB。

如果欢迎屏没有出现中断的操作（刚改完分区表、ESP 还没建好时中断），选原来的操作重新开始。

## 装好以后

- **开机**：只装 macOS 的布局直接进 macOS；多系统布局显示启动菜单，5 秒后进 macOS。
- **账户**：自动登录安装时设置的账户，它是管理员。用了默认账户的，请在“终端”里运行 `passwd` 改掉密码。以后想换用另一个账户，先在“用户与群组”里新建管理员并确认能登录，再删旧账户：旧账户的个人文件夹会一起删掉，自动登录、辅助功能键盘和输入法要在新账户里重新设置。
- **核对版本**：在“终端”里运行 `sw_vers`，`ProductVersion` 应为 `27.3.1`，`BuildVersion` 应为 `26C91`；运行 `ioreg -p IODeviceTree -n chosen -r -l | grep system-firmware-version`，显示本项目的版本号和 12 位提交号。
- **安装与更新**：启动菜单里多了一项“安装与更新”。它从 ESP 启动同一个安装环境，不用电脑。欢迎屏上有这几项（只列出这台平板能用的）：

| 选项 | 做什么 |
| --- | --- |
| 更新到 N | 数据全部保留，只换启动文件和内核。见[升级](#升级) |
| 重装 macOS | 清空 macOS，Android 和 Ubuntu 不动。见[只重装 macOS](#只重装-macos) |
| 全新安装 | 重新选择布局，清空 Android、Ubuntu 和 macOS 的全部数据 |
| 恢复 Android | 移除 macOS，回到原厂 Android 布局。见[恢复 Android](#恢复-android) |

`fastboot boot installer.img` 启动的安装环境也是同样的选项。

下面的“检查新版本”按钮查找更新的版本，见[升级](#升级)。上次的安装没有做完时不显示它，先选第一项把那次做完。

## 升级

### 在平板上更新

macOS 上的文件和设置都保留。怎么更新，看平板现在的版本：

| 情况 | 怎么做 |
| --- | --- |
| 从 0.16.0 或更早的版本更新 | 还要用一次电脑：对新版本的 `installer.img` 运行 `fastboot boot`，选“更新到 N”，连 Wi‑Fi，按住开始 |
| 从 0.17.0 或更新的版本更新 | 只用平板，按下面三步 |
| 新版本换了 macOS 版本 | 同上，但要下载约 13 GiB，还要有空闲空间，见[换 macOS 版本](#换-macos-版本) |

启动菜单里没有“安装与更新”的（从电脑安装，还没有在平板上更新过），也用一次电脑，之后就只用平板。

在平板上更新：

1. 从启动菜单进“安装与更新”，点“检查新版本”，没有联网时先连 Wi‑Fi。只装 macOS 的布局，开机时按住音量键打开菜单，或者在 macOS 里运行 `sudo boot-switch next menu`。
2. 有新版本时显示“更新安装环境到 N”，按住开始。平板下载新版本的 `installer.img`（96 MiB），核对后写进 ESP，换掉原来的安装环境。这一步不碰 macOS、Android、Ubuntu 和 `boot_a`；中途断网或断电，原来的安装环境照常能用，再做一次就从断开处接着下载。ESP 上放不下时不写，屏幕写明要多少、还剩多少。
3. 点“重启”，平板停在启动菜单，再选“安装与更新”，这时启动的是新版本的安装环境。选“更新到 N”，按住开始。没有选时，平板过一会儿照常启动默认系统，以后随时可以从启动菜单进去做这一步。

macOS 版本不变时，“更新到 N”只下载内核集合要用的那一个 Apple 文件和本版的预构建包，一共约 45 MiB；ESP 上还没有这一版的安装环境时再加 `installer.img`（96 MiB）。然后在内存里重新生成启动载荷：

| 内容 | 更新时 |
| --- | --- |
| ESP 上的 `BOOT.BIN`、`UniXNU.efi` | 旧的先留作 `BOOT.PREV.BIN`、`UniXNU.prev.efi`，再写入新的 |
| ESP 上的 `VERSION`、`Ext4Dxe.efi`、安装环境 | 换成新的 |
| `boot_a` | 与新版本相同时不动；不同时写入新的并读回核对，失败时恢复原来的 `boot_a` 和 ESP 文件。两种情况都标记为“启动成功”，同全新安装 |
| 菜单配置、本机身份、传感器校准包 | 保留 |
| macOS 的系统和你的文件、设置，Android、Ubuntu、分区布局 | 不动 |
| iBoot 系统容器（`macos` 分区上，不含你的文件） | 缺 iSCPreboot 卷时补上 |

项目自己的组件（图形驱动、Wi‑Fi 和蓝牙服务、相机应用、命令行工具、外设固件）都在 `BOOT.BIN` 里，所以更新会一起换掉它们，见[架构](ARCHITECTURE.md#项目映像)。新版本连续启动失败时，启动固件自动改用上一版的 `BOOT.PREV.BIN`。

macOS 的系统和数据不动，已有的账户、密码和文件都保持原样。从 0.14.x 或更早版本更新上来、又在“用户与群组”里另建过管理员的，安装时建的账户仍通不过“查找我的 Mac”和“仍要打开”的密码验证，在“终端”里用那个管理员补上即可：`sysadminctl -secureTokenOn 安装时建的账户 -password - -adminUser 那个管理员 -adminPassword -`。

新的启动载荷用 ESP 上的系统扫描结果（`EFI/DARWIN/scan/`）生成。用本页的平板安装器装的系统都有；从电脑安装的系统，要用 0.16.0 或更新的版本从电脑安装或升级过才有。没有时，“更新”会像[换 macOS 版本](#换-macos-版本)那样把系统重新装到磁盘上。

### 只重装 macOS

“重装 macOS”保留 Android 和 Ubuntu 连同数据，按已装的布局重写 macOS 的系统盘、ESP 上的启动文件和 NVRAM，**macOS 上的文件和设置都会清空**。分区表不改；ESP 上的本机身份、菜单配置和 `EFI/erhai-installer/` 保留。布局屏只给出已装的布局，可以重新选语言与地区。

### 换 macOS 版本

带来另一个 macOS 版本的新版本，“更新到 N”会连 macOS 一起换，你的文件、账户、应用和设置都保留。欢迎屏写明前后两个版本，例如 `macOS 27.3 (26C62) → 27.3.1 (26C91)，需要两段各 24 GiB 的空闲空间`。

- **空间**：新系统在 macOS 分区的空闲空间里组装，要两段各 24 GiB，每段都要连续。没有时安装器在写盘之前停下，写明空闲多少、最大的两段多大。总量不够，在 macOS 里腾出空间，或者用电脑上的 `tools/install update` 升级；总量够、只是没有这么长的连续空间，用电脑升级。电脑升级要约 20 GiB，不必连续，见[构建：从电脑升级](BUILD.md#从电脑升级)。
- **下载**：约 13 GiB，与安装时的系统文件相同。
- **中途停下**：新系统先写全，它的元数据和存储位图读回核对，最后一次写入才切换过去；在那之前已装的 macOS 保持原样。在那之前停下，平板照常启动旧的 macOS，再选一次“更新到 N”；如果停在下载或组装时，在 macOS 启动之前从启动菜单选“安装与更新”，已经下载的内容还能用，macOS 运行过、或者新系统已经开始往它的位置写，就要重新下载。在那之后停下，从启动菜单选“安装与更新”，再选“更新到 N”，只剩启动文件要做完。
- **回退**：对旧版本的 `installer.img` 运行 `fastboot boot`，选“更新到 N”，用同样的办法换回旧的 macOS。0.16.0 之前的版本在平板上做不到，用它们的安装包和同版本的 `tools/install` 在电脑上运行 `update`。文件都保留，但新 macOS 的应用升级过的数据（如照片、邮件的资料库）在旧版本里可能打不开，先做好备份。

## 多系统

### 启动菜单

多系统布局开机显示 UniXNU 启动菜单，倒计时 5 秒后进默认系统（装好时是 macOS）。点一下就启动那一项，也可以用音量键移动、电源键确认；菜单里还有“安装与更新”、`Restart`、`Power off` 和 `Fastboot`。只装 macOS 的布局开机直接进 macOS，开机时按住音量键可以打开菜单。

要改默认系统，从启动菜单进入「安装与更新」，在「这台平板」的「默认系统」一栏点选其他系统即可保存。当前默认项会高亮显示。安装完成且启动菜单检测到至少两个可用系统时才显示这一栏。

在 Ubuntu 里可以用 `boot-switch list` 查看、用 `sudo boot-switch default macos|linux|android` 修改默认系统。倒计时是 ESP 上 `EFI/UniXNU/unixnu.toml` 里 `[boot]` 段的 `timeout`（秒，0 为不停留），要改就在 Ubuntu 里挂载 `/dev/disk/by-partlabel/macos_esp` 后编辑；更新会保留这个文件。macOS 看不到这个分区，改倒计时仍需 Ubuntu。

### 在系统里切换

在 macOS 或 Ubuntu 里运行：

```sh
sudo boot-switch next linux
```

把 `linux` 换成 `macos`、`android` 或 `menu`（停在菜单）。这条命令在 PMIC 里记下一次性的启动请求后立即重启，加 `--no-reboot` 则等你自己重启。它不写 `boot_a`。macOS 的状态栏面板里也有重启到 Ubuntu 或 Android 的按钮。

### 含 Linux 的布局：Ubuntu

含 Ubuntu 的布局，安装器只按布局建好 `linux_rootfs`（60 GiB）和 `linux_data`，不往里写内容。Ubuntu 之后用[一加平板 2 Pro 的 Ubuntu 项目](https://github.com/yzddmr6/onepluspad-2pro-mainline)安装进这两个分区；在电脑上手工装入的做法见[构建：装入 Ubuntu](BUILD.md#含-linux-的布局装入-ubuntu)。装入时不要写 `boot_a`，那里是本项目的启动程序。

`linux_rootfs` 的 `/boot/erhai/` 里有内核、initrd、设备树和命令行时，启动菜单才列出 Ubuntu。分区还空着时菜单里没有这一项，自动启动和启动失败后的回退也不会选它。重装 macOS 不动这两个分区。

### 不要接收 Android 的系统更新

含 Android 的布局装好后，不要在原厂 Android 里安装 ColorOS 更新。虚拟 A/B 更新会把新系统写进 A 槽的动态分区，菜单里的 Android 随之无法启动；之后的更新还可能改写 `boot_a`，启动菜单会消失。

也不要升级到 ColorOS 17。社区反馈它的 bootloader 进不了 fastboot，而本项目的安装和恢复都从 fastboot 开始；还没解锁 Bootloader 时升级上去，就再也无法解锁。

## 恢复

本项目不改动原厂引导程序。用电脑恢复时，先按[进入 fastboot](#进入-fastboot)一节核对平板状态，确认在 bootloader fastboot 下再运行 `fastboot -s SERIAL boot installer.img`。

### 平板开不了机

- **macOS 连续两次起不来**：启动固件先改用上一版的 `BOOT.PREV.BIN`；仍然失败时停在启动菜单，提示 `macOS failed twice in a row; Install and update selected`，选中“安装与更新”，空闲一会儿后自动启动它。在安装环境里可以选“重装 macOS”或“恢复 Android”，也可以在菜单里选别的系统。
- **进不了菜单**：长按电源键强制重启，[进入 fastboot](#进入-fastboot)，运行 `fastboot -s SERIAL boot installer.img`，在欢迎屏选要做的操作。
- **停在 fastboot，`fastboot boot` 报 `Load Error`，或者没有启动菜单、直接进了 Android**：先让引导程序重新启动 A 槽，见[常见问题](FAQ.md#开机停在-fastboot或者没有启动菜单直接进了-android)。
- **安装或更新中途停下**：见[中途断电或复位](#中途断电或复位)。

**不要自己擦除 `boot_a`**：这台平板的 ABL 在 `boot_a` 没有 AVB 尾部时拒绝 `fastboot boot`（`Load Error`），安装环境就启动不了。

### 恢复 Android

在安装环境的欢迎屏选“恢复 Android”，确认屏写着“将清空：这台平板上的全部数据”，按住开始。不需要 Wi‑Fi。安装器核对 ESP 上的备份属于这台平板和这块磁盘，先刷回原厂的 `init_boot_a`、`vendor_boot_a`、`boot_a`，再还原第一次安装前的分区表（备份的那份已经含有 macOS 分区时，还原成原厂分区表），擦除 `userdata` 和 `metadata`，然后重启进入 Android，重新走一遍 Android 的开机设置。Android 现在在 B 槽时不写启动分区，B 槽里的本来就是配套的；完成后平板停在 fastboot，按屏幕上的两条命令从电脑切到 B 槽。已擦掉的 Android 文件和之前的 Linux、macOS 都找不回来。Bootloader 保持解锁。

只有 ESP 上有安装器备份时才有这一项。用电脑安装的平板，备份在电脑的 `--work` 目录里，用 `tools/install restore-android` 恢复，见[构建：恢复 Android](BUILD.md#从电脑恢复-android)。

## 出错时

### 出错屏

安装器出错就停下，显示“安装没有完成”：

- **停在**：出错的那一步（检查设备、分区、下载、组装系统盘或写入启动）；
- 一行原因，例如电量不够时的 `Battery at 20% and not charging: connect a charger (at least 30% without one)`，下载失败时的 `HTTP 404 …`；
- 去哪里提 Issue，带有这次错误的日志已经存进 ESP 时还写明日志文件 `EFI/erhai-installer/install.log`；
- “重试”回到确认屏，再按住开始就从停下的地方接着做（需要联网而网络断了时回到 Wi‑Fi 屏）；“关机”关掉平板。

网络和电量这类原因，处理后点“重试”即可。报 `macos_esp is read-only` 时也点“重试”：安装器第一次写 ESP 之前会修复它损坏的文件系统。“检查设备”一步报 `Only active slot A is supported`、`Unlock the tablet before installation` 时，按[平板](#平板)的要求处理；报分区表认不出来时，什么都没写，不要自己改分区表，提 Issue。报 `Android is in slot B` 或 `Android has not finished a system update` 时，见[常见问题](FAQ.md#安装器说-android-在-b-槽或者系统更新没有完成)。

### 提 Issue

在 [GitHub Issues](https://github.com/yzddmr6/onepluspad-2pro-macos/issues) 提 Issue，写上出错屏的“停在”和原因（拍下出错屏最方便），并附上日志 `EFI/erhai-installer/install.log`。它在 `macos_esp` 分区里，每一步开始、出错和完成时都会更新。含 Ubuntu 的布局可以在 Ubuntu 里读到：

```sh
sudo mount -o ro /dev/disk/by-partlabel/macos_esp /mnt
cp /mnt/EFI/erhai-installer/install.log ~/
sudo umount /mnt
```

出错屏没有写日志文件时，日志没有存下来：ESP 还没建好，或者写不进去；那里已有的日志里没有这次的错误。把屏幕上的原因写进 Issue。更多日志的取法见[怎么取日志](FAQ.md#怎么取日志)。
