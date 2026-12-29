<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Capabilities and figures

[中文](CAPABILITIES.md)

This page lists the supported formats, the specifications and the measured figures one by one; the [front page](../README.en.md#status) has the overview of what is supported. The figures are those of the OnePlus Pad 2 Pro with 16 GB; "Linux" is Ubuntu on the same tablet.

[Overview](#overview) · [Power and scheduling](#power-and-scheduling) · [Processor, memory and storage](#processor-memory-and-storage) · [Graphics and compute](#graphics-and-compute) · [Video](#video) · [Display](#display) · [Sound and cameras](#sound-and-cameras) · [Input](#input) · [Connections](#connections) · [Charging and sleep](#charging-and-sleep)

## Overview

| Hardware | Coverage |
| --- | --- |
| CPU | 8 of 8 cores at every frequency step, up to 4.32 GHz |
| GPU | 14 of 14 frequency steps, 160–1100 MHz; Metal 3 and Metal 4, with 99.87% of the system's shaders compiling |
| Video decoding | 4 of 4 formats: H.264, HEVC, VP9 and AV1 |
| Video encoding | 2 of 2 formats: H.264 and HEVC |
| Screen | 3392 × 2400 at 90, 120 and 144 Hz |
| Speakers, microphones | 6 of 6 speakers, two microphones |
| Cameras | 2 of 2 |
| Sensors | Ambient light, colour temperature, acceleration and cover; the gyroscope and the magnetometer are not offered to macOS |
| Deep sleep | The chip's core power domain off and the memory in self-refresh, as in Linux |

Compared with Linux on the same tablet:

| Figure | macOS | Linux |
| --- | ---: | ---: |
| Integer throughput, one thread (million a second) | 470.8 | 451.5 |
| Integer throughput, eight threads (million a second) | 3,214 | 3,250 |
| Memory bandwidth, copy with eight threads | 41.1 GB/s | 44.7 GB/s |
| Memory bandwidth, triad with eight threads | 45.4 GB/s | 48.3 GB/s |
| Scrolling a web page at 120 Hz | 115 frames/s | 112.5 frames/s |
| Dragging a window at 120 Hz | 112 frames/s | 113.8 frames/s |
| Playing 1080p60 video | 60 frames/s | 59.7 frames/s |

## Power and scheduling

| State | Power |
| --- | --- |
| A night asleep | About 2% of the battery |
| Screen on and idle, whole tablet | About 2 W |

About 99% of the time asleep is spent in deep sleep.

| Measure | How it works | Effect |
| --- | --- | --- |
| Placing work | Background work runs on the six more efficient cores only; foreground apps may use all eight | Eight background threads: whole tablet 16.0 → 9.0 W, hottest core 102 → 68 °C |
| CPU frequency | The two groups of cores follow their own load, from 384 MHz; a touch or a key raises them briefly | On an idle desktop the two groups spend 72% and 86% of the time at their lowest frequency |
| CPU power | Cores without work are switched off, then the whole group | |
| GPU | 14 steps that follow load and frame time; 160 MHz when idle, and switched off after 4 seconds without work | |
| Memory | Its frequency follows what the screen, CPU, GPU and storage need | Idle tablet 3.8–4.1 → 3.2–3.3 W |
| Shared supply | At its low level unless the GPU needs more | Idle tablet down to 3.0 W |
| Screen | Drops from 120 Hz to 30 Hz about 0.1 seconds after the picture stops moving, and returns at once with a touch, a key or a change | About 0.87 W less |
| Picture output | The GPU writes the picture compressed and the display controller reads it as it is, without a copy | |
| Video | The codec unit takes the lowest of its seven frequencies that is enough and powers down between frames | 0.4–0.5 A less battery current than software decoding while playing 1080p60 |
| Devices | Touch, USB, keys, cameras and radios wake the system by hardware interrupt; the storage link sleeps after 150 ms without work; cameras and amplifiers are off when unused | 73% (front) and 84% (rear) fewer wake-ups during a camera preview |
| Low Power Mode | CPU up to about 2.4 GHz, GPU up to 607 MHz | Hottest core at full load 104 → 56 °C, with about a third less performance |

## Processor, memory and storage

| Item | Specification or figure |
| --- | --- |
| CPU | Six cores up to 3.53 GHz and two up to 4.32 GHz; no slow-down in 60 seconds of full load on eight threads |
| Temperature at which it slows down | CPU 118 °C, GPU 105 °C, the chip's own limits |
| Memory | 15.26 GB available on 16 GB models; memory compression and encrypted swap |
| Memory pages | 16 KiB for 64-bit programs, as on a Mac with Apple silicon |
| Storage, sequential read | About 4.35 GB/s (queue depth 8), 99% of Linux on the same tablet |
| Storage, sequential write | About 2.55 GB/s |
| Storage, 4 KiB random read | About 107,000 a second (queue depth 32) |

## Graphics and compute

The GPU driver is [TurnipMetal](https://github.com/yzddmr6/TurnipMetal); its [architecture](https://github.com/yzddmr6/TurnipMetal/blob/main/docs/ARCHITECTURE.en.md) describes the design, the features and the limits.

| Item | Supported |
| --- | --- |
| Metal | Metal 3 and Metal 4; GPU families Apple 1–3, Mac 1–2, Common 1–3 and Metal 4 |
| Geometry | Tessellation, object and mesh shaders, vertex amplification, variable rasterization rate |
| Ray tracing | In hardware: triangles, bounding boxes, instances in several levels, intersection functions and queries |
| Pixels | Tile shaders, imageblocks, raster order groups, programmable blending, 2, 4 and 8 samples |
| Resources | Sparse heaps, buffers and textures, argument buffers, indirect command buffers; textures up to 16,384 × 16,384 |
| Shaders | Function tables, binary functions, dynamic libraries |
| Other graphics interfaces | OpenGL and OpenCL; WebGL 2 and WebGPU in Safari |
| Compute frameworks | Core ML, MPSGraph, Metal Performance Shaders; PyTorch, MLX, llama.cpp |
| Memory for the GPU | 11.25 GiB in total and 8.25 GiB for one app on 16 GB models |

| Figure | Value |
| --- | ---: |
| Functions of the system's shaders that compile | 26,956 of 26,990 |
| MotionMark 1.3.1 (Safari, browserbench.org) | about 4,500 |
| Submitting a small job and waiting for it | 32 µs |
| Ray tracing: building the structure for 524,288 triangles | 24.6 ms |
| Mesh shaders: drawing 10,000 meshlets | 1.70 ms |
| MLX running Qwen3 0.6B (4-bit) | 75 tokens/s |
| MLX matrix product in single precision, 2048 × 2048 | 286 GFLOPS |
| Recovering from a GPU hang without a restart | About 7 ms |

## Video

The hardware codecs are part of the system's VideoToolbox; Safari, Chrome, Firefox and the system's apps use them directly.

| Format | Decode | Encode | Profiles | Largest size |
| --- | :---: | :---: | --- | --- |
| H.264 | ✅ | ✅ | Baseline, Main, High, 8-bit | 8192 × 4352 |
| HEVC 8-bit | ✅ | ✅ | Main; decoding also Main Still Picture (HEIC photos) | 8192 × 4352 |
| HEVC 10-bit | ✅ | ✅ | Main 10 | Decoding 8192 × 4352, encoding 4096 × 2176 |
| VP9 8- and 10-bit | ✅ | — | Profiles 0 and 2 | 4096 × 2304 |
| AV1 8- and 10-bit | ✅ | — | Main | 8192 × 4352 |

- **At once**: 16 streams, encoding and decoding together, up to the rate of 8K at 60 frames a second in total.
- **Encoding speed**: 319 frames a second for 1080p H.264.
- **Rate control**: average bit rate with an optional peak, constant bit rate and constant quality, 64 kbit/s to 245 Mbit/s.
- **Low-latency encoding**: for remote desktops and video meetings, in H.264 and HEVC, with two long-term reference pictures and two temporal layers. The median delay of HEVC at 720p and 60 frames a second is 3.9 ms.

Video is 4:2:0 and progressive in both directions. The chip has no VP9 or AV1 encoder.

## Display

| Item | Specification or figure |
| --- | --- |
| Built-in screen | 13.2 inches, 3392 × 2400, P3 wide colour; 90, 120 and 144 Hz, 120 Hz by default |
| Scaling | Five HiDPI sizes: 1908 × 1350, 1696 × 1200, 1484 × 1050, 1272 × 900 and 1060 × 750 |
| Automatic adjustment | Automatic brightness, True Tone, Night Shift, rotation in four directions |
| Delay from touch to picture | 6.14 ms |
| Mouse pointer | Drawn by the display hardware; moving it does not redraw the desktop |
| External display | One, extended or mirrored; up to 5120 × 2880 at 60 Hz or 2560 × 1440 at 144 Hz uncompressed; Display Stream Compression (DSC) for more, such as 3840 × 2160 at 120 Hz |
| DisplayPort | 1, 2 or 4 lanes, up to 8.1 Gbit/s a lane |
| Cover closed | With power and an external display connected, closing the keyboard cover turns off only the built-in screen |

## Sound and cameras

| Item | Specification or figure |
| --- | --- |
| Speakers | Six, stereo at 48 kHz; left and right follow the screen's orientation |
| Microphones | Two, stereo at 48 kHz |
| Other sound devices | Digital USB headphones and sound cards, external displays, Bluetooth headphones |
| Cameras | One front, one rear; 1280 × 960, 1280 × 720 and 640 × 480 at 30 frames a second |
| Rear camera | Focuses by itself in about 0.6 seconds; lens shading correction; removes 50 and 60 Hz flicker |

## Input

| Item | Specification or figure |
| --- | --- |
| Touchscreen | Up to 8 fingers; scrolling, zooming and gestures |
| Stylus | 16,384 steps of pressure, tilt up to 60°, hover, eraser and side button |
| Keyboard cover | Attached or over Bluetooth; Mac layout, media keys, Caps Lock light; battery level while attached |
| Trackpad | Up to 5 fingers; gestures with two, three and four fingers, inertial scrolling and zoom |

## Connections

| Item | Specification or figure |
| --- | --- |
| Wi‑Fi | 802.11ax, ac and n at 5 GHz, 20–160 MHz, two spatial streams |
| Wi‑Fi speed | Link rate 1201 Mbit/s at 80 MHz; 919 Mbit/s download over one connection |
| Wi‑Fi security | Open, WPA2, WPA3 and enterprise (802.1X), with protected management frames |
| Bluetooth | Classic and Low Energy; A2DP for music, CVSD and wide-band mSBC for calls |
| USB-C | USB 3 host; picture, devices and charging together through a dock; supplies 5 V at 1.25 A |
| AirDrop | Files to and from Macs and iPhones nearby |

## Charging and sleep

| Charger | How it charges |
| --- | --- |
| Original SUPERVOOC, up to 80 W | Directly through charge pumps, up to 7.3 A |
| USB PD with PPS | Directly through charge pumps, up to 5 A and 10.5 V |
| Other USB PD | 9 V, up to 3 A |
| QC | 9 V |

- **Charge limit**: 55%–100%. At the limit an original charger powers the tablet directly and the battery rests.
- **Battery protection**: voltage and current follow the cell's temperature in seven steps, with no charging when it is too cold or too hot, and the final voltage falls with the number of cycles.
- **What wakes the tablet**: the power key, opening the keyboard cover, pressing a key on it, plugging in a charger, and a scheduled time.
- **Asleep**: Wi‑Fi is off and reconnects by itself afterwards; Bluetooth pairings and connections are kept.
