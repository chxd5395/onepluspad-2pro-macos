<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# AI assistant install procedure

[中文](AGENT-INSTALL.md)

This page is for an AI assistant that builds, installs, upgrades or recovers macOS on a OnePlus Pad 2 Pro (OPD2413), OPPO Pad 4 Pro (OPD2409) or OnePlus Pad 3 (OPD2415) for its user, and covers the computer route. Without a need for preset files, nothing has to be built: have the user follow [Installation](INSTALL.en.md#installation) on the tablet, where the computer only runs `fastboot boot installer.img` once and the language, region, administrator account and the size of each system are set on the tablet. A system installed with the tablet installer has no `--work` directory: the backup of stock Android is on the tablet's ESP, and updating, reinstalling macOS and restoring Android are done on the tablet too. This page gives only the order of decisions: what to check at each step, which command to run and what output means success. Facts, options and error handling are in [Installation, upgrades and recovery](INSTALL.en.md), linked section by section below; on an error, follow [Messages](BUILD.en.md#messages-on-the-computer-route) instead of guessing.

## Practices

- **Put the serial number in every command**: replace `SERIAL` with the serial number shown by `fastboot devices` itself, not with an `export`ed variable; many assistants run each command in a new shell, where the variable is gone.
- **Log long commands, run them in the background and wait for the end**: run builds and installations with `python3 -u` (unbuffered output), add `2>&1 | tee <log file>`, start them in the background and wait with one blocking wait until they finish. Do not interrupt them: an interrupted installation leaves the tablet in a state that needs `resume`.
- **Preview first, then execute**: run an installation, a macOS-only reinstallation, `update`, `resume` and `restore-android` once without the execute option, show the user the key lines of the preview, and add `--erase-android` or `--execute` only after the user clearly agrees.
- **Check the tablet with `fastboot getvar`**: `fastboot devices` does not tell the bootloader from fastbootd.
- **Use only the documented commands**: only `tools/install` changes partitions. Do not change the partition table or write `boot_a` or `macos` yourself with `sgdisk`, `fastboot erase` or `fastboot flash`. The one exception is the command in [Installation stopped midway](BUILD.en.md#installation-stopped-midway) that flashes back `backup/current/boot_a.img`; have the user confirm before running it. Never delete anything in a `--work` directory.
- **Do not**:
  - run `fastboot erase boot_a`: this tablet's ABL refuses `fastboot boot` when `boot_a` has no AVB footer, which blocks installation and recovery;
  - run the installer in fastbootd;
  - build with `--development` for a tablet in daily use: it opens an unauthenticated USB root shell, see [Security](../SECURITY.en.md);
  - upload or share the bundle or the build output: they hold Apple's files and account data.

How long each step can normally go without output:

| Step | Time without output |
| --- | --- |
| The build's `Desktop` step | Downloading Apple's files prints progress; assembling the system disk may print nothing for a long time |
| The first step of executing an installation or `resume` | Computing the SHA-256 of the bundle of about 22 GiB prints nothing (`update` checks only the boot components, which is quick) |
| `HOST fastboot … flash macos …` | Writing the system disk, up to 30 minutes |
| `SERIAL download …` | Downloading a partition from the tablet, up to 600 seconds each |
| After `HOST fastboot … boot …/boot-target.img` | The trial boot: the tablet starts macOS once and resets, up to 300 seconds |
| Waiting for the USB serial port of the RAM installer environment | Up to 120 seconds |

## Step 0: ask

Before touching the tablet, ask the user each of these and wait for the answers:

1. **What to do**:
   - fresh installation: erases the whole tablet;
   - `update`: upgrade to a new version, keeping the files and settings on macOS, Android and Linux; when the new version's system differs from the installed one, the system is replaced too;
   - reinstall macOS only: keeps Android and Linux, erases macOS;
   - recovery: inspect the state, resume an interrupted installation, restore stock Android.
2. **Model and storage**: OnePlus Pad 2 Pro (OPD2413), OPPO Pad 4 Pro (OPD2409) or OnePlus Pad 3 (OPD2415), 256 GB or 512 GB. For the OPD2409 and OPD2415 the build needs `--model opd2409` or `--model opd2415`. Not every 256 GB tablet has the same number of sectors: before building, have the tablet in fastboot and run the read-only `inspect` with the Release's `installer.img` to read `Disk: N sectors` (see [Capacity and partitions](BUILD.en.md#capacity-and-partitions)); build with `--disk-gib 256` when it is 60817408, otherwise with `--disk-sectors N`.
3. **Memory**: 8 GB, 12 GB and 16 GB all work; there is nothing to choose.
4. **Layout**: one of four, see the table in [Building the bundle](BUILD.en.md#building-the-bundle). `update` and a macOS-only reinstallation must use the installed layout.
5. **Partition sizes**: for a fresh installation, whether to keep the defaults; for `update` and a macOS-only reinstallation, whether the installation used `--android-gib` or `--linux-gib`, and the values.
6. **Installed version, layout and backups**: whether this project is installed, which version and which layout, and where the `--work` directory of that installation is. The user can see the version by running `ioreg -p IODeviceTree -n chosen -r -l | grep system-firmware-version` in Terminal on the tablet; the layout follows from the systems the boot menu lists (with the `macos` layout the menu appears only when a volume key is held at power-on). `update` reads the installed system disk and says in its preview whether it can upgrade it, keeping the files on macOS; see [Upgrading with update](BUILD.en.md#upgrading-with-update). If this project was installed before, every execution needs `--android-backup <earlier --work>/backup/android`; if that directory is lost, see [Preview first](BUILD.en.md#preview-first).
7. **Region**: the installed system defaults to Simplified Chinese, and Wi‑Fi follows China's (CN) rules. If the user is not in China or does not want the default account, write a recipe before building as the [build guide](BUILD.en.md#custom-account-and-files) describes, and add `--recipe` in step 2.
8. **Consent to erase**: before a fresh installation or restoring Android, tell the user exactly which data will be erased and add `--erase-android` only after a clear yes; before a macOS-only reinstallation, tell the user the files on macOS will be erased and add `--execute` only after a clear yes.

## Step 1: check the computer and the tablet

Get the source and check its version as in [Getting the source](BUILD.en.md#getting-the-source). `cat VERSION` must match the latest version on the Releases page. Run every later command in the source directory.

Check the computer:

```sh
python3 --version
ls -l /dev/kvm
id -nG
fastboot --version
```

The build needs Python 3.12 or newer and `/dev/kvm` with the current user in the `kvm` group; installation needs Python 3.11 or newer and `fastboot`. The build's first step checks the remaining programs. A Linux computer needs the udev rule; see [Install computer](BUILD.en.md#install-computer). Leave commands that need `sudo` (installing packages, joining the `kvm` group, installing the udev rule) to the user.

The build can take a long time, and the tablet need not wait in fastboot meanwhile: these checks can be done just before step 3. Have the user charge the tablet fully, [enter fastboot](INSTALL.en.md#entering-fastboot) and connect it, then:

```sh
fastboot devices
fastboot -s SERIAL getvar is-userspace 2>&1
fastboot -s SERIAL getvar current-slot 2>&1
fastboot -s SERIAL getvar unlocked 2>&1
```

| Output | Meaning | Next |
| --- | --- | --- |
| `is-userspace: no`, `current-slot: a`, `unlocked: yes` | Ready | Step 2 |
| `is-userspace: yes` | In fastbootd | `fastboot -s SERIAL reboot bootloader`, then check again, see [Entering fastboot](INSTALL.en.md#entering-fastboot); stop if Android starts. Judge the slot only once it says `is-userspace: no` |
| `current-slot: b` | Slot B is active | Without this project installed, return to slot A as described under [Tablet](INSTALL.en.md#tablet) and do not use `--set-active`; with it installed, recover as the [FAQ](FAQ.en.md#the-tablet-stops-in-fastboot-or-starts-android-without-the-boot-menu) describes, and do not install a ColorOS package |
| `unlocked: no` | Locked | Have the user unlock the bootloader first |
| `fastboot devices` prints nothing | The tablet is not in fastboot, or the cable or USB port is at fault | Have the user enter fastboot again |

## Step 2: build the bundle

Choose the options from the answers in step 0; they are explained in [Building the bundle](BUILD.en.md#building-the-bundle). The examples use the `macos` layout; for another layout, change `--layout` and `bundle-macos` in the later commands together. If this project was installed on the tablet before, rename the old bundle first to keep it; see [Upgrade](BUILD.en.md#upgrading-from-a-computer). Check first:

```sh
python3 -u tools/build bundle --prebuilt auto --layout macos \
  --inputs ~/erhai-macos/inputs --output ~/erhai-macos/build --dry-run
```

If it reports `Preflight found N problem(s)`, handle each line with the table in [While building](BUILD.en.md#while-building). When the check passes, build in the background:

```sh
python3 -u tools/build bundle --prebuilt auto --layout macos \
  --inputs ~/erhai-macos/inputs --output ~/erhai-macos/build 2>&1 | tee ~/erhai-macos/build.log
```

On the 256 GB model add the `--disk-gib 256` or `--disk-sectors N` settled in step 0 from its sector count, and any `--android-gib`, `--linux-gib` or `--recipe` the user chose. Success is a `Bundle: <path>` line in the log. On failure the log ends with a Python error; the last `==>` line above it names the step. After fixing the cause, run the same command again: finished parts are reused.

## Step 3: do what was asked

The tablet is in bootloader fastboot. Before each execution, check the three `getvar` values of step 1 again.

### Fresh installation

Preview:

```sh
python3 -u tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --layout macos --work ~/erhai-macos/install-1 2>&1 | tee ~/erhai-macos/install-1-preview.log
```

A good preview has these lines: `Proposed layout (all Android, Linux and macOS user data will be lost):` with the partition table after it, `Read-only plan. Add --erase-android to execute this destructive installation.` and `Returned to fastboot without issuing storage write commands.`. Also check:

- the sizes of `userdata`, `linux_*` and `macos` in the table match the user's choice;
- one line names the source of the stock Android boot partitions: `retain current stock triplet` (a stock tablet), `installer-device android-archive` (a tablet with only the Ubuntu project's dual boot) or `copy original host Android triplet` (`--android-backup` given). If this project was installed before, it must be the last one; see [Preview first](BUILD.en.md#preview-first);
- `--work` is a new, unused directory.

Show these to the user, and with consent to erase, execute:

```sh
python3 -u tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --layout macos --work ~/erhai-macos/install-1 --erase-android 2>&1 | tee ~/erhai-macos/install-1.log
```

Success is `Installation written and boot_a verified by temporary boot + full readback. Keep the host backup.`. The course of an installation is in [What happens during installation](BUILD.en.md#what-happens-during-installation). Layouts with Linux also need Ubuntu added as the `NEXT` lines say; see [Adding Ubuntu](BUILD.en.md#layouts-with-linux-adding-ubuntu).

### update

```sh
python3 -u tools/install update --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --work ~/erhai-macos/update 2>&1 | tee ~/erhai-macos/update-preview.log
```

The preview prints `Installed VERSION` and `Candidate VERSION` and ends with `Read-only update plan. Add --execute …`. A refusal ending in `install anew` means no upgrade is possible: go back to step 0 and choose a macOS-only reinstallation or a fresh installation. When the upgrade is possible, execute:

```sh
python3 -u tools/install update --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --work ~/erhai-macos/update --execute 2>&1 | tee ~/erhai-macos/update.log
```

Success is a summary line ending in `The Data volume was not written.` or `boot_a and the Data volume were not written.`, such as `ESP boot components updated. boot_a and the Data volume were not written.`. Details are in [Upgrading with update](BUILD.en.md#upgrading-with-update).

### Reinstalling macOS only

```sh
python3 -u tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-android-linux-macos \
  --layout android-linux-macos --work ~/erhai-macos/install-2 --keep-android-linux \
  --android-backup ~/erhai-macos/install-1/backup/android 2>&1 | tee ~/erhai-macos/install-2-preview.log
```

The preview must have `Proposed layout (Android and Linux are kept; macOS user data will be lost):`, `PLAN GPT unchanged` and `PLAN copy original host Android triplet …`, and no `erase userdata` or `erase metadata`. A refusal `Keeping Android and Linux needs partition …` means the size options are wrong: handle it as in [Messages](BUILD.en.md#while-checking-the-tablet-and-the-bundle), and do not switch to a fresh installation. With the user's consent, execute:

```sh
python3 -u tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-android-linux-macos \
  --layout android-linux-macos --work ~/erhai-macos/install-2 --keep-android-linux --execute \
  --android-backup ~/erhai-macos/install-1/backup/android 2>&1 | tee ~/erhai-macos/install-2.log
```

Success is a summary line starting with `Installation written`. Details are in [Reinstalling macOS only](BUILD.en.md#reinstalling-macos-only).

### Recovery

| Situation | What to do |
| --- | --- |
| The tablet's state is unknown | Read-only `inspect`; see [The tablet does not boot](BUILD.en.md#the-tablet-does-not-boot) |
| An installation stopped midway | Match the last output against the table in [Installation stopped midway](BUILD.en.md#installation-stopped-midway); the `resume` command the installer prints can be used as is, previewed first without the execute option |
| The system does not start after an upgrade | The boot firmware falls back to the previous version by itself; otherwise see [The tablet does not boot](BUILD.en.md#the-tablet-does-not-boot) |
| It stops in fastboot and `fastboot boot` fails with `Load Error`, or it starts Android without the boot menu | `inspect` and `resume` cannot start the installation environment in this state. First make the bootloader start slot A again as the [FAQ](FAQ.en.md#the-tablet-stops-in-fastboot-or-starts-android-without-the-boot-menu) describes, then run `update` once with this version, which marks slot A as started successfully |
| The user wants stock Android back | `restore-android`: preview first, add `--erase-android` after consent to erase; see [Restoring Android](BUILD.en.md#restoring-android-from-a-computer) |

## Step 4: after installation

The installer restarts the tablet at the end. On a Linux computer, a USB network interface with MAC address `02:50:49:41:4e:03` appears once macOS is up, which indicates that macOS started:

```sh
ip -o link | grep -i 02:50:49:41:4e:03
```

Then have the user run `sw_vers` in Terminal on the tablet to confirm `27.3.1` and `26C91`, and `passwd` to change the default password. Remind the user to keep the whole `--work` directory and the bundle. If the log of the installation or upgrade has `WARNING boot_a is not marked as started successfully`, pass the commands in that warning on to the user: they are needed if the tablet later stops in fastboot. The rest is in [After installation](BUILD.en.md#after-installation).
