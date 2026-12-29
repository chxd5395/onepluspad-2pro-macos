<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Frequently asked questions

[中文](FAQ.md)

## Which devices are supported

Three models: the OnePlus Pad 2 Pro (OPD2413), the OPPO Pad 4 Pro (OPD2409) and the OnePlus Pad 3 (OPD2415), with 8 GB, 12 GB or 16 GB of RAM and 256 GB or 512 GB of storage. An OPD2413 flashed with the global OxygenOS (project ID 24976) also works. The full list of requirements is under [Preparation](INSTALL.en.md#preparation).

The three share one board and use the same `installer.img`; the installer reads the model, capacity and memory from the tablet, and there is nothing to choose. On the computer route the build takes `--model opd2409` for the OPD2409 and `--model opd2415` for the OPD2415. Once installed, About This Mac names the OnePlus Pad 2 Pro on all three.

How the installer tells the models apart: the project ID follows the Android build that was flashed (an OPD2413 flashed with the global OxygenOS also reports 24976), so it cannot tell the models apart. Where the `super` partition ends in the stock partition table differs between them, and a system update does not change it; the installer recognizes the model by it, then checks that the project ID is one of that model's. When installing on the tablet, the "Model" row of the welcome screen is the model it recognized. On the computer route a bundle is built for one model; on another the installer refuses it and names the `--model` to build with.

Some OnePlus Pad 2 Pro tablets carry the OPD2409's partition table. The installer recognizes them as the OPPO Pad 4 Pro, and they can be installed as usual: the two models share every other parameter and the firmware, and only the model name shown differs.

| Model | Project ID | Last sector of `super` |
| --- | --- | --- |
| OnePlus Pad 2 Pro (OPD2413) | 24926, 24976 | 3617585 |
| OPPO Pad 4 Pro (OPD2409) | 24924, 24926, 24976 | 3643623 |
| OnePlus Pad 3 (OPD2415) | 24976, 24926 | 3228633 |

A tablet flashed from a computer with another model's full package is the exception: one OPD2415 was flashed with the Chinese OPD2413 system and then returned to OxygenOS, and still has the OPD2413's partition table (#572). The installer takes it for an OPD2413. It works from the partition table that is there and writes nothing in the wrong place; the difference is that Wi‑Fi uses the OPD2413's radio board file, which can affect the signal. One comparison on an OPD2415 under stock Android (5 GHz, weaker signal, 10 runs with each file) found no stable difference but is not conclusive: with the OPD2413's file the download was 4.3% slower, with a confidence interval of about 95% from −16.8% to +7.8%.

The installer accepts only these models with their stock partition tables and refuses any other device. Other SM8750 devices cannot be installed directly either: the code keeps the chip-wide parts apart from each board's, and a port to another device needs that board's parameters and drivers; see [Architecture](ARCHITECTURE.en.md) and [Contributing](../CONTRIBUTING.en.md).

## Will it erase my data, and can I go back to Android

A fresh installation erases all user data of Android, Linux and macOS; the installer backs up only the partition table and the boot partitions. See [Installation](INSTALL.en.md#installation).

You can go back to stock Android: the installer keeps its backup on the ESP; choose "Restore Android" in the installation environment, which erases the Android data once more; see [Restoring Android](INSTALL.en.md#restoring-android). The bootloader stays unlocked. A tablet installed from a computer uses the backup in the computer's `--work` with `tools/install restore-android`.

## Why is there no system image to download

This project publishes only the source, the installation environment `installer.img` and prebuilt archives without Apple files. The tablet downloads Apple's files from Apple's servers itself during installation and assembles the kernel collection, the system disk and the boot payload in place, so there is no system image to download.

The assembled system (`BOOT.BIN`, the kernel collection and the system disk) cannot be distributed:

- It contains Apple's files. You obtain macOS's system files from Apple on your own computer, under Apple's software license agreements; this repository neither contains nor distributes Apple's files, and confirming that your use complies with Apple's license is up to you.
- It links code under incompatible licenses. A few drivers taken from Linux are GPL-2.0-only; in the kernel collection they are linked with the APSL-2.0 XNU and Apple's own kernel extensions, and such a combination cannot be redistributed. The files are listed in [NOTICE](../NOTICE).

The Release's prebuilt archives contain no Apple files and were never linked with Apple's kernel extensions; the installer on the tablet and the computer route's `--prebuilt auto` both use them. What the prebuilt archives hold and how they are checked is in [Architecture](ARCHITECTURE.en.md#prebuilt-archives).

## Can I install without a Linux computer

Yes. Installation happens on the tablet: the computer runs `fastboot boot installer.img` once, with Google's platform-tools on Windows, macOS or Linux, and the tablet downloads, assembles and writes by itself; see [Installation](INSTALL.en.md#installation). The tablet needs Wi‑Fi with internet access.

Only the computer route (preset files, building from source) needs x86_64 Linux; see [Building](BUILD.en.md).

## What if the tablet cannot reach GitHub or downloads slowly

The tablet installer downloads by itself: this release's prebuilt archives and `installer.img` from GitHub Releases (about 110 MiB), and the system files from Apple's servers (about 13 GiB). The project provides no mirror; reaching these addresses is up to your network:

- use a network that reaches GitHub, for example one with a proxy configured on the router, or a hotspot shared by a computer or phone that runs a proxy;
- or run a proxy app on a computer or phone with LAN connections allowed, and enter its address and port (for example `192.168.1.10:7890`) under "HTTP proxy (optional)" on the installer's Wi‑Fi screen; every download of the session goes through it. Only HTTP proxies are supported; the HTTP or mixed port of most proxy apps works.

When a check for updates fails, "Change network or proxy" under the message goes back to the Wi‑Fi screen, and the check runs again once a network is joined. Both can also be changed during the download: "Change network or proxy" on the progress screen goes back to the Wi‑Fi screen.

When the network provides no DNS server, the Wi‑Fi screen says so. An HTTP proxy entered by IP address resolves names itself, and the tablet needs no DNS then.

## Can I use the App Store and iCloud

Yes. The Apple Account, the App Store and core iCloud services (push, Calendar, Find My, iCloud Drive and others) work. The tablet has no Apple security chip, so iCloud Advanced Data Protection and FileVault, which depend on it, are not supported.

Over-the-air system updates do not work: the system is assembled at installation for one fixed macOS version. When this project moves to another macOS version, "Update" in the new version's installer replaces macOS and keeps the data; see [Changing the macOS version](INSTALL.en.md#changing-the-macos-version). So macOS does not announce new versions with a badge or notices either; security data such as XProtect's still updates in the background.

Apps can be installed as arm64 downloads from their developers' websites, including apps with only an ad-hoc signature. x86 apps do not run. Apps marked “Designed for iPhone” or “Designed for iPad” in the App Store download but do not open: they carry Apple's encryption, and the key to it exists only in Apple's chips.

## What if an app cannot be added to Accessibility

This is a new rule of macOS 27.3 and is the same on a Mac: when an app without Apple's assistive technology entitlement asks for this permission, the system shows no dialog and does not put the app in the Accessibility list. Open System Settings > Privacy & Security > System & App Protection Override, click +, pick the app under Recently Requested or with Choose Apps, and choose Override System Protections. Such an app can see and control everything, so allow only apps you trust.

## Can I back up with Time Machine

Time Machine is part of macOS. This project neither changes it nor turns off the services it uses. Back up and restore something unimportant once before relying on it.

- **Where to**: an SMB share on the local network (a Mac or a NAS), or a disk on the USB-C port.
- **What it restores**: as on a Mac with Apple silicon, Time Machine does not restore the system itself. Reinstall the system with this project's installer, then bring accounts, applications and files back from the backup with Migration Assistant.
- **When you need it**: “Update” on the tablet keeps the user data of macOS. “Reinstall macOS” and a fresh installation erase it; back up first.

## Every start asks for a restart after Migration Assistant has finished

In a migration from another Mac, the data first goes to a staging area, and the system moves it into place only after a restart. On the "Restart" page, wait a few minutes for it to finish, then press Command-Q to leave the page and go on to the desktop. If the page is back at the next start, run this command in Terminal and attach its output to an issue:

```sh
grep -E 'SMShoveStep|systemmigrationd' /var/log/install.log | tail -n 200
```

A line with `Shove failed` means that the data was not moved into place.

## What are the default account and password

The installer lets you set your own administrator account; with "Use default account" it is `erhai`, password `yzddmr6`, also an administrator. Setup Assistant is skipped and the tablet logs in to the desktop automatically.

With the default account, change the password after installation by running `passwd` in Terminal. On the computer route you can replace the account settings at build time with `--recipe`; see the [build guide](BUILD.en.md#custom-account-and-files). The build output and the bundle contain account data; keep them on your own computer.

## How do I rescue a broken installation

The installer stops at an error, and it has backed up the partition table and the boot partitions to the ESP before writing. This project leaves the stock bootloaders unchanged: after the checks in [Entering fastboot](INSTALL.en.md#entering-fastboot), run `fastboot boot installer.img` again, and a stopped installation carries on where it stopped. Find the section for the tablet's current state under [Recovery](INSTALL.en.md#recovery); how to read the error screen is under [When something goes wrong](INSTALL.en.md#when-something-goes-wrong). If you cannot solve it, open an issue with the error screen's reason and `EFI/erhai-installer/install.log`; see [How to collect logs](#how-to-collect-logs).

## The tablet stops in fastboot, or starts Android without the boot menu

The boot menu is in slot A's `boot_a`: when the bootloader does not start slot A, the menu does not appear. [Enter fastboot](INSTALL.en.md#entering-fastboot) and run `fastboot getvar current-slot` and `fastboot getvar slot-unbootable:a`:

- **The slot is `a` and `slot-unbootable:a` is `yes`**: the tablet stops in fastboot, and `fastboot boot installer.img` fails with `Load Error` too. Writing `boot_a` from a computer clears slot A's "successful" mark, and without that mark the bootloader starts slot A only 7 times. From 0.15.0 the installer takes care of it: the last step of an installation or update sets the mark, and says so when it cannot.
- **The slot is `b`**: every start goes straight to stock Android. Users have seen the active slot become B after starting Android once from the boot menu.

On a tablet with macOS installed, both are recovered this way; data and `boot_a` are not touched:

```sh
fastboot --set-active=a
fastboot reboot
```

In the first case the tablet then has 7 starts again. On a layout with Android, start Android once from the boot menu and let it reach its desktop: it sets the "successful" mark, and starts are no longer counted. Without Android, [update](INSTALL.en.md#upgrade) once to 0.15.0 or later, which sets the mark and keeps the data.

## The installer says that Android is in slot B, or has not finished an update

- **`Android is in slot B`**: Android is in slot B, and the boot partitions of slot A are of an older version: Android would show a black screen after the installation. Nothing was written. Start Android, install the full package of the same version once with its local installation, which moves it to slot A, then install again.
- **`Android has not finished a system update`**: Android has not finished a system update, and part of it is still on `userdata`: Android would not start once that is erased. Nothing was written. Start Android, wait until the update has finished, then try again.

Both concern only a clean install of a layout with Android. The macOS layout, updates and "Reinstall macOS" go on, and no such judgement is made of a custom system whose vbmeta does not describe the system partitions or has verification off. "Restore Android" is not held up by the first; see [Restoring Android](INSTALL.en.md#restoring-android).

## What does not work, and what are the limitations

Not available:

- iCloud Advanced Data Protection, which depends on Apple's security chip (core iCloud services work; see [above](#can-i-use-the-app-store-and-icloud));
- over-the-air system updates;
- FileVault disk encryption;
- x86 apps;
- App Store apps designed for iPhone and iPad; for the reason see [above](#can-i-use-the-app-store-and-icloud).

Known limitations:

- The system does not update data in the background during sleep (Power Nap on a Mac): the tablet wakes only when you press the power key, open the keyboard cover, press one of its keys or plug in a charger, or at a time scheduled by an app or `pmset`.
- One external display can be connected at a time. The tablet has a single USB-C port: a display, peripherals and charging at once take a powered dock.
- When you connect from the tablet to another Mac with Screen Sharing, choose Standard: High Performance uses 4:4:4 video, this chip decodes 4:2:0 only, and the picture stays black.
- Without Ubuntu, you can change the default system under “Install and update” but cannot change the countdown. See [Boot menu](INSTALL.en.md#boot-menu).
- Apps cannot create `SecureEnclave` keys that ask for the password or biometrics at every use; creating one fails with an error. Keys without such a condition can be created and are protected by software, see [security](../SECURITY.en.md).

## Do AirDrop and Handoff work while signed in to an Apple Account

AirDrop needs no sign-out, whether or not the other device uses the same Apple Account. On macOS 27, AirDrop recognizes devices by a 6-digit pairing code, and between two devices on the same account it looks them up in the account's device list on Apple's servers instead. Joining that list takes a factory hardware attestation from the Secure Enclave, which this tablet does not have. This project therefore turns pairing codes off by default and uses AirDrop without them: the other device appears among those nearby, one tap sends, and the other side accepts. Set AirDrop to Everyone on both devices.

To bring pairing codes back, run this in Terminal and restart. Devices on the same account then no longer see each other.

```sh
sudo defaults write /Library/Preferences/com.apple.Sharing PINPairingAirDrop -bool true
```

Handoff, Universal Clipboard and iMessage still do not work: they accept only devices in the account's list, and no setting on the tablet changes that.

## Can I run PyTorch and language models on the GPU?

Yes. PyTorch from `pip` (with the device `mps`), MLX and the Metal build of llama.cpp train and run models on this GPU as they are. The desktop and other applications stay smooth while they compute.

A model has to fit in the memory the GPU may use, about 8.2 GiB on a tablet with 16 GB. With very small ones the CPU can be faster: Qwen3 0.6B in 4 bits makes about 75 tokens a second on the GPU with MLX; with llama.cpp it makes about 150 on four CPU threads and about 33 on the GPU.

## Which settings differ from native macOS

Only what had to change:

| Setting | Here | Why |
| --- | --- | --- |
| Setup Assistant, Keyboard Setup Assistant | Skipped | So the tablet is usable straight after installation |
| Language, input sources | The language chosen at installation (Simplified Chinese by default); with Simplified Chinese, Pinyin – Simplified is added (ABC stays selected) | Setup Assistant is skipped, so the language is chosen at installation (on the computer route, by the recipe's `language`; see the [build guide](BUILD.en.md#custom-account-and-files)); other languages get no extra input source. Change both in System Settings → General → Language & Region and Keyboard → Text Input |
| Automatic login to the account set at installation, an administrator | On | Same as above |
| Wi‑Fi regulatory country | China (CN) | Set from the language and region chosen at installation (on the computer route, from the recipe's `locale`; see the [build guide](BUILD.en.md#custom-account-and-files)); changing the region in System Settings later does not affect it. To use the tablet in another country, choose that region at installation |
| SecureToken for the account | Software-backed | Both the default account and accounts created in Users & Groups get a software SecureToken (no security chip behind it, see [SECURITY](../SECURITY.en.md)), so LocalAuthentication flows such as Find My Mac can verify the local password |
| Lock delay | One extra system profile setting | Without a security chip the system locks the moment the screen turns off; with this setting, locking follows the native delay |
| AirDrop pairing codes | Off | With codes, devices on the same Apple Account do not see each other, see [above](#do-airdrop-and-handoff-work-while-signed-in-to-an-apple-account) |
| Apple Music HLS streaming (`noHLS`) | Off | Music's default HLS streams need Apple's security chip and do not play on the tablet; with HLS off, songs come as Apple's 256 kbps AAC files, and the system still checks the subscription. Lossless and Dolby Atmos exist only as HLS and are not available |
| Bluetooth GATT MTU | 512 (stock 527) | The detached official keyboard's HID report map over Bluetooth is 567 bytes, over ATT's 512-byte attribute limit; at an MTU of 517 the system reads only the first 516 bytes and neither keyboard nor trackpad works. Checked at every boot |
| Background services: watchdogd, mobileactivationd, prngseedd, modelcatalogd and ModelCatalogAgent, which download Apple Intelligence's models, and SoftwareUpdateNotificationManager, which announces macOS updates | Off | The first three do harm when they run on this tablet: they keep restarting, keep the programs that call them waiting, or make the kernel fail when they exit. macOS counts every Mac that is not a virtual machine as supporting Apple Intelligence and would download gigabytes of models for a Neural Engine this tablet does not have, so the models are not downloaded and Apple Intelligence's features show their models as unavailable; Spotlight and Siri work as usual. macOS updates cannot be installed here, so they are not announced. Touch ID, NFC, cellular and the like run as usual and find no hardware, as on a Mac without it. `image/disabled-jobs` lists each with its reason. An upgrade turns them off at boot too, and turns back on at boot a service that a newer version no longer turns off |

A new account's wallpaper is the built-in still picture Mac Blue: the animated wallpaper keeps about 164 MB of memory resident, about 100 MB of it graphics memory. The animated wallpapers are all still there and can be chosen in System Settings. The screen saver, password on wake and Spotlight are the same as on native macOS. Security differences are described in [security](../SECURITY.en.md).

## How do I copy and paste on the official keyboard cover

Press **Left Alt+C** to copy and **Left Alt+V** to paste. The cover follows the Mac layout: Command (⌘) sits on either side of the space bar, with Option (⌥) one key farther out. That makes the left `Alt` key Command and the `Win` key Option. Left `Ctrl` is still Control.

If you prefer **Win+C** and **Win+V**, you can temporarily swap Command and Option on both sides. This also changes right `Ctrl` from right Option to right Command. The example below targets only the attached cover, not Bluetooth keyboards.

With the cover attached, check the current mapping in Terminal:

```sh
cover='{"VendorID":0x22d9,"ProductID":0x3869,"Transport":"Serial","PrimaryUsagePage":1,"PrimaryUsage":6}'
hidutil property --matching "$cover" --get UserKeyMapping
```

**Continue only if exactly one device matches and `UserKeyMapping` is `(null)` or an empty list.** The next command replaces the entire `UserKeyMapping` list for that device. Run it in the same Terminal window:

```sh
hidutil property --matching "${cover:?}" --set '{"UserKeyMapping":[
  {"HIDKeyboardModifierMappingSrc":0x7000000E2,"HIDKeyboardModifierMappingDst":0x7000000E3},
  {"HIDKeyboardModifierMappingSrc":0x7000000E3,"HIDKeyboardModifierMappingDst":0x7000000E2},
  {"HIDKeyboardModifierMappingSrc":0x7000000E6,"HIDKeyboardModifierMappingDst":0x7000000E7},
  {"HIDKeyboardModifierMappingSrc":0x7000000E7,"HIDKeyboardModifierMappingDst":0x7000000E6}
]}'
```

The mapping expires when the system restarts or the keyboard service is removed. To undo it sooner, repeat the query and clear the list only if it still contains just the four mappings above:

```sh
hidutil property --matching "${cover:?}" --set '{"UserKeyMapping":[]}'
```

## How do I go on using the keyboard cover off the tablet

Log in and attach the cover. A few seconds later macOS shows "Connection Request from: OnePlus Pad 2 Pro Keyboard"; click Connect. From then on the cover types and points over Bluetooth when it is taken off, and returns to its contacts when it is attached.

If the request does not show up, or you clicked Cancel, take the cover off and attach it again. To stop using it this way, forget the device in System Settings › Bluetooth.

## How do I type and take a screenshot without a keyboard

Tap a text field and the on-screen keyboard rises; on the lock screen and at the login window it is always there, at the top of the screen. A click with a mouse does not raise it, and the keyboard icon in the menu bar opens or hides it at any time. In landscape, hold the hide key at the bottom right to split the keyboard into two halves, and hold it again to join them.

Press the power key and the volume key beside it together, briefly, for a picture of the whole screen, as ⇧⌘3 does.

If the keyboard of the lock screen or the login window does not show or does not respond, press the same two keys to get the system's own Accessibility Keyboard instead, and once more to go back.

## What if the stylus does not write

A stylus sends nothing to the screen until it gets a command from the tablet over Bluetooth. ErhaiPen, an application that runs once you log in, does this:

1. The first time, attach the pen to the tablet, then lift it off. For a pen that does not attach, keep it beside the tablet and open ErhaiPen once from Applications.
2. From then on the pen writes once you lift it off. While it is attached, the screen does not scan for a stylus.
3. For another pen, repeat step 1.

If it still does not write, run `erhai-pen status` in Terminal, without `sudo`. It lists every step from the Bluetooth connection to the screen receiving the pen; include all of its output when you open an issue. The common cases:

- `bluetooth  off`: turn Bluetooth on in System Settings > Bluetooth.
- `no command service`: the pen may have been paired again in another system. Forget it in System Settings > Bluetooth, then attach it once more and lift it off.
- `firmware none` with `scan type 0`: the pen's model could not be read. Set the type with `erhai-pen on 3`; the number runs from 1 to 6, and if you are not sure, try them in turn. The setting is kept across restarts. `erhai-pen on` goes back to choosing automatically, and `erhai-pen off` turns the stylus off.

## How to check the version

- In Terminal, run `ioreg -p IODeviceTree -n chosen -r -l | grep firmware-version`: `system-firmware-version` is the project version and 12-character commit, `firmware-version` the pinned DarwinBoot and UEFI commits.
- `uname -v` shows the kernel's project version and author. The project's kexts and the camera app also carry the project version and copyright in their Info.plist.
- `VERSION` in `/Library/Application Support/onepluspad-2pro-macos/` records the project version, commit and UTC build date; the same directory holds the notices and licenses of the project and its components (`NOTICE`, `LICENSE`, `LICENSES`, `components`). Like the project's apps and tools, this directory is in `BOOT.BIN` and is replaced by upgrades; to check the kernel actually loaded, use the two items above.

The project version has a single source, `VERSION` at the source root; the commit is the repository's Git commit at build time and does not cover uncommitted local changes. Set `SOURCE_DATE_EPOCH` at build time to fix the build date.

## How to collect logs

When you open an issue, include the version, the installation layout (`--layout`), the steps to reproduce and the relevant logs:

- **Version**: run `ioreg -p IODeviceTree -n chosen -r -l | grep system-firmware-version` in Terminal and copy the output, or attach the contents of `/Library/Application Support/onepluspad-2pro-macos/VERSION`.
- **System log**: soon after the problem, run `log show --last 10m --style compact > ~/Desktop/system-log.txt` and attach the file.
- **App crashes**: crash reports are in `/Library/Logs/DiagnosticReports` and `~/Library/Logs/DiagnosticReports`.
- **Kernel log**: `sudo dmesg > ~/Desktop/kernel-log.txt`.
- **The tablet restarted by itself**: soon after the restart, run `sudo sysctl -n machdep.sm8750_last_reset machdep.sm8750_last_panic > ~/Desktop/last-reset.txt` and `sudo sysctl -n machdep.sm8750_last_console > ~/Desktop/last-console.txt` and attach both files: the first says how the last session ended (an orderly restart, a kernel panic, a boot-guard reset) and which resets the power chip logged last (software or a watchdog, a drop of the supply voltage, overheating, a power fault, a key held down), the second is the kernel log from before the restart.
- **Charging is slow or does not start**: after unplugging the charger and before a restart, run `ioreg -r -c ErhaiPower -d 1 | grep LastCharge > ~/Desktop/last-charge.txt`, attach the file and name the charger model. It holds the last charge's path, peak power, duration and the profiles the charger offered.
- **The desktop suddenly returns to the login window**: WindowServer exited; it is not a restart. The graphics driver of 0.14.1 and earlier could cause this, so update to 0.15.0 or later first. If it still happens, attach the `WindowServer` report from `/Library/Logs/DiagnosticReports` with the matching time and the system log for that period.
- **Installation or upgrade errors**: attach the error screen's "Stopped at" and reason, and `EFI/erhai-installer/install.log` from the ESP (see [Opening an issue](INSTALL.en.md#opening-an-issue)); on the computer route, the complete terminal output of `tools/install`. Do not attach backup files.

Remove personal information such as serial numbers, Wi‑Fi network names and account names before attaching. Do not report security problems in public issues; see [security](../SECURITY.en.md).

## Where the bundled stock firmware comes from and what rights apply

The repository carries some stock files, in `firmware/vendor/erhai/` and elsewhere: the UEFI configuration, Adreno GPU firmware, Iris VPU video firmware, WCN7860 Wi‑Fi firmware, touch firmware, amplifier and sensor configuration, and the panel brightness configuration. They are taken unchanged from the official OnePlus Pad 2 Pro full update `OPD2413_11.C.34_1340_202607031844`; the Wi‑Fi board data the OnePlus Pad 3 uses, `WCN7860/opd2415/bdwlan.elf`, from the official OnePlus Pad 3 update `OPD2415_16.0.1.302(EX01)`. The source partition, member path and SHA-256 of every file are in [pins/stock-license-status.lock.toml](../pins/stock-license-status.lock.toml), together with the update's SHA-256 as `archive_sha256`.

These files are marked `LicenseRef-OnePlus-C34-Stock`. It records provenance only; it is not a license and grants no rights: the files remain the property of OnePlus, Qualcomm and their licensors, and their original terms apply. We found no license permitting redistribution, and knowing the source and hashes does not establish permission to redistribute. Adreno's `gen80000_gmu.bin` is additionally covered by Qualcomm's license distributed with linux-firmware, `LicenseRef-LICENSE.qcom`.

They are bundled because these files are identical on every OnePlus Pad 2 Pro, so users do not have to download the whole update and extract them. Per-device calibration, identity data and credentials are not in the repository; the installer reads them on your tablet. A rights holder who objects can open an issue asking for removal, and the files will be removed; they remain available in the update named above. The full text is in [LICENSES/LicenseRef-OnePlus-C34-Stock.txt](../LICENSES/LicenseRef-OnePlus-C34-Stock.txt).
