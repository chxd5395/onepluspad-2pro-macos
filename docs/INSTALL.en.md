<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Installation, upgrades and recovery

[中文](INSTALL.md)

Installation happens on the tablet: the computer runs a single `fastboot boot installer.img`, then on the tablet's touch interface you choose a layout, join Wi‑Fi and confirm, and the tablet downloads the files from Apple and from this repository's Release, assembles the system disk and writes it by itself. This page goes in order: preparation, installation, after installation, upgrades, multi-boot and recovery, then what to do when something goes wrong.

Developers who want to build a bundle on a computer and install from there, see [Building](BUILD.en.md).

> [!CAUTION]
> A fresh installation erases all user data of Android, Linux and macOS on the tablet. The installer backs up only the partition table and the boot partitions, not your files. Back them up yourself first.

## Preparation

### Tablet

| Item | Requirement |
| --- | --- |
| Model | OnePlus Pad 2 Pro (OPD2413), OPPO Pad 4 Pro (OPD2409) or OnePlus Pad 3 (OPD2415). An OPD2413 flashed with the global OxygenOS, whose project ID becomes 24976, also works. All three models use the same `installer.img`; the installer recognises the model from the partition table, and there is nothing to choose |
| Memory and storage | 8 GB, 12 GB or 16 GB of RAM, 256 GB or 512 GB of storage |
| Bootloader | Unlocked |
| Active slot | A: `fastboot getvar current-slot` shows `a` |
| Stock system | Development and testing use ColorOS 16 `OPD2413_11.C.34_1340_202607031844`, the update package the bundled stock firmware comes from; installation on ColorOS 15 (`A.25`) has also worked. Do not move to ColorOS 17, for the reason in [Do not take Android system updates](#do-not-take-android-system-updates) |
| Battery | At least 30%, or a charger connected. Below 30% without a charger the installer does not start writing |

Ubuntu does not need to be installed first. Unlocking the bootloader itself erases the tablet, so back up before unlocking; this project does not describe how to unlock. On a tablet already updated to ColorOS 17, first make sure it can still enter bootloader fastboot (see [Entering fastboot](#entering-fastboot)).

If slot B is active before installation (common on a tablet that has taken a system update), do not switch with `fastboot --set-active=a`: slot A's boot partitions are still the older Android's and do not match the updated system, so Android in the menu would not boot afterwards. Instead, in the stock system on slot B, install the full package of the same version from Settings → Software update → Local install; the system writes it to slot A and restarts from slot A. Start once `current-slot` reads `a`. If the active slot becomes B after installation, see the [FAQ](FAQ.en.md#the-tablet-stops-in-fastboot-or-starts-android-without-the-boot-menu).

### Computer, network and charger

| Item | Requirement |
| --- | --- |
| Computer | Windows, macOS or Linux; it only runs `fastboot boot` once |
| Programs | `fastboot` from Google's [Android SDK Platform-Tools](https://developer.android.com/tools/releases/platform-tools) |
| Connection | A USB-C data cable |
| Network | A Wi‑Fi network with internet access (open, WPA2 or WPA3 Personal). The tablet downloads this release's prebuilt archives and `installer.img` from GitHub (`github.com`, `objects.githubusercontent.com`), about 110 MiB, and from Apple the system files (`updates.cdn-apple.com`) and their decryption keys (`wkms-public.apple.com`), about 13 GiB. The Wi‑Fi screen states how much this installation downloads. For networks that cannot reach GitHub, see [The tablet cannot reach GitHub or downloads slowly](FAQ.en.md#what-if-the-tablet-cannot-reach-github-or-downloads-slowly) |
| Charger | Connected throughout the installation |

### Entering fastboot

Installation and recovery start from bootloader fastboot; fastbootd does not work. To get there:

- from Android: enable USB debugging and run `adb reboot bootloader` on the computer, or use the method you used to enter fastboot when unlocking the bootloader;
- from Ubuntu: run `sudo reboot bootloader`;
- with this project's macOS installed: hold a volume key while powering on to open the boot menu, then choose `Fastboot`;
- from any state, including a boot loop or no response: hold the power key and volume down together for about 10 seconds and release them when the fastboot screen appears.

Once it is connected, check it (`fastboot getvar` prints its result on standard error):

```sh
fastboot devices
fastboot -s SERIAL getvar is-userspace 2>&1
fastboot -s SERIAL getvar current-slot 2>&1
fastboot -s SERIAL getvar unlocked 2>&1
```

`SERIAL` is the serial number in the first column of `fastboot devices`; replace it with yours in the commands below. The three values must be `is-userspace: no` (bootloader fastboot), `current-slot: a` and `unlocked: yes`. If `is-userspace: yes` appears, the tablet is in fastbootd. Run `fastboot -s SERIAL reboot bootloader` and check all three values again.

If `fastboot devices` prints nothing, or the tablet is in fastboot but the computer cannot reach it, try a USB 2.0 cable, another port or another computer.

**Stop if the fastboot screen flashes briefly and the tablet returns to Android.** An `OKAY` response only confirms that the tablet accepted the reboot request. Continue only after all three checks pass in bootloader fastboot. Never flash `installer.img` to any partition from fastbootd.

## Installation

### Starting the installer

Download the asset `installer.img` of this repository's [latest Release](https://github.com/yzddmr6/onepluspad-2pro-macos/releases/latest). With the tablet in fastboot and connected, run:

```sh
fastboot -s SERIAL boot installer.img
```

This only starts the installation environment in memory; it writes nothing to the tablet. A few seconds later the tablet shows the installer. You can then unplug the data cable and connect the charger. The computer's part is done.

`installer.img` installs the version of its own Release only: it carries the SHA-256 list of that version's other prebuilt archives and checks each download against it.

### Installing on the tablet

The interface is touch-driven; the "English" or "中文" button on the welcome screen switches its language. The screens are:

1. **Welcome**: on the right, the tablet's model, memory and storage, installed systems, battery and bootloader state; on the left, the "Project version". On a tablet without this project, tap "Start"; with it installed, this screen has option cards instead, see [After installation](#after-installation).
2. **Choose a layout**: a card for each of the four layouts, its bar drawn to the systems' sizes; see [Layouts](#layouts) below. The row underneath is "Language and region": 简体中文 · 中国大陆, 繁體中文 · 台灣, English · US, English · UK, 日本語 · 日本 and 한국어 · 대한민국. It sets the installed system's language, region and time zone, and the country whose rules Wi‑Fi follows. Then tap "Continue", or first "Adjust sizes" to give the systems other sizes.
3. **macOS administrator**: enter your own username and password (the password twice), or tap "Use default account" for the public `erhai` / `yzddmr6`. A username starts with a lowercase letter and has up to 31 lowercase letters, digits and underscores.
4. **Connect to Wi‑Fi**: choose a network from the list on the left, type the password on the on-screen keyboard and tap "Connect". When it fails the screen says "The password is not correct.", "Joined, but no network address was assigned." or "The connection timed out.".
5. **Confirm installation**: "Will be erased", in amber, lists what is erased, "Kept" what stays, and below them the size each system gets and "About N min"; layouts with Linux add a line saying that Ubuntu only gets its partitions reserved and is installed later with the OnePlus Linux project. Read it, then **hold "Hold 2 s to start" for two seconds** to begin; "Back" goes back to change something.
6. **Installing**: on the left the percentage, the time left, a progress bar, and the battery level and whether power is connected; on the right the steps: Check the tablet, Partition storage, Download (with the amount downloaded, the total and the rate), Assemble the system disk and Install the boot files. Keep the charger connected and do not power off. When the download is too slow, tap "Change network or proxy": the download stops and the Wi‑Fi screen comes back; confirm again after the change and the installation goes on with what it has already downloaded.
7. **Installation complete**: tap "Restart into macOS", or wait 10 seconds for the automatic restart. Layouts with Linux repeat here that Ubuntu is installed later with the OnePlus Linux project.

The installed system logs in to the account of step 3 automatically, in the language of the region chosen in step 2. Automatic login makes the system keep the password in a recoverable form, so do not use one you use elsewhere. Nothing is written before "Confirm installation"; left on any screen for 15 minutes without a touch, the tablet restarts normally into the system it had.

### Layouts

By default the installer shrinks Android's `userdata` to 16 GiB; layouts with Linux split the remaining space evenly between Linux and macOS.

| Layout | Systems | 512 GB model | 256 GB model |
| --- | --- | --- | --- |
| macOS | macOS only (`userdata` kept as a 16 GiB placeholder) | macOS about 443 GiB | macOS about 201 GiB |
| Android + macOS | Stock Android and macOS | Android 16 GiB, macOS about 443 GiB | Android 16 GiB, macOS about 201 GiB |
| Ubuntu + macOS | macOS, with partitions reserved for Ubuntu | Linux system 60 GiB, data about 162 GiB, macOS about 221 GiB | Linux system 60 GiB, data about 41 GiB, macOS about 100 GiB |
| Android + Ubuntu + macOS | Stock Android and macOS, with partitions reserved for Ubuntu | Android 16 GiB, Linux as above, macOS about 221 GiB | Android 16 GiB, Linux as above, macOS about 100 GiB |

The macOS column is the size of the system disk; there is also a 1 GiB `macos_esp` and an 8 MiB `macos_nvram`. The layouts with Ubuntu only reserve its partitions, see [Layouts with Linux: Ubuntu](#layouts-with-linux-ubuntu).

These are the defaults, and a clean installation can change them. On the tablet, tap "Adjust sizes" and drag the dividers of the bar, or choose a system and enter its number; macOS takes the rest. Android gets at least 16 GiB, Ubuntu at least 61 GiB and macOS at least 64 GiB; 100 GiB or more is advised if the tablet is to [change the macOS version](#changing-the-macos-version) later. Installing the same layout again starts from the sizes the tablet has. Updating and "Reinstall macOS" leave the partitions alone. The computer route has `--android-gib` and `--linux-gib`, see [Building](BUILD.en.md#capacity-and-partitions).

### Partitions written

| Partition | On a fresh installation |
| --- | --- |
| Partition table | The space after `userdata` is laid out again: `linux_rootfs` (60 GiB) and `linux_data` with Linux, then `macos_esp` (1 GiB), `macos_nvram` (8 MiB) and `macos` |
| `userdata`, `metadata` | Erased. `userdata` shrinks to 16 GiB or the size chosen |
| `macos_esp` | Formatted FAT32; receives the boot files, the device identity, the sensor calibration pack, the installation environment and the installer's backup (see [Recovery](#recovery)) |
| `macos_nvram` | Zeroed |
| `macos` | The system disk is assembled directly on the partition |
| `linux_rootfs`, `linux_data` | Layouts with Linux: created again and erased, so an existing Ubuntu is lost; no system is written into them |
| `boot_a` | Written last, then the whole partition is read back and compared; then marked as started successfully in the partition table of the disk that holds it: only the A/B attribute bits of the `boot_a` entry and the checksums change, and the sectors before the change are kept on the ESP |
| `init_boot_a`, `vendor_boot_a` | Not written. Layouts with Android require them to be stock, or the installation is refused |
| Stock bootloaders and firmware (xbl, abl, tz, hyp, aop, devcfg, uefi), Android system partitions, slot B, vbmeta, persist and calibration partitions, dtbo, recovery, misc | Not written |

Before writing, the installer backs up the partition table and slot A's `boot_a`, `init_boot_a` and `vendor_boot_a` to `EFI/erhai-installer/backup/` on the ESP; "Restore Android" uses it. The `bootloader/` directory there also keeps this tablet's own `abl_a`, `abl_b`, `engineering_cdt_a` and `engineering_cdt_b`: backed up only, since the installer writes neither these partitions nor any way to write them back. Later installations keep the first backup, unless Android was installed again in between: then they back up the Android there now.

### Power loss or reset midway

`boot_a` is written in the last step. A power loss, reset or forced restart before then starts the system `boot_a` held, which may not boot; after a power loss while `boot_a` itself is being written the tablet cannot start from it, and the steps are the same. How far the installation got is recorded in `EFI/erhai-installer/state.json` on the ESP. Then:

1. [enter fastboot](#entering-fastboot) and run `fastboot -s SERIAL boot installer.img` again;
2. the first option on the welcome screen is the operation that stopped; choose it, go through the following screens again and hold to start;
3. once the installer has checked that the partition table is the one it planned, it carries on where it stopped; finished steps are not repeated. The layout screen has the previous layout and region selected: another region assembles the system disk again, another layout starts the installation over.

The "macOS administrator" screen does not remember the account entered before: enter it again; "Use default account" installs the default one. An account of your own, entered then or now, also assembles the system disk again. Assembling again uses the files already downloaded if the disk was not finished; if it was, about 13 GiB are downloaded again.

If the welcome screen does not offer the stopped operation (it stopped right after the partition table changed, before the ESP existed), choose the same operation again from the start.

## After installation

- **Booting**: the macOS-only layout boots straight into macOS; multi-boot layouts show the boot menu and enter macOS after 5 seconds.
- **Account**: the account set during installation logs in automatically and is an administrator. With the default account, change the password by running `passwd` in Terminal. To move to another account later, first create an administrator in Users & Groups and check that it can log in, then delete the old one: its home folder goes with it, and automatic login, the Accessibility Keyboard and input sources have to be set up again in the new account.
- **Checking the version**: in Terminal, `sw_vers` should show `ProductVersion` `27.3.1` and `BuildVersion` `26C91`; `ioreg -p IODeviceTree -n chosen -r -l | grep system-firmware-version` shows this project's version and 12-digit commit.
- **Install and update**: the boot menu has a new entry "Install and update". It starts the same installation environment from the ESP, without a computer. Its welcome screen offers these (only those this tablet can use):

| Option | What it does |
| --- | --- |
| Update to N | Keeps all data; replaces the boot files and kernel. See [Upgrade](#upgrade) |
| Reinstall macOS | Erases macOS; Android and Ubuntu stay. See [Reinstalling macOS only](#reinstalling-macos-only) |
| Clean install | Choose a layout again; erases all data of Android, Ubuntu and macOS |
| Restore Android | Removes macOS and returns to the stock Android layout. See [Restoring Android](#restoring-android) |

The environment `fastboot boot installer.img` starts offers the same options.

The "Check for update" button below them looks for a newer version, see [Upgrade](#upgrade). It is not shown while the last installation is unfinished: finish that one first with the first option.

## Upgrade

### Updating on the tablet

The files and settings on macOS stay. How to update depends on the version the tablet has now:

| Case | What to do |
| --- | --- |
| From 0.16.0 or earlier | A computer once more: run `fastboot boot` on the new version's `installer.img`, choose "Update to N", join Wi‑Fi and hold to start |
| From 0.17.0 or later | The tablet alone, in the three steps below |
| The new version changes the macOS version | The same, but it downloads about 13 GiB and needs free space, see [Changing the macOS version](#changing-the-macos-version) |

A tablet whose boot menu has no "Install and update" (installed from a computer and not yet updated on the tablet) also needs the computer once; after that the tablet is enough.

On the tablet:

1. Choose "Install and update" in the boot menu and tap "Check for update"; join Wi‑Fi first when the tablet is offline. On the macOS-only layout, hold a volume key while powering on to open the menu, or run `sudo boot-switch next menu` in macOS.
2. When there is a new version, "Update installer to N" is shown; hold to start. The tablet downloads the new version's `installer.img` (96 MiB), checks it and writes it to the ESP in the place of the installation environment there. This step does not touch macOS, Android, Ubuntu or `boot_a`; if the network or the power goes, the environment there still works, and doing it again takes the download up where it stopped. When it does not fit on the ESP, nothing is written and the screen says how much it takes and how much is free.
3. Tap "Restart". The tablet stops at the boot menu; choose "Install and update" again, which now starts the new version's environment, then "Update to N", and hold to start. Without a choice the tablet starts the default system after a while as usual, and this step can be done from the boot menu at any later time.

With the same macOS version, "Update to N" downloads only the one Apple file the kernel collection needs and this version's prebuilt archives, about 45 MiB together, and `installer.img` (96 MiB) when the ESP does not hold this version's environment yet, and builds the new boot payload in memory:

| Item | On update |
| --- | --- |
| `BOOT.BIN`, `UniXNU.efi` on the ESP | The old ones are kept as `BOOT.PREV.BIN` and `UniXNU.prev.efi`, then the new ones are written |
| `VERSION`, `Ext4Dxe.efi` and the installation environment on the ESP | Replaced |
| `boot_a` | Unchanged when it equals the new version's; otherwise the new one is written and read back, and on failure the original `boot_a` and ESP files are restored. Either way it is marked as started successfully, as on a fresh installation |
| Menu configuration, device identity, sensor calibration pack | Kept |
| The macOS system with your files and settings, Android, Ubuntu, the partition layout | Not touched |
| The iBoot system container (on the `macos` partition, with none of your files) | Given the iSCPreboot volume when it lacks it |

The project's own components (graphics driver, Wi‑Fi and Bluetooth services, camera app, command line tools, peripheral firmware) are all in `BOOT.BIN`, so an update replaces them too; see [Architecture](ARCHITECTURE.en.md#project-image). When the new version fails to boot repeatedly, the boot firmware falls back to the previous `BOOT.PREV.BIN` by itself.

The macOS system and its data stay as they are, and so do the accounts, passwords and files on it. On a system updated from 0.14.x or earlier where another administrator was created in Users & Groups, the account created during installation still cannot pass the password checks of Find My Mac and Open Anyway; that administrator can enable it in Terminal: `sysadminctl -secureTokenOn INSTALLED_ACCOUNT -password - -adminUser ADMINISTRATOR -adminPassword -`.

The new boot payload is made from the scan of the system on the ESP (`EFI/DARWIN/scan/`). Every system installed with the tablet installer on this page has it; one installed from a computer has it once a computer has installed or upgraded it with 0.16.0 or later. Without it, "Update" puts the system on the disk anew, as it does for [another macOS version](#changing-the-macos-version).

### Reinstalling macOS only

"Reinstall macOS" keeps Android and Ubuntu with their data and rewrites, for the installed layout, the macOS system disk, the boot files on the ESP and the NVRAM: **the files and settings on macOS are erased**. The partition table is not changed; the device identity, the menu configuration and `EFI/erhai-installer/` on the ESP are kept. The layout screen offers only the installed layout; the language and region can be chosen again.

### Changing the macOS version

For a new version that brings another macOS version, "Update to N" also replaces macOS and keeps your files, accounts, applications and settings. The welcome screen shows both versions, for example `macOS 27.3 (26C62) → 27.3.1 (26C91); needs two free pieces of 24 GiB`.

- **Space**: the new system is assembled in the free space of the macOS partition, which takes two pieces of 24 GiB, each unbroken. Without them the installer stops before it writes anything and says how much is free and how large the two largest pieces are. With too little free in all, free some space in macOS or upgrade with `tools/install update` on a computer; with enough, but not in such pieces, upgrade on a computer. That takes about 20 GiB, not in one piece (see [Building: upgrading from a computer](BUILD.en.md#upgrading-from-a-computer)).
- **Download**: about 13 GiB, the same system files as for an installation.
- **Stopped midway**: the new system is written completely, its metadata and the store's bitmap are read back and compared, and the last write switches from one to the other; until then the installed macOS stays as it is. Stopped before that, the tablet starts the old macOS; choose "Update to N" again. If it stopped while downloading or assembling, choose "Install and update" in the boot menu before macOS starts: what has been downloaded is still used. Once macOS has run, or the new system has begun to be written to its place, it is downloaded again. Stopped after it, choose "Install and update" and "Update to N": only the boot files are left to do.
- **Going back**: run `fastboot boot` on the earlier version's `installer.img` and choose "Update to N", which puts the earlier macOS back in the same way. Versions before 0.16.0 cannot do this on the tablet; run `update` from a computer with their installation bundle and the `tools/install` of the same version. Your files stay, but what applications of the newer macOS have upgraded, such as the Photos or Mail library, may not open in the earlier one, so back up first.

## Multi-boot

### Boot menu

Multi-boot layouts show the UniXNU boot menu at power-on and start the default system (macOS after installation) after a 5-second countdown. Tap an entry to start it, or move with the volume keys and select with the power key; the menu also has "Install and update", `Restart`, `Power off` and `Fastboot`. The macOS-only layout boots straight into macOS; hold a volume key while powering on to open the menu.

To change the default, open “Install and update” from the boot menu. Under “This tablet” → “Default system”, the current choice is highlighted. Tap another system to save it. This row appears after installation when the boot menu detects at least two available systems.

In Ubuntu, `boot-switch list` shows the entries and `sudo boot-switch default macos|linux|android` changes the default. The countdown is `timeout` in the `[boot]` section of `EFI/UniXNU/unixnu.toml` on the ESP (seconds, 0 for none); to change it, mount `/dev/disk/by-partlabel/macos_esp` in Ubuntu and edit the file. Updates keep it. macOS cannot access the ESP, so changing the countdown still requires Ubuntu.

### Switching from a running system

In macOS or Ubuntu, run:

```sh
sudo boot-switch next linux
```

Replace `linux` with `macos`, `android` or `menu` (stop at the menu). The command records a one-time boot request in the PMIC and restarts at once; with `--no-reboot` it waits for you to restart. It does not write `boot_a`. The macOS menu bar panel also has buttons to restart into Ubuntu or Android.

### Layouts with Linux: Ubuntu

For the layouts with Ubuntu, the installer creates `linux_rootfs` (60 GiB) and `linux_data` for the layout and writes nothing into them. Install Ubuntu into them later with the [OnePlus Pad 2 Pro Ubuntu project](https://github.com/yzddmr6/onepluspad-2pro-mainline); adding it by hand from a computer is described in [Building: adding Ubuntu](BUILD.en.md#layouts-with-linux-adding-ubuntu). Do not write `boot_a` while installing it: it holds this project's boot program.

The boot menu lists Ubuntu only when `/boot/erhai/` on `linux_rootfs` holds the kernel, initrd, device tree and command line. While the partitions are empty the menu has no such entry, and neither the automatic boot nor the fallback after a failed start picks it. Reinstalling macOS leaves both partitions alone.

### Do not take Android system updates

On layouts with Android, do not install ColorOS updates in stock Android. A virtual A/B update writes the new system into slot A's dynamic partitions, after which Android in the menu no longer boots; later updates may also rewrite `boot_a`, and the boot menu disappears.

Do not move to ColorOS 17 either. The community reports that its bootloader cannot enter fastboot, while installation and recovery here all start from fastboot; updating before unlocking the bootloader makes unlocking impossible.

## Recovery

This project leaves the stock bootloaders unchanged. For recovery from a computer, follow [Entering fastboot](#entering-fastboot) and confirm that the tablet is in bootloader fastboot before running `fastboot -s SERIAL boot installer.img`.

### The tablet does not boot

- **macOS fails twice in a row**: the boot firmware first falls back to the previous `BOOT.PREV.BIN`; if that fails too, it stops in the boot menu with the notice `macOS failed twice in a row; Install and update selected`, "Install and update" selected, and starts it after a short idle wait. There you can choose "Reinstall macOS" or "Restore Android", or pick another system in the menu.
- **The menu does not appear**: hold the power key to force a restart, [enter fastboot](#entering-fastboot), run `fastboot -s SERIAL boot installer.img` and choose an operation on the welcome screen.
- **It stops in fastboot and `fastboot boot` fails with `Load Error`, or it starts Android without the menu**: make the bootloader start slot A again, as the [FAQ](FAQ.en.md#the-tablet-stops-in-fastboot-or-starts-android-without-the-boot-menu) describes.
- **An installation or update stopped midway**: see [Power loss or reset midway](#power-loss-or-reset-midway).

**Do not erase `boot_a` yourself**: this tablet's ABL refuses `fastboot boot` when `boot_a` has no AVB footer (`Load Error`), and the installation environment cannot start.

### Restoring Android

Choose "Restore Android" on the installer's welcome screen; the confirmation says "Will be erased: Everything on this tablet". Hold to start. No Wi‑Fi is needed. The installer checks that the backup on the ESP belongs to this tablet and this disk, writes back the stock `init_boot_a`, `vendor_boot_a` and `boot_a`, restores the partition table from before the first installation (the stock one, when the saved one already has the macOS partitions), erases `userdata` and `metadata`, and restarts into Android, which goes through its first-boot setup again. When Android is in slot B, no boot partitions are written, as slot B holds the matching ones; the tablet then stops in fastboot, and the two commands on the screen switch it to slot B from a computer. Erased Android files and the earlier Linux and macOS cannot be recovered. The bootloader stays unlocked.

This option appears only when the ESP holds the installer's backup. A tablet installed from a computer has its backup in the computer's `--work` directory; restore it with `tools/install restore-android`, see [Building: restoring Android](BUILD.en.md#restoring-android-from-a-computer).

## When something goes wrong

### The error screen

The installer stops at an error and shows "Installation did not finish":

- **Stopped at**: the step that failed (Check the tablet, Partition storage, Download, Assemble the system disk or Install the boot files);
- a line with the reason, such as `Battery at 20% and not charging: connect a charger (at least 30% without one)` for a low battery or `HTTP 404 …` for a failed download;
- where to open an issue and, when the log with this error was saved on the ESP, its file `EFI/erhai-installer/install.log`;
- "Try again" returns to the confirmation, and holding to start again carries on from where it stopped (to the Wi‑Fi screen when the network is needed and gone); "Power off" turns the tablet off.

For network and battery reasons, fix the cause and tap "Try again". For `macos_esp is read-only`, tap "Try again" too: the installer repairs a damaged file system on the ESP before it first writes there. When the "Check the tablet" step reports `Only active slot A is supported` or `Unlock the tablet before installation`, meet the [tablet](#tablet) requirements; when it does not recognise the partition table, nothing has been written: do not change the partition table yourself, open an issue. For `Android is in slot B` and `Android has not finished a system update`, see the [FAQ](FAQ.en.md#the-installer-says-that-android-is-in-slot-b-or-has-not-finished-an-update).

### Opening an issue

Open an issue on [GitHub Issues](https://github.com/yzddmr6/onepluspad-2pro-macos/issues) with the error screen's "Stopped at" and reason (a photo of the screen is easiest), and attach the log `EFI/erhai-installer/install.log`. It is on the `macos_esp` partition and is updated as each step starts, fails and finishes. On layouts with Ubuntu, read it from Ubuntu:

```sh
sudo mount -o ro /dev/disk/by-partlabel/macos_esp /mnt
cp /mnt/EFI/erhai-installer/install.log ~/
sudo umount /mnt
```

When the error screen names no log file, the log was not saved: the ESP does not exist yet or could not be written, and a log file there does not hold this error. Put the reason on the screen into the issue. More ways to collect logs are in [How to collect logs](FAQ.en.md#how-to-collect-logs).
