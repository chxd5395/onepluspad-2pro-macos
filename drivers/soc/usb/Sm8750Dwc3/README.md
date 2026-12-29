# Sm8750Dwc3

A USB device-mode debug channel for native macOS 27 on piano: the DWC3 controller behind the USB-C port, taken over from
the UEFI in device mode, enumerates on the Mac as CDC-ACM serial ports.

- port 0, the kernel console: the console log streamed live (replayed from boot when the Mac opens the port) and a kernel
  monitor (`help`, `usb`, `ioreg`, `peek`, `args`, `reset`, `panic`, ...);
- port 1, the user pipe `/dev/sm8750usb` (`sm8750-usb-shell=1`), for `tooling/native/sm8750-usb-shell` (a shell) or `log stream`;
- port 2, only with `sm8750-usb-hid=1`: input from the Mac (`tooling/native/erhai-buttons.py`) into a keyboard and a pointer HID
  device (`Sm8750UsbHID`, ErhaiKeyboard's report descriptors);
- only with `sm8750-usb-net=1`: a CDC-NCM network function after the ports, an Ethernet link to the Mac (the Mac's own NCM
  driver; on the tablet `Sm8750UsbNet`, an IOEthernetController, not built-in: en0 is the built-in Wi-Fi's).

Design, hardware facts, boot arguments, test plan and the Mac-side commands: `docs/drivers/usb-device-debug.md`.

| File | What |
|---|---|
| `Sm8750Dwc3.cpp` | the IOService on IOPlatformExpertDevice; read-only probe, takeover, log tail, monitor, `/dev/sm8750usb`, the HID devices and their command thread |
| `Sm8750UsbNet.cpp`, `UsbNet.h` | the network function's macOS side: the IOEthernetController, its frame queues and receive thread (`sm8750-usb-net=1`) |
| `Dwc3Gadget.h` | portable DWC3 gadget core: event buffer, EP0 (chapter 9, CDC-ACM and CDC-NCM requests), bulk transfers, NTBs, EP0 trace and watchdog |
| `UsbDescriptors.h` | composite device, two or three ACM functions (IAD) and optionally the NCM function, USB 2.0 high/full speed |
| `Ncm.h` | NTB16 writer and parser, NTB parameters, NCM request codes, the frame queue, portable |
| `TxFifoPlan.h` | the TX FIFO layout of the IN endpoints in use (with the network function), portable |
| `HidInput.h` | the input port's line protocol (K/C/P/R/?) and line framing, portable |
| `SmmuStream.h` | SID 0x40 through a VA64 bypass context bank of the apps SMMU |
| `UsbIdle.h` | when the USB thread's wait has a timer, and the core interrupt handler's decision, portable |
| `UsbHandoff.h` | the controller hand-off to Sm8750UsbHost's host mode (`sm8750-usb-handoff=1`, default off): the platform function's asks and states, the USB thread's decision, portable (`docs/drivers/usb-host.md` §6.6) |
| `UsbCold.h` | the cold start (`sm8750-usb-cold`, default auto): the inherited state read and judged, then GDSC/clocks, stop, the rails (RPMh under Sm8750Gpu's DRV-2 lock), the eUSB2 repeater and the M31 PHY from this driver's own tables; the test hook (`sm8750-usb-cold-sim`) and the link watch, portable (`docs/drivers/usb-device-debug.md` §17) |
| `Dwc3Regs.h`, `Sm8750UsbHw.h` | register facts, with their sources |
| `tests/` | host tests: the gadget core (2 and 3 ports, without and with the network function; the ACM-only descriptors against their pre-network bytes), NTB16 and the TX FIFO plan, the SMMU planner, the input parser, the wait's timer, the hand-off decisions, the cold start against a model of the USB hardware (`tests/run.sh`) |

Build: `tooling/k27/build-native-sm8750-dwc3.sh` (host tests, the objects, the import check, the Sm8750UsbNet vtable check). Sm8750Dwc3 is in
`configs/k27-native-kexts.txt` and inert without `sm8750-usb`. Sources and licences: `UPSTREAM`, `LICENSE` (BSD-2-Clause-Patent).
Battery: the USB thread sleeps until the core's interrupt (SPI 133) or a producer wakes it. A 1 s timer backs the interrupt up only
while a host is on the link.
Host mode: with `sm8750-usb-handoff=1` Sm8750UsbHost may ask this driver to release
the controller (the device controller stopped, its event interrupt masked, the USB thread parked) and to reclaim it (the clocks
re-read, the whole takeover again); without it the controller is this driver's for the whole boot. The VBUS/session override store
re-reads the core's clocks right before it.
Port state: the VBUS/session override is on for a computer or a charger, as UCSI reports the partner (`power/UsbcWake.h`), and off for
an empty port or a peripheral; with no UCSI status within 15 s of the takeover it is on.
Normal boot path: the takeover no longer relies on what ABL fastboot leaves. `sm8750-usb-cold=auto` (default) reads the
inherited state and runs a cold start when it is not a running device controller, plus a link watch (no bus reset within 15 s of
a computer or a charger on the port: a cold start; at most 3 a boot). It takes Sm8750Gpu's GCC vote and DRV-2 lock words, so
Sm8750Gpu is a library of `Sm8750Dwc3.json`. `sm8750-usb-cold=0` is the takeover of before.
