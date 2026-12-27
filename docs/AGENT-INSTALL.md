<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# AI 助手安装流程

[English](AGENT-INSTALL.en.md)

本页写给帮用户在一加平板 2 Pro（OPD2413）、OPPO Pad 4 Pro（OPD2409）或 OnePlus Pad 3（OPD2415）上构建、安装、升级或恢复 macOS 的 AI 助手，讲的是电脑路线。不需要预置文件的，不用构建：让用户按[安装](INSTALL.md#安装)在平板上操作，电脑只运行一次 `fastboot boot installer.img`，语言地区、管理员账户和各系统的大小都在平板上设。用平板安装器装的系统没有 `--work`，原厂 Android 的备份在平板的 ESP 上，更新、重装 macOS 和恢复 Android 也在平板上做。本页只给决策顺序：每一步先判断什么、运行哪条命令、看到什么算成功。事实、参数和出错处理都在[安装、升级与恢复](INSTALL.md)，下文链接到对应小节；出错时按[出错信息](BUILD.md#电脑路线的出错信息)处理，不要猜。

## 做法

- **每条命令自带序列号**：把 `SERIAL` 直接换成 `fastboot devices` 显示的序列号，不要用 `export` 的环境变量；很多助手每条命令都在新的 shell 里运行，变量会丢。
- **长命令留日志、放后台、等到结束**：构建和安装用 `python3 -u` 运行（输出不缓冲），加 `2>&1 | tee <日志文件>`，放到后台，用一条阻塞的等待命令等它结束。不要中途打断：安装中断会让平板停在需要 `resume` 的状态。
- **先预览，再执行**：安装、只重装 macOS、`update`、`resume`、`restore-android` 都先不带执行参数运行一次，把预览的关键行给用户看，得到明确同意后再加 `--erase-android` 或 `--execute`。
- **核对平板状态用 `fastboot getvar`**：`fastboot devices` 分不出 bootloader 和 fastbootd。
- **只用文档里的命令**：分区只由 `tools/install` 改。不要用 `sgdisk`、`fastboot erase`、`fastboot flash` 自己改分区表或写 `boot_a`、`macos`。唯一的例外是[安装中途停下](BUILD.md#安装中途停下)里刷回 `backup/current/boot_a.img` 的命令，运行前先让用户确认。`--work` 目录只增不删。
- **不要做的事**：
  - 不要运行 `fastboot erase boot_a`：这台平板的 ABL 在 `boot_a` 没有 AVB 尾部时拒绝 `fastboot boot`，安装和恢复都会卡住；
  - 不要在 fastbootd 里运行安装器；
  - 不要给日常使用的平板加 `--development` 构建：它开启无认证的 USB root shell，见[安全说明](../SECURITY.md)；
  - 不要上传或分享安装包和构建输出：里面有 Apple 的文件和账户数据。

各步骤正常情况下没有输出的时间：

| 步骤 | 没有输出的时间 |
| --- | --- |
| 构建的 `Desktop` 步骤 | 下载 Apple 文件时有进度行；组装系统盘期间可能很久没有新行 |
| 安装、`resume` 执行时的第一步 | 对约 22 GiB 的安装包算 SHA-256，期间没有输出（`update` 只核对启动组件，很快） |
| `HOST fastboot … flash macos …` | 写系统盘，最长 30 分钟 |
| `SERIAL download …` | 从平板下载分区，每条最长 600 秒 |
| `HOST fastboot … boot …/boot-target.img` 之后 | 试启动，平板进 macOS 一次再复位，最长 300 秒 |
| 等待 RAM 安装环境的 USB 串口 | 最长 120 秒 |

## 第 0 步：问清楚

动平板之前，逐项问用户，得到回答后再继续：

1. **要做什么**：
   - 全新安装：清空整台平板；
   - `update`：升级到新版本，保留 macOS 上的文件和设置、Android 和 Linux；新版本的系统和已装的不同时，连系统一起换；
   - 只重装 macOS：保留 Android 和 Linux，清空 macOS；
   - 恢复：查看状态、续跑中断的安装、恢复原厂 Android。
2. **型号和存储容量**：一加平板 2 Pro（OPD2413）、OPPO Pad 4 Pro（OPD2409）还是 OnePlus Pad 3（OPD2415），256 GB 还是 512 GB。OPD2409、OPD2415 构建时要加 `--model opd2409` 或 `--model opd2415`。256 GB 平板的扇区数不都一样：构建前让平板进 fastboot，用 Release 的 `installer.img` 运行只读的 `inspect`，读出 `Disk: N sectors`（见[容量与分区](BUILD.md#容量与分区)）；是 60817408 时构建加 `--disk-gib 256`，否则加 `--disk-sectors N`。
3. **内存**：8 GB、12 GB 和 16 GB 都可以装，不用另外选择。
4. **布局**：四种之一，见[构建安装包](BUILD.md#构建安装包)的表。`update` 和只重装 macOS 必须用已装的布局。
5. **分区大小**：全新安装时是否用默认值；只重装 macOS 和 `update` 时，当初安装是否用过 `--android-gib`、`--linux-gib`，值是多少。
6. **已装的版本、布局和备份**：平板上是否装过本项目，版本号多少，装的是哪种布局，当初安装的 `--work` 目录在哪。版本可以请用户在平板的“终端”里运行 `ioreg -p IODeviceTree -n chosen -r -l | grep system-firmware-version` 查看；布局看开机菜单里列出了哪些系统（`macos` 布局开机时按住音量键才显示菜单）。`update` 读已装的系统盘，在预览里说明能否保留 macOS 上的文件升级，见[用 update 升级](BUILD.md#用-update-升级)。装过本项目的，执行时都要加 `--android-backup <上次的 --work>/backup/android`；那个目录丢了，见[先预览](BUILD.md#先预览)。
7. **所在地区**：装好的系统默认简体中文，Wi‑Fi 按中国（CN）的规定工作。用户不在中国，或不想用默认账户时，构建前按[构建说明](BUILD.md#自定义账户与文件)写一个 recipe，第 2 步加 `--recipe`。
8. **确认清盘**：全新安装和恢复 Android 之前，明确告诉用户哪些数据会被清空，等用户明确回答同意后才加 `--erase-android`；只重装 macOS 之前，告诉用户 macOS 上的文件会清空，同意后才加 `--execute`。

## 第 1 步：检查电脑和平板

取得源码并核对版本，命令见[取得源码](BUILD.md#取得源码)。`cat VERSION` 应与 Release 页面最新版本相同。以后的命令都在源码目录里运行。

检查电脑：

```sh
python3 --version
ls -l /dev/kvm
id -nG
fastboot --version
```

构建要 Python 3.12 或更新、`/dev/kvm` 存在且当前用户在 `kvm` 组里；安装要 Python 3.11 或更新和 `fastboot`。其余程序构建的第一步会检查。Linux 电脑要装 udev 规则，见[安装用的电脑](BUILD.md#安装用的电脑)。需要 `sudo` 的命令（装包、加 `kvm` 组、装 udev 规则）交给用户运行。

构建可能要很久，平板不必一直停在 fastboot：这一组检查可以放到第 3 步之前做。让用户把平板充满电，[进入 fastboot](INSTALL.md#进入-fastboot) 并连上电脑，然后：

```sh
fastboot devices
fastboot -s SERIAL getvar is-userspace 2>&1
fastboot -s SERIAL getvar current-slot 2>&1
fastboot -s SERIAL getvar unlocked 2>&1
```

| 看到 | 判断 | 下一步 |
| --- | --- | --- |
| `is-userspace: no`、`current-slot: a`、`unlocked: yes` | 可以继续 | 第 2 步 |
| `is-userspace: yes` | 在 fastbootd | `fastboot -s SERIAL reboot bootloader` 后重新检查，见[进入 fastboot](INSTALL.md#进入-fastboot)；回到 Android 就停止。确认 `is-userspace: no` 后再判断槽位 |
| `current-slot: b` | 活动槽是 B | 没装过本项目的，按[平板](INSTALL.md#平板)里的办法回到 A 槽，不要用 `--set-active`；已经装好的，按[常见问题](FAQ.md#开机停在-fastboot或者没有启动菜单直接进了-android)恢复，不要安装 ColorOS 系统包 |
| `unlocked: no` | 没解锁 | 让用户先解锁 Bootloader |
| `fastboot devices` 没有输出 | 平板不在 fastboot，或数据线、USB 口有问题 | 让用户重新进入 fastboot |

## 第 2 步：构建安装包

参数按第 0 步的回答选，说明见[构建安装包](BUILD.md#构建安装包)。下面的例子用 `macos` 布局；用别的布局时，`--layout` 和后面命令里的 `bundle-macos` 一起改。平板上装过本项目时，先把旧的安装包改名保留，见[升级](BUILD.md#从电脑升级)。先检查：

```sh
python3 -u tools/build bundle --prebuilt auto --layout macos \
  --inputs ~/erhai-macos/inputs --output ~/erhai-macos/build --dry-run
```

检查报 `Preflight found N problem(s)` 时，按[构建时](BUILD.md#构建时)的表逐条处理。检查通过后在后台构建：

```sh
python3 -u tools/build bundle --prebuilt auto --layout macos \
  --inputs ~/erhai-macos/inputs --output ~/erhai-macos/build 2>&1 | tee ~/erhai-macos/build.log
```

256 GB 机型加第 0 步读出扇区数后定下的 `--disk-gib 256` 或 `--disk-sectors N`；用了 `--android-gib`、`--linux-gib`、`--recipe` 的照样加上。成功的标志是日志里出现 `Bundle: <路径>`。失败时最后是 Python 的错误信息，往上找最后一行 `==>` 判断是哪一步；修好后用同一条命令重跑，已完成的部分会复用。

## 第 3 步：按要做的事执行

平板在 bootloader fastboot。每次执行前重新核对第 1 步的三个 `getvar`。

### 全新安装

预览：

```sh
python3 -u tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --layout macos --work ~/erhai-macos/install-1 2>&1 | tee ~/erhai-macos/install-1-preview.log
```

成功的预览有这几行：`Proposed layout (all Android, Linux and macOS user data will be lost):` 和它后面的分区表、`Read-only plan. Add --erase-android to execute this destructive installation.`、`Returned to fastboot without issuing storage write commands.`。另外核对：

- 分区表里 `userdata`、`linux_*`、`macos` 的大小符合用户的选择；
- 有一行原厂 Android 启动分区的来源：`retain current stock triplet`（原厂平板）、`installer-device android-archive`（平板上只装过 Ubuntu 项目的双系统）或 `copy original host Android triplet`（加了 `--android-backup`）。平板上装过本项目时必须是最后一种，见[先预览](BUILD.md#先预览)；
- `--work` 是没用过的新目录。

把这些给用户看，得到清盘同意后执行：

```sh
python3 -u tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --layout macos --work ~/erhai-macos/install-1 --erase-android 2>&1 | tee ~/erhai-macos/install-1.log
```

成功的标志是 `Installation written and boot_a verified by temporary boot + full readback. Keep the host backup.`。过程见[安装过程中会发生什么](BUILD.md#安装过程中会发生什么)。含 Linux 的布局还要按 `NEXT` 行装入 Ubuntu，见[装入 Ubuntu](BUILD.md#含-linux-的布局装入-ubuntu)。

### update 升级

```sh
python3 -u tools/install update --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --work ~/erhai-macos/update 2>&1 | tee ~/erhai-macos/update-preview.log
```

预览打印 `Installed VERSION`、`Candidate VERSION`，最后是 `Read-only update plan. Add --execute …`。报 `install anew` 时不能升级，回到第 0 步改选只重装 macOS 或全新安装。能升级时执行：

```sh
python3 -u tools/install update --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --work ~/erhai-macos/update --execute 2>&1 | tee ~/erhai-macos/update.log
```

成功的标志是一行以 `The Data volume was not written.` 或 `boot_a and the Data volume were not written.` 结尾的总结，例如 `ESP boot components updated. boot_a and the Data volume were not written.`。说明见[用 update 升级](BUILD.md#用-update-升级)。

### 只重装 macOS

```sh
python3 -u tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-android-linux-macos \
  --layout android-linux-macos --work ~/erhai-macos/install-2 --keep-android-linux \
  --android-backup ~/erhai-macos/install-1/backup/android 2>&1 | tee ~/erhai-macos/install-2-preview.log
```

预览必须有 `Proposed layout (Android and Linux are kept; macOS user data will be lost):`、`PLAN GPT unchanged` 和 `PLAN copy original host Android triplet …`，并且没有 `erase userdata`、`erase metadata`。报 `Keeping Android and Linux needs partition …` 时是分区大小参数不对，按[出错信息](BUILD.md#安装器核对平板和安装包时)处理，不要改成全新安装。用户同意后执行：

```sh
python3 -u tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-android-linux-macos \
  --layout android-linux-macos --work ~/erhai-macos/install-2 --keep-android-linux --execute \
  --android-backup ~/erhai-macos/install-1/backup/android 2>&1 | tee ~/erhai-macos/install-2.log
```

成功的标志是一行以 `Installation written` 开头的总结。说明见[只重装 macOS](BUILD.md#只重装-macos)。

### 恢复

| 情况 | 做法 |
| --- | --- |
| 不知道平板现在是什么状态 | 只读的 `inspect`，见[平板开不了机](BUILD.md#平板开不了机) |
| 安装中途停下 | 按最后的输出对照[安装中途停下](BUILD.md#安装中途停下)的表；安装器打印的 `resume` 命令可以直接用，先去掉执行参数预览 |
| 升级后进不了系统 | 启动固件会自动改用上一版；仍不行见[平板开不了机](BUILD.md#平板开不了机) |
| 停在 fastboot 且 `fastboot boot` 报 `Load Error`，或者没有启动菜单、直接进了 Android | `inspect` 和 `resume` 这时都启动不了安装环境。先按[常见问题](FAQ.md#开机停在-fastboot或者没有启动菜单直接进了-android)让引导程序重新启动 A 槽，再用本版运行一次 `update`，它会把 A 槽标记为“启动成功” |
| 用户要回到原厂 Android | `restore-android`，先预览，得到清盘同意后加 `--erase-android`，见[恢复 Android](BUILD.md#从电脑恢复-android) |

## 第 4 步：装好以后

安装器最后让平板重启。如果电脑是 Linux，macOS 起来后电脑上会出现一个 MAC 地址为 `02:50:49:41:4e:03` 的 USB 网卡，可以作为 macOS 已经启动的旁证：

```sh
ip -o link | grep -i 02:50:49:41:4e:03
```

然后请用户在平板的“终端”里运行 `sw_vers`，确认 `27.3.1` 和 `26C91`，并运行 `passwd` 改掉默认密码。提醒用户保留整个 `--work` 目录和安装包。安装或升级的日志里有 `WARNING boot_a is not marked as started successfully` 时，把警告里给出的命令转告用户，平板以后停在 fastboot 时要用。其余见[装好以后](BUILD.md#装好以后)。
