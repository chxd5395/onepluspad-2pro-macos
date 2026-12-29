<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 常见问题

[English](FAQ.en.md)

## 支持哪些机型

支持三个型号：一加平板 2 Pro（OPD2413）、OPPO Pad 4 Pro（OPD2409）和 OnePlus Pad 3（OPD2415），8 GB、12 GB 和 16 GB 内存、256 GB 和 512 GB 存储都可以装。刷了海外版 OxygenOS 的 OPD2413（项目号 24976）也能装。要求的完整清单见[准备](INSTALL.md#准备)。

三个型号是同一块主板，用同一个 `installer.img`，安装器从平板读出型号、容量和内存，不用另外选择。电脑路线构建时，OPD2409 加 `--model opd2409`，OPD2415 加 `--model opd2415`。装好以后，“关于本机”里的机型名在三个型号上都是 OnePlus Pad 2 Pro。

安装器怎么认型号：项目号跟着刷入的 Android 版本走（刷了海外版 OxygenOS 的 OPD2413 也报 24976），不能用来区分型号；原厂分区表里 `super` 分区的结束位置各型号不同，在系统里更新不会改它，安装器按它认型号，再核对项目号是不是这个型号的。平板上安装时，欢迎屏的“型号”一行就是认出的型号。电脑路线的安装包按型号构建，型号不符时安装器拒绝并提示该加的 `--model`。

有的一加平板 2 Pro 带着 OPD2409 的分区表，安装器把它认成 OPPO Pad 4 Pro，可以照常安装。两个型号的其余参数和固件相同，差别只在显示的型号名。

| 型号 | 项目号 | `super` 结束扇区 |
| --- | --- | --- |
| 一加平板 2 Pro（OPD2413） | 24926、24976 | 3617585 |
| OPPO Pad 4 Pro（OPD2409） | 24924、24926、24976 | 3643623 |
| OnePlus Pad 3（OPD2415） | 24976、24926 | 3228633 |

例外是从电脑刷过另一型号整包的平板：有一台 OPD2415 刷过国行 OPD2413 的系统，再刷回 OxygenOS，分区表仍是 OPD2413 的（#572）。安装器会把它认成 OPD2413。分区按实际的分区表处理，不会写错位置；差别是 Wi‑Fi 会用 OPD2413 的射频板级文件，信号可能受影响。在一台 OPD2415 的原厂 Android 上实测过一次（5 GHz，信号较弱处，两份文件各 10 次），没有测到稳定的差别，但还不能下结论：用 OPD2413 的文件时下行低 4.3%，约 95% 的置信区间是 −16.8% 到 +7.8%。

安装器只认这几种机型和它们的原厂分区表，别的设备都会被拒绝。别的 SM8750 设备也不能直接装：代码把芯片通用的部分和每块板子的部分分开了，移植到别的设备要写这块板子的参数和驱动，见[架构](ARCHITECTURE.md)和[参与贡献](../CONTRIBUTING.md)。

## 会清空数据吗，能装回 Android 吗

全新安装会清空 Android、Linux 和 macOS 的全部用户数据，安装器只备份分区表和启动分区，见[安装](INSTALL.md#安装)。

能装回原厂 Android：安装器把备份存在 ESP 上，在安装环境里选“恢复 Android”，会再擦一次 Android 数据，见[恢复 Android](INSTALL.md#恢复-android)。Bootloader 保持解锁。从电脑安装的平板用电脑上 `--work` 里的备份运行 `tools/install restore-android`。

## 为什么不提供系统镜像下载

本项目只发布源码、安装环境 `installer.img` 和不含 Apple 文件的预构建包。Apple 的文件由平板在安装时自己从 Apple 的服务器下载，内核集合、系统盘和启动载荷在平板上就地组装，所以没有可供下载的系统镜像。

组装出的系统（`BOOT.BIN`、内核集合和系统盘）不能分发：

- 它们含 Apple 的文件。macOS 的系统文件由你在本地从 Apple 获取，受 Apple 的软件许可协议约束；本仓库不包含、也不分发 Apple 的文件，是否符合 Apple 的许可由你自己确认。
- 它们把许可互不兼容的代码链在了一起。几个取自 Linux 的驱动是 GPL-2.0-only，编进内核集合后和 APSL-2.0 的 XNU、Apple 自己的内核扩展链接在一起，这样的组合不能再分发；具体文件列在 [NOTICE](../NOTICE)。

Release 的预构建包不含 Apple 文件，也没有和 Apple 内核扩展链接过；平板上的安装器和电脑路线的 `--prebuilt auto` 都用它。预构建包里有什么、怎样核对，见[架构](ARCHITECTURE.md#预构建包)。

## 没有 Linux 电脑能装吗

能。安装在平板上完成，电脑只运行一次 `fastboot boot installer.img`，Windows、macOS 和 Linux 上 Google 的 platform-tools 都可以，之后下载、组装和写盘都由平板自己做，见[安装](INSTALL.md#安装)。平板要连能上网的 Wi‑Fi。

只有电脑路线（预置文件、源码构建）要 x86_64 Linux，见[构建](BUILD.md)。

## 平板连不上 GitHub 或下载很慢怎么办

平板安装器自己联网下载：从 GitHub Releases 下载本版的预构建包和 `installer.img`（约 110 MiB），从 Apple 的服务器下载系统文件（约 13 GiB）。本项目不提供镜像，网络能否访问这些地址需要自己解决：

- 换一个能访问 GitHub 的网络，例如在路由器上配置了代理的网络，或开着代理的电脑、手机共享出来的热点；
- 或者在电脑、手机上运行代理软件并允许局域网连接，在安装器 Wi‑Fi 屏的“HTTP 代理（可选）”里填它的地址和端口（例如 `192.168.1.10:7890`），这次的所有下载都经过它。只支持 HTTP 代理，多数代理软件的 HTTP 端口或混合端口都可以。

检查更新失败时，提示下面有“更换网络或代理”：回到 Wi‑Fi 屏，连上后自动重新检查。下载开始以后也可以换：点进度屏上的“更换网络或代理”，回到 Wi‑Fi 屏。

网络没有提供 DNS 时，Wi‑Fi 屏会直接提示。按 IP 地址填写的 HTTP 代理由代理解析域名，这时平板不需要 DNS。

## 能用 App Store 和 iCloud 吗

可以。Apple 账户、App Store 和基础 iCloud 服务（推送、日历、查找、iCloud 云盘等）都能用。平板没有 Apple 的安全芯片，依赖它的 iCloud 高级数据保护和 FileVault 不支持。

系统在线更新不能用：系统是安装时按固定的 macOS 版本组装的。本项目换 macOS 版本时，新版本安装环境里的“更新”会连 macOS 一起换并保留数据，见[换 macOS 版本](INSTALL.md#换-macos-版本)。所以系统也不再用红点和通知提示有新的 macOS；XProtect 等安全数据照常在后台更新。

应用可以从开发者的网站下载 arm64 版本安装，包括只有 ad-hoc 签名的应用。x86 应用不能运行。App Store 里“为 iPhone 设计”和“为 iPad 设计”的应用能下载但打不开：它们带有 Apple 的加密，解开它的密钥只在 Apple 芯片里。

## App 加不进“辅助功能”权限怎么办

这是 macOS 27.3 的新规则，Mac 上也一样：没有 Apple 辅助技术资格的 app 请求这项权限时，系统不再弹窗，也不把它放进“辅助功能”列表。到“系统设置 → 隐私与安全性 → 系统与App保护覆盖”，点“+”，在“最近请求”里选这个 app 或者用“选取App…”找到它，再选“覆盖系统保护”。这样的 app 能看到和控制所有内容，只给信得过的。

## 能用时间机器备份吗

时间机器是系统自带的功能，本项目没有改动它，也没有停用它要用的服务。依赖它之前，先用不重要的数据备份、恢复一次。

- **备份到哪里**：局域网里的 SMB 共享（Mac 或 NAS），或者接在 USB-C 口的硬盘。
- **能恢复什么**：和 Apple 芯片的 Mac 一样，时间机器不恢复系统本身。系统用本项目的安装器重装，账户、应用和文件再用“迁移助理”从备份里取回。
- **什么时候需要**：在平板上选“更新”会保留 macOS 的用户数据；“重装 macOS”和“全新安装”会清空，之前先备份。

## “迁移助理”传完后每次开机都要求重启怎么办

从另一台 Mac 迁移时，数据传完先放在暂存区，重启之后才由系统搬到位。停在“重新启动”那一页时，先等几分钟，让它搬完，再按 Command-Q 退出这一页进入桌面。下一次开机还出现，在“终端”里运行下面这条命令，把输出附在 Issue 里：

```sh
grep -E 'SMShoveStep|systemmigrationd' /var/log/install.log | tail -n 200
```

有 `Shove failed` 的，说明数据没有搬成功。

## 默认账户和密码是什么

安装时可以设置自己的管理员账户；选“使用默认账户”时，账户是 `erhai`，密码 `yzddmr6`，也是管理员。开机跳过设置助理，自动登录进桌面。

用了默认账户的，装好以后请在“终端”里运行 `passwd` 改掉密码。电脑路线可以在构建时用 `--recipe` 换成自己的账户设置，见[构建说明](BUILD.md#自定义账户与文件)。构建输出和安装包里有账户数据，请留在自己的电脑上。

## 装坏了怎么救

安装器出错就停下，写盘之前已经把分区表和启动分区备份到 ESP 上。本项目不改动原厂引导程序：按[进入 fastboot](INSTALL.md#进入-fastboot)核对后，可以再运行一次 `fastboot boot installer.img`，中断的安装从停下的地方接着做。按平板现在的状态，在[恢复](INSTALL.md#恢复)里找对应的一节；出错屏怎么看见[出错时](INSTALL.md#出错时)。自己解决不了时，带上出错屏的原因和 `EFI/erhai-installer/install.log` 提 Issue，见[怎么取日志](#怎么取日志)。

## 开机停在 fastboot，或者没有启动菜单、直接进了 Android

启动菜单在 A 槽的 `boot_a` 里，引导程序不启动 A 槽时就看不到它。[进入 fastboot](INSTALL.md#进入-fastboot)，运行 `fastboot getvar current-slot` 和 `fastboot getvar slot-unbootable:a`：

- **当前是 `a`，`slot-unbootable:a` 是 `yes`**：平板停在 fastboot，`fastboot boot installer.img` 也报 `Load Error`。从电脑写 `boot_a` 会清掉 A 槽“启动成功”的标记，没有这个标记时引导程序只启动 A 槽 7 次。从 0.15.0 起安装器会处理：安装和更新的最后一步写上这个标记，写不上时会提示。
- **当前是 `b`**：每次开机直接进原厂 Android。有用户从启动菜单进过一次 Android 之后，活动槽就变成了 B。

已经装好 macOS 的平板，两种情况都这样恢复，数据和 `boot_a` 不受影响：

```sh
fastboot --set-active=a
fastboot reboot
```

第一种情况恢复后又能启动 7 次。布局里有 Android 的，从启动菜单进一次 Android 的桌面，它会写上“启动成功”的标记，之后不再计数；没有 Android 的，用 0.15.0 或更新的版本[更新](INSTALL.md#升级)一次，它会写上这个标记，数据保留。

## 安装器说 Android 在 B 槽，或者系统更新没有完成

- **`Android is in slot B`**：Android 现在在 B 槽，A 槽的启动分区是旧版本，装完后 Android 会黑屏。没有写入任何内容。请先启动 Android，用本地安装装一次同版本的完整包，让系统换到 A 槽，再来安装。
- **`Android has not finished a system update`**：Android 的系统更新还没完成，一部分还在 `userdata` 里，擦掉以后 Android 起不来。没有写入任何内容。请先启动 Android，等更新完成，再来安装。

两条只针对含 Android 的全新安装。macOS 布局、更新和“重装 macOS”不受影响；自制系统的 vbmeta 没有描述系统分区或者关了校验时，不作这个判断。“恢复 Android”不受第一条限制，见[恢复 Android](INSTALL.md#恢复-android)。

## 哪些不能用，有哪些限制

不能用：

- 依赖 Apple 安全芯片的 iCloud 高级数据保护（基础 iCloud 服务可用，见[上文](#能用-app-store-和-icloud-吗)）；
- 系统在线更新；
- FileVault 磁盘加密；
- x86 应用；
- App Store 里为 iPhone 和 iPad 设计的应用，原因见[上文](#能用-app-store-和-icloud-吗)。

已知限制：

- 睡眠时系统不在后台更新数据（Mac 上的“电能小憩”）：平板只在你按电源键、打开键盘盖、按键盘盖上的键、插上充电器，或到了应用、`pmset` 预约的时间时醒来。
- 外接显示器同时只能接一台；平板只有一个 USB-C 口，要同时接显示器、外设和充电，需要带供电的扩展坞。
- 用平板上的“屏幕共享”连接别的 Mac 时请选“标准”：“高性能”用 4:4:4 的视频，这块芯片只能解码 4:2:0，画面是黑的。
- 没有 Ubuntu 时，可以从「安装与更新」修改默认系统，但不能改倒计时，见[启动菜单](INSTALL.md#启动菜单)。
- 应用不能创建每次使用都要确认密码或生物识别的 `SecureEnclave` 密钥，创建时会报错；不带这类条件的可以创建，由软件保护，见[安全说明](../SECURITY.md)。

## 登录了 Apple 账户，隔空投送和“接力”能用吗

隔空投送不用退出账户，对方登录的是不是同一个 Apple 账户都一样。macOS 27 的隔空投送默认用 6 位配对码认设备，两台设备登录同一个账户时改查 Apple 服务器上的账户设备列表；进这份列表需要安全隔区出具的出厂硬件证明，这台平板没有。所以本项目默认关掉配对码，改用没有配对码时的方式：在附近的设备里直接看到对方，点一下就发，对方点“接受”。两边都把隔空投送设为“所有人”。

要改回配对码，在“终端”里运行下面的命令，再重启。改回后，对方登录同一个账户时互相看不到。

```sh
sudo defaults write /Library/Preferences/com.apple.Sharing PINPairingAirDrop -bool true
```

“接力”、通用剪贴板和 iMessage 仍然不能用：它们只认账户设备列表里的设备，本机的设置改变不了。

## 能用 GPU 跑 PyTorch 和大模型吗

能。用 `pip` 安装的 PyTorch（设备选 `mps`）、MLX，以及 llama.cpp 的 Metal 版本都不用改，直接就能用这块 GPU 训练和运行模型。后台在计算时，桌面和别的应用照样流畅。

模型要放得进 GPU 能用的内存，16 GB 的平板约 8.2 GiB。很小的模型用 CPU 可能更快：Qwen3 0.6B（4 位量化）用 MLX 在 GPU 上每秒约 75 个词；用 llama.cpp，CPU 四线程每秒约 150 个词，GPU 约 33 个。

## 装完和原生 macOS 有哪些设置不同

只改了不得不改的：

| 设置 | 这里 | 原因 |
| --- | --- | --- |
| 开机设置向导、键盘设置助理 | 跳过 | 装完开机就能直接用 |
| 界面语言、输入法 | 安装时选的语言（默认简体中文）；选简体中文时另开简体拼音（默认仍是 ABC） | 跳过了设置助理，语言改在安装时选（电脑路线由 recipe 的 `language` 决定，见[构建说明](BUILD.md#自定义账户与文件)）；选其他语言时不另加输入法。都可在“系统设置 → 通用 → 语言与地区”和“键盘 → 输入法”里改 |
| 自动登录安装时设置的账户，管理员 | 开 | 同上 |
| Wi‑Fi 监管国家码 | 中国（CN） | 由安装时选的语言与地区决定（电脑路线由 recipe 的 `locale` 决定，见[构建说明](BUILD.md#自定义账户与文件)），装好后在系统设置里改地区不影响它。在别的国家使用时，安装时选对应的地区 |
| 账户的 SecureToken | 纯软件实现 | 默认账户与在“用户与群组”里新建的账户均使用纯软件的 SecureToken（无安全芯片保护，见 [SECURITY](../SECURITY.md)），以便“查找我的 Mac”等 LocalAuthentication 策略校验本机密码 |
| 锁屏延时 | 多了一项系统配置 | 没有安全芯片时系统会一熄屏就锁屏；有了这一项，锁屏按原生的延时 |
| 隔空投送的配对码 | 关闭 | 用配对码时，同一个 Apple 账户的设备互相看不到，见[上文](#登录了-apple-账户隔空投送和接力能用吗) |
| Apple Music 的 HLS 串流（`noHLS`） | 关闭 | “音乐”默认用的 HLS 串流需要 Apple 的安全芯片，在平板上播放不了；关闭后，歌曲改用 Apple 的 256 kbps AAC 文件，仍由系统校验订阅。只通过 HLS 提供的无损和杜比全景声不能用 |
| 蓝牙 GATT MTU | 512（原生 527） | 官方键盘取下后走蓝牙时，它的 HID 报告描述符有 567 字节，超过 ATT 属性 512 字节的上限；MTU 为 517 时系统只读到前 516 字节，键盘和触控板都用不了。每次开机检查一遍 |
| 后台服务：watchdogd、mobileactivationd、prngseedd，下载 Apple 智能模型的 modelcatalogd 和 ModelCatalogAgent，以及提示 macOS 更新的 SoftwareUpdateNotificationManager | 关闭 | 前三个在这台平板上跑起来有害：反复重启、让调用它们的程序一直等待，或者退出时让内核出错。macOS 把所有不是虚拟机的 Mac 都算作支持 Apple 智能，会给这里没有的神经网络引擎下载几 GB 的模型，所以不下载模型，Apple 智能的功能显示为模型不可用；Spotlight 和 Siri 照常可用。macOS 的更新在这里装不了，所以不提示。触控 ID、NFC、蜂窝等服务照常运行，自己发现没有硬件，和没有这些硬件的 Mac 一样。清单和每项的原因见 `image/disabled-jobs`。升级时也会在开机时关闭；新版本不再关闭的服务，升级后开机时重新打开 |

新账户的默认壁纸是系统自带的静态壁纸 Mac Blue：动态壁纸常驻约 164 MB 内存，其中约 100 MB 是显存。动态壁纸都还在，可以在系统设置里换回。屏幕保护程序、唤醒时要不要密码和 Spotlight 都和原生一样。安全方面的不同见[安全说明](../SECURITY.md)。

## 原装键盘盖怎么复制粘贴

按 **左 Alt+C** 复制，按 **左 Alt+V** 粘贴。键盘盖按 Mac 的位置排列修饰键：空格两侧是 Command（⌘），外侧是 Option（⌥）。所以空格左边的 `Alt` 是 Command，再往左的 `Win` 是 Option，左 `Ctrl` 仍是 Control。

如果习惯用 **Win+C** 和 **Win+V**，可以临时互换两侧的 Command 和 Option。注意，右 `Ctrl` 默认是右 Option，互换后会变成右 Command。下例只匹配吸附的键盘盖，不改蓝牙键盘。

吸附键盘盖后，先在终端查看现有映射：

```sh
cover='{"VendorID":0x22d9,"ProductID":0x3869,"Transport":"Serial","PrimaryUsagePage":1,"PrimaryUsage":6}'
hidutil property --matching "$cover" --get UserKeyMapping
```

**只在匹配到一个设备且 `UserKeyMapping` 为 `(null)` 或空列表时继续。** 下列命令会替换该设备的全部 `UserKeyMapping` 映射。请在同一个终端窗口运行：

```sh
hidutil property --matching "${cover:?}" --set '{"UserKeyMapping":[
  {"HIDKeyboardModifierMappingSrc":0x7000000E2,"HIDKeyboardModifierMappingDst":0x7000000E3},
  {"HIDKeyboardModifierMappingSrc":0x7000000E3,"HIDKeyboardModifierMappingDst":0x7000000E2},
  {"HIDKeyboardModifierMappingSrc":0x7000000E6,"HIDKeyboardModifierMappingDst":0x7000000E7},
  {"HIDKeyboardModifierMappingSrc":0x7000000E7,"HIDKeyboardModifierMappingDst":0x7000000E6}
]}'
```

重启或移除键盘服务后，临时映射失效。要立即还原，先重新运行查询命令，确认只有上面四条映射再清空：

```sh
hidutil property --matching "${cover:?}" --set '{"UserKeyMapping":[]}'
```

## 键盘盖取下后怎么继续用

登录后吸附键盘盖，几秒后系统会显示“连接请求来自：OnePlus Pad 2 Pro Keyboard”，点“连接”。以后取下来就能经蓝牙打字、用触控板，吸回去自动换回触点。

没有看到提示，或者点了“取消”，把键盘盖取下再吸附一次。不想再用，在“系统设置 › 蓝牙”里忽略这个设备。

## 没有键盘怎么打字、怎么截图

手指点进文本框，屏幕键盘就升起；锁屏和登录页上它一直在屏幕顶部。用鼠标点文本框不会升起，菜单栏的键盘图标随时可以打开或收起它。横屏时长按右下角的收起键，键盘分成左右两半，再长按一次合回整条。

同时短按电源键和旁边的音量键，截取全屏，等于按 ⇧⌘3。

锁屏和登录页上的键盘如果没有出现或按不动，同时短按这两个键，换成系统自带的辅助功能键盘，再按一次换回来。

## 手写笔写不出来怎么办

手写笔要先经蓝牙收到平板的指令，才向屏幕发信号。登录后运行的应用 ErhaiPen 负责这一步：

1. 第一次使用时，把笔吸附到平板上，再取下。不能吸附的笔放在平板旁边，在“应用程序”里打开一次 ErhaiPen。
2. 以后取下笔就能写。笔吸附在平板上时，屏幕不扫描手写笔。
3. 换一支笔，重复第 1 步。

还是写不出来时，在终端运行 `erhai-pen status`，不用 `sudo`。它列出从蓝牙连接到屏幕收到笔信号的每一步，提交 issue 时请附上全部输出。常见的几种：

- `bluetooth  off`：在“系统设置 → 蓝牙”里打开蓝牙。
- `no command service`：笔可能在另一个系统里重新配对过。在“系统设置 → 蓝牙”里忽略这支笔，再吸附一次并取下。
- `firmware none` 且 `scan type 0`：没有读到笔的型号。用 `erhai-pen on 3` 指定类型，数字从 1 到 6，不确定时逐个试；设定会保留到下次开机之后。`erhai-pen on` 恢复自动选择，`erhai-pen off` 关闭手写笔。

## 怎么看版本

- 终端运行 `ioreg -p IODeviceTree -n chosen -r -l | grep firmware-version`：`system-firmware-version` 是项目版本和 12 位提交号，`firmware-version` 是 DarwinBoot 和 UEFI 的钉住提交。
- `uname -v` 显示内核的项目版本和作者。项目的 kext 和相机应用的 Info.plist 也带项目版本和版权。
- `/Library/Application Support/onepluspad-2pro-macos/` 里的 `VERSION` 记着项目版本、提交号和 UTC 构建日期；同一目录还有项目和各组件的声明与许可（`NOTICE`、`LICENSE`、`LICENSES`、`components`）。这个目录和项目的应用、工具一样在 `BOOT.BIN` 里，随升级一起换；要确认当前载入的内核，看上面两条。

项目版本只有一个来源，是源码根目录的 `VERSION`；提交号是构建时仓库的 Git 提交，不包含本地没提交的改动。构建时可以用 `SOURCE_DATE_EPOCH` 固定构建日期。

## 怎么取日志

提 Issue 时请附上版本、安装形态（`--layout`）、复现步骤和相关的日志：

- **版本**：在终端运行 `ioreg -p IODeviceTree -n chosen -r -l | grep system-firmware-version`，复制输出；或者附上 `/Library/Application Support/onepluspad-2pro-macos/VERSION` 的内容。
- **系统日志**：问题出现后尽快运行 `log show --last 10m --style compact > ~/Desktop/system-log.txt`，附上这个文件。
- **应用崩溃**：崩溃报告在 `/Library/Logs/DiagnosticReports` 和 `~/Library/Logs/DiagnosticReports`。
- **内核日志**：`sudo dmesg > ~/Desktop/kernel-log.txt`。
- **平板自己重启了**：重启后尽快运行 `sudo sysctl -n machdep.sm8750_last_reset machdep.sm8750_last_panic > ~/Desktop/last-reset.txt` 和 `sudo sysctl -n machdep.sm8750_last_console > ~/Desktop/last-console.txt`，附上这两个文件：前者写明上一次是怎么结束的（正常重启、内核 panic、启动守卫的复位），以及电源芯片记下的最近三次复位（软件或看门狗、供电电压下降、过温、电源故障、长按按键），后者是重启前的内核日志。
- **充电慢或充不进**：拔下充电器后、重启之前，运行 `ioreg -r -c ErhaiPower -d 1 | grep LastCharge > ~/Desktop/last-charge.txt`，附上这个文件，写明充电器的型号。它记着最近一次充电走的通路、最高功率、时长和充电器报告的档位。
- **桌面突然退回登录界面**：这是窗口服务器退出，不是重启。0.14.1 及更早版本的图形驱动会引起它，先更新到 0.15.0 或更新的版本。更新后仍然出现的，附上 `/Library/Logs/DiagnosticReports` 里时间对得上的 `WindowServer` 报告和这时段的系统日志。
- **安装或升级出错**：附上出错屏的“停在”和原因，以及 ESP 上的 `EFI/erhai-installer/install.log`（取法见[提 Issue](INSTALL.md#提-issue)）；电脑路线附上 `tools/install` 在终端里的完整输出。不要附上备份文件。

附上之前去掉序列号、Wi‑Fi 名称、账户等个人信息。安全问题不要公开提 Issue，见[安全说明](../SECURITY.md)。

## 随仓的原厂固件从哪来，有什么权利

仓库的 `firmware/vendor/erhai/` 等处带有一些原厂文件：UEFI 配置、Adreno GPU 固件、Iris 视频解码固件、WCN7860 Wi‑Fi 固件、触控固件、功放和传感器配置、屏幕亮度配置。它们原样取自一加平板 2 Pro 的官方完整更新包 `OPD2413_11.C.34_1340_202607031844`；OnePlus Pad 3 用的 Wi‑Fi 板级数据 `WCN7860/opd2415/bdwlan.elf` 取自 OnePlus Pad 3 的官方更新 `OPD2415_16.0.1.302(EX01)`。每个文件的来源分区、成员路径和 SHA-256 记在 [pins/stock-license-status.lock.toml](../pins/stock-license-status.lock.toml)，更新包的 SHA-256 记在同一文件的 `archive_sha256`。

这些文件标为 `LicenseRef-OnePlus-C34-Stock`。它只记录来源，不是许可，不授予任何权利：文件仍归一加、高通和它们的许可方所有，原来的条款照旧适用。我们没有找到允许再分发的许可；知道来源和哈希也不等于有权再分发。其中 Adreno 的 `gen80000_gmu.bin` 另适用高通随 linux-firmware 发布的许可 `LicenseRef-LICENSE.qcom`。

随仓提供它们，是因为每台一加平板 2 Pro 的这些文件都一样，这样每个用户不用自己下载整个更新包再提取。每台设备不同的校准、身份数据和凭据都不在仓库里，由安装器在你的平板上读取。权利人反对分发时，可以提 Issue 要求移除，我们会移除；这些文件仍可以从上面的更新包里取得。全文见 [LICENSES/LicenseRef-OnePlus-C34-Stock.txt](../LICENSES/LicenseRef-OnePlus-C34-Stock.txt)。
