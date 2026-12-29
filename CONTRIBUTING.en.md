<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Contributing

[中文](CONTRIBUTING.md)

## Purpose and method

This project makes this tablet look like a Mac to macOS while using the hardware's own capabilities in full. Every change removes one gap between our system and one of two references:

- **macOS behaviour reference**: a real Mac running the same macOS version — the path stock components take, the inputs they read and the responses they expect.
- **Hardware behaviour reference**: the hardware's own ratings and specifications, read through this tablet's Linux drivers, device tree and vendor source. Vendor policies and Android software restrictions are not references; keep only limits required by hardware ratings, regulations or preventing irreversible damage.

We work from first principles: state the gap as a concrete difference from a reference, and derive the change from citable facts — a register, a specification clause, a line of a driver, the input a stock component reads — not from whatever made the symptom go away. We apply Occam's razor: take the change with the least mechanism and delete every line the fix does not need. We fix at the root-cause layer: the first divergence from the reference, in the module that owns it. Ten lines at the origin beat five hundred that compensate for a symptom, and we would rather ship a release later than merge a workaround.

Four questions frame every change, from the plan to the pull request:

1. **What is the gap, and is it worth closing?** What users lose, with evidence (logs, register readings, measurements or a concrete source defect). If no loss can be named, do not make the change. The result must work end to end; when a prerequisite is missing, the prerequisite is the work. Without a root cause, an issue with evidence helps more than a pull request.
2. **Where does the gap begin?** See [Before writing code](#before-writing-code).
3. **What is the least mechanism needed?** See [Design rules](#design-rules).
4. **How do we know it works?** See rule 6, [Regression and performance](#regression-and-performance) and [Self-review](#self-review-before-opening-a-pull-request).

The rules govern what we merge, not your tools or method. Where judgement is needed they say what to weigh, and a design that departs from the reference is welcome when the pull request shows why the reference does not apply.

## Before writing code

**Choosing a problem.** Maintainers file the defects they have located and the work they plan as issues whose titles begin with `[Task]` ([maintainer issues](https://github.com/yzddmr6/onepluspad-2pro-macos/issues?q=is%3Aissue+is%3Aopen+author%3Ayzddmr6)), each stating the root cause or gap, references, a proposed fix and acceptance criteria. Choose from these first: they answer most of the four questions, and your plan can build on the issue. Anyone may take one: leave a comment on the issue and start, with no need to wait for assignment. An issue someone has already taken stays open to others; read its progress first, and you may work together. Open a draft pull request linked to the issue early so that others can see the progress.

Most rework on past pull requests came from code written before its reference was found. Do three things first and record the results in your plan.

1. **Find the reference.** For hardware behaviour, read the driver and device tree in [linux-sm8750](https://github.com/yzddmr6/linux-sm8750) at its latest release and note the file and line of every register, bit, sequence, timeout and limit you will use; the [subsystem table](docs/ARCHITECTURE.en.md#how-each-subsystem-is-implemented) names the driver for each subsystem. For macOS behaviour, establish what the stock component does on a real Mac of the model this tablet presents (`boards/erhai/board.toml`) — the keys it reads, the service it waits for, the call it makes — from the binary, Apple's open-source releases or a real Mac's IORegistry. Record the reference before writing code; sources looked up afterwards to justify a comment are where wrong citations come from.
2. **Check for overlap.** Search open pull requests, including drafts, open issues and the roadmap in the README; maintainers' work in progress is on `dev` and topic branches and noted in the matching issue. If someone is already on it, build on that work or comment there.
3. **Find what this repository already has.** Search for the register names, addresses, property keys and helpers involved, and read the owning module ([Architecture](docs/ARCHITECTURE.en.md#repository-layout-and-where-changes-go)), `drivers/common/` and `boards/<board>/board.toml`. Extend existing code and follow the precedent of earlier changes of the same kind.

Then write a short plan answering the four questions with these references, run `tools/pr-check --plan <file>`, and give its output to a fresh session to challenge before you edit code. Open a [design issue](.github/ISSUE_TEMPLATE/design.yml) instead, and wait for a reply, when any question cannot be answered with concrete evidence, the change exceeds about 300 changed non-test lines or two modules, or it widens a security or containment boundary.

## Design rules

Each rule gives its reason and a way to check your own change; the [examples](docs/contributing-examples.en.md) show each with code from real pull requests.

1. **Fix where the gap begins, using the facts the system already reports.** A fix above the origin — a translation layer, a vote, a retry, a heuristic, a special case for one producer — must grow with every new symptom; a fix at the origin closes the whole class. Hardware, firmware and stock components often report directly what such code would guess: a palm flag, a power-down-complete bit, a firmware estimate, an interrupt. *Check:* name the reference line your change makes us match. If you cannot, or your code compensates for a behaviour instead of removing its cause, ask "why" one layer further down. Before writing a filter, estimator, timing window or classifier, search the driver and the stock component for a field that already carries the answer.
2. **Every number has a source, with the source's value and meaning.** Delays, timeouts, retry counts, poll intervals, thresholds and limits decide behaviour as much as code does, and a wrong one fails only where nobody tested. *Check:* cite each new number's source (Linux driver file and line, stock firmware, specification clause or datasheet section) and confirm it has the same value and role there; a link-silence timeout is not a retry interval. A value measured once on one device, or taken from another board or project, is not a source. A limit below the hardware's capability, like any deliberate departure from the source, needs a hardware reason in a comment. Board parameters hold for every memory size.
3. **One path: no switch, mode or fallback the reference lacks.** Each switch doubles the states to test and usually means the deciding fact has not been found. *Check:* for each new boot-arg, NVRAM or configuration key, mode, debug file, fallback path or recovery state machine, name the fact that decides it: if the code can read it, read it; if it is fixed, implement that one behaviour; if it is unknown, find it out first. Handle only failures that occur in the real system: say how each error path is reached, fail cleanly with a clear message, and leave the user no worse off than before.
4. **One fact, one implementation, in the module that owns it.** Copies drift apart, and work in the wrong layer duplicates or fights the owner. *Check:* board facts live in `board.toml`, shared driver helpers in `drivers/common/`, and each duty in the component that owns it on a real Mac (a battery driver publishes what the gauge reports; averaging belongs to macOS power management). Extend the existing helper or hardware path instead of writing a second; change a driver's existing patch file instead of stacking another on it, and the source itself of a driver imported as an upstream tree. Never special-case one device in shared code.
5. **No compatibility or migration code for older versions.** An update keeps the user's data and settings; beyond that, releases promise no compatibility with each other. Such code runs on every boot for a state only some devices have, and stops being tested after the release that needed it. *Check:* does any line exist only because an older version left different files, paths, formats, layouts or settings? Correct the state where it is produced (the image seed or the installer), and when the change is incompatible, say in the "Upgrading" section of the release notes whether it needs a reinstall of macOS only or a new installation.
6. **Tests and claims must be able to fail.** A test that cannot fail proves nothing yet costs upkeep; a description that says more than the diff misleads the review. *Check:* for each new test, name the defect it would catch and confirm it fails on the old code or on a plausible mistake; asserting that a configuration value equals itself does not qualify. Match evidence to the problem: a deterministic bug needs a unit test and review; an intermittent one, a reproducer and repeated counts; a performance change, the measurements under [Regression and performance](#regression-and-performance). Back each sentence of the description with a line or a measurement, test in the project's build environment, and state what was not tested.
7. **Fix the class, not the instance, and do not stack fixes.** A fix limited to the reported case leaves the same cause to surface elsewhere, and a workaround added on top of an earlier one makes the next fix harder. *Check:* define the class by its root cause, not its symptom, and find every place with the same cause (the same register sequence, helper, pattern or assumption in other drivers and tools); fix them in the same change or list them in the pull request. Once the root cause is fixed, remove the workarounds added for it (delays, retries, slowed polling, special cases) and list what was removed. If the change holds only because of another patch, or needs a later commit to correct itself, return to the root cause and redesign instead of adding a layer; a regression found after merge is fixed at its cause, not with a patch on the earlier fix.

## What is not merged

These led most often to pull requests being closed or rewritten; most have an entry in the [examples](docs/contributing-examples.en.md).

- A change with no demonstrated user loss, or one that cannot work end to end because a prerequisite is missing.
- A workaround above an origin that can be identified.
- A number with no source, or with a source whose value or meaning differs.
- A switch, mode, fallback or state machine the reference does not have.
- Compatibility or migration code for older versions, layouts or data.
- A second implementation of something in this repository or in an open pull request.
- A test that cannot fail, or a description that claims more than the diff and evidence show.
- A wider security or containment boundary without an agreed design issue.
- A change that makes any regression item or related metric worse, or a fix stacked on an earlier fix.
- Anything that breaks the hard rules below.

An unusual design is not on this list. If the reference does not apply — the hardware differs, macOS expects something the reference cannot provide, or the source is wrong — say so with the evidence, and the change will be reviewed on its merits.

## Regression and performance

A change is merged only when it fixes its problem and nothing else gets worse. The pull request shows both.

1. **Host tests.** `tools/pr-check` runs every host test the commits touch, and a release runs each one its commits touch once, on the tree it ships. A new test fails on the code before the change.
2. **On the device.** On your own tablet, test the scenario the change affects before and after the change, then the basic functions: boot to the desktop, touch, display sleep and wake, system sleep and wake, Wi‑Fi reconnection, audio playback and charging. The pull request lists what was tested, with the results, and what was not.
3. **Maintainers' regression run.** Before a change goes into a release, maintainers run an automated regression on a tablet covering boot and the desktop, touch, display and system sleep and wake, hardware video encoding and decoding, audio, Bluetooth, file sharing, the 120 Hz frame rate, the hardware cursor, idle power, thermal response and log volume. A change that makes any of these worse than `dev` before it is not merged until it is fixed at the root cause.
4. **Performance and power.** Before measuring, state the metric, the tool and the conditions (scene, screen brightness, power source, starting temperature, background load). Give three sets from the same tool and conditions: before the change, after it, and this tablet under Ubuntu. Measure a metric that varies at least five times per set and report the median and range; a single run is not a result. Report the related metrics as well, to show the gain did not cost another: frame rate and latency for a CPU saving, idle power and temperature for a speed-up.
5. **Comparison before a release.** Before every release, maintainers measure the version to be released with the same script, on the same tablet, as the last one was before its release: the frame rate while dragging a window, scrolling a page, opening Mission Control and playing a video; touch latency; the launch time of common apps; Speedometer; CPU, memory and storage; what the graphics driver's operations take; and the whole tablet's power in four everyday scenes: a still desktop, reading a web page, watching a video, and with the display off. A line that got worse is measured again on both versions, one after the other. The results are also held against the best of the earlier versions, so that small losses do not add up. A version with any line worse is released only after the cause is fixed.

## Self-review before opening a pull request

1. **Hard checks.** Run `tools/pr-check --pr-body <description file>` and fix every FAIL, rewriting commits until none remain; confirm that each commit builds with `tools/build`. It runs the mechanical checks, the documentation's links and language pairs among them, and the host tests the commits touch, fetching the public inputs those need at their pinned commits; CHECK lines go to the review. CI runs this same command on every pull request; only a test that needs Apple's files, or a test environment built beforehand (the shader compiler's, see [Build: Checks](docs/BUILD.en.md#checks)), is skipped there, with a NOTE saying so.
2. **Tiered self-review.** Scale the review depth to the change's size and risk:
   - **Lightweight self-review** (single module, `<= 100` effective changed non-test code lines, and no concurrency, IRQ, DMA, lock, power/lifecycle-state, or ABI/security-boundary changes): full `T1–T6` tables are not required; paste the `tools/pr-check` result (`0 FAIL`) together with a concise root-cause and verification note covering constant sources, single-path behaviour, memory safety, overlap check, and pre-fix failing test verification.
   - **Full adversarial self-review** (`> 100` effective changed non-test code lines, cross-module changes, or any concurrency, IRQ, DMA, lock, timer, power/lifecycle-state, or security-boundary change): give the whole output of `tools/pr-check --review --pr-body <description file>` to a fresh session without the context in which the code was written (preferably a stronger model or one from another vendor, able to open the repository and cited sources), fill in the `T1–T6` adversarial self-review tables per the [review prompt](.github/review-prompt.md), and resolve every non-`OK` row until the verdict is `ACCEPT` (or answer remaining objections in the pull request).
3. **Description.** Fill in the [pull request template](.github/pull_request_template.md) and paste the concise self-review note or final `T1–T6` tables into its Self-review section.

Testing on a device is yours to do. Nothing in this repository's documentation authorises a tool or agent to flash, wipe or reboot a device.

## Process

### Workflow

- **One gap per pull request** (one topic), based on the latest `dev` and opened against `dev` (`main` only takes `dev` at a release); a design issue first in the cases listed under [Before writing code](#before-writing-code).
- **Responding to review**: default to evidence or deletion. Before introducing a recovery, retry, timeout or fallback, explain how the failure it guards against happens in the real system. In a revision, list every mechanism added since the previous version.

### Layered naming standard

- Names that stock macOS components match or look up are macOS's interface and stay as macOS expects them: IOKit personalities, services a user-space component finds by class or property, and class names the system expects (such as `AppleSmartBattery`). This rule binds only such names.
- This project's own `Sm8750*` / `Erhai*` classes, service names and `sm8750-*` / `erhai-*` boot-args are not a stable interface during preview; changes may rename them and note it in the release notes.
- All **new** SM8750 / Adreno 830 SoC-common directories, classes, and headers must use `Sm8750*` / `Adreno830*` (`sm8750_*` / `adreno830_*`).
- All **new** OnePlus Pad 2 Pro board modules and user-facing tools must use `Erhai*` / `erhai-*`.

### Hard rules

These rules have no exceptions:

1. **No bypassing checks.** Never disable or relax a check, test, assertion, compiler warning or security policy to pass, and never change a hash without changing the input it protects.
2. **No dead code or patch-on-patch history.** Leave no commented-out code, `#if 0`, switch reserved "for later" or leftover debug log. History must read as if you got it right the first time: no later commit rewriting lines an earlier one added, no "address review" commits, and no out-of-topic reformatting, renaming or refactoring.
3. **Commit and licence form.** Each commit is one logical change that builds on its own, with an English message (`area: summary`, at most 80 characters, body saying why). C follows the Linux kernel coding style, other languages the file they are in; comments say only what the code cannot, why and where a number comes from, in a line or two, with no process, history, dates or test runs and no restatement of the code. Commit under your own identity; AI-assisted work carries a `Co-Authored-By:` trailer with the model's full name and version (for example `Claude Sonnet 4.5 <noreply@anthropic.com>`), and the pull request's AI assistance section names every tool and model that took part and what each did, including one used only for the self-review or the description. A pull request that used AI does not say "None" there or give a vendor or product name alone; `tools/pr-check` checks this. Never add `Signed-off-by:`, `Tested-by:` or `Reviewed-by:` for anyone. Every file carries an SPDX identifier, in the file or in a sibling `.license` file.

### Sources, data and storage

1. **Imported code** keeps its authors, dates, messages and licence, adds an `Origin:` line with the source repository and commit, and is recorded in `NOTICE` and `pins/`; an upstream tree imported whole records the repository, commit, upstream paths and licence in an `ORIGIN.toml` at its root instead, from which `tools/upstream-diff` shows and merges later upstream commits. Local changes go in separate commits. The import commit, and a commit applying this repository's existing patches unchanged to the imported tree, carry `Origin:` (the latter naming the commit and paths of the patches) and change only the tree with the `ORIGIN.toml`, the patches it replaces, and the build and registration files that follow (`NOTICE`, `pins/`, the build scripts and their tests, the host test list); `tools/pr-check` does not check their lines in the tree line by line, and the size limits (about 300 lines, two modules) do not count such commits. Later local changes in these trees carry no `Origin:` and are checked in full.
2. **Stock firmware** shared by the model may go under `firmware/vendor/`, with the stock image, member path, SHA-256 and licence information.
3. **Never in commits, issues, pull requests or attachments**: Apple restore image members, kernel collections, system volumes and boot images containing them; serial numbers, wireless addresses, per-device calibration and identifiers; credentials, private keys, personal paths and session logs. Scripts that obtain such inputs locally are welcome.
4. **Storage safety.** Code that can write internal storage accepts only the macOS partitions: Apple APFS type GUID and the name `macos`. Everything else is refused at run time, and default drivers do not enable writing. Host install tools may lay out the dedicated `macos_esp` after checking its EFI type GUID and name; boot partitions are handled by the explicit coexistence install flow. The standalone host installer, after the user passes `--erase-android` explicitly and host backups are complete, may adjust userdata and the Linux/macOS partitions after it in the GPT according to the known layout, erase userdata/metadata and write boot_a; only when restoring the stock triplet may it write init_boot_a and vendor_boot_a. Once boot_a is known to be written correctly, the installer may change the A/B attribute bits of `boot_a`'s entry in the partition table of the disk that holds it, to mark it as started successfully; no byte but those bits and the CRCs over them changes. All other partitions stay read-only.

### How pull requests are handled

Maintainers triage pull requests across three ROI tiers:

- **Tier 1 (merged directly, finished by maintainers)**: sound root cause and architectural layer (`tools/pr-check` passing, constants sourced, tests able to fail); minor style, citation, test, or edge-case issues fixable in `<= 15` minutes are merged and polished directly by maintainers without review round-trips.
- **Tier 2 (one structured review)**: sound architectural layer and direction, with `> 15` minutes of rework needed; maintainers post all blockers in one structured pass.
- **Tier 3 (closed and redirected)**: wrong architectural layer, ungrounded delays/retries/polling/switches, missing prior design agreement on oversized changes, or review/audit effort exceeding a clean root-cause implementation; maintainers explain the root cause and close promptly (when the evidence is valuable, maintainers implement a clean root-cause fix and credit `Co-Authored-By:` if code carries over, or `Reported-by:` / `Suggested-by:` otherwise).
- Pull requests that fix a maintainer issue are reviewed first.
- An issue with only evidence (logs, register readings, steps to reproduce) is a good contribution too.
