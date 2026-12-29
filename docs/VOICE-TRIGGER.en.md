<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Listening for "Hey Siri"

[中文](VOICE-TRIGGER.md)

System Settings has the switch for "Hey Siri" under Apple Intelligence & Siri, as on a Mac. It is off by default.

**While it is on and the tablet is awake, the microphones listen all the time, and macOS does not show its microphone indicator for it.** An app that records still shows the indicator.

## How it works

A Mac waits for the phrase on a processor of its own, which this tablet does not have. Here a CoreAudio plug-in takes its place, on the CPU: it reads the two microphones through the audio driver and runs macOS's own wake word model. When the model finds the phrase, the plug-in hands the sound from just before it to macOS, which checks it once more, against your voice as well, and opens Siri. The settings and the voice training are macOS's own.

- Nothing listens until you turn the switch on. Turning it off closes the microphones and clears the plug-in's buffer.
- The buffer holds the last six seconds, in memory. The plug-in writes no sound to storage and sends none over the network.
- Only programs of macOS itself can give the plug-in a model or turn listening on; it refuses all others.
- The model runs through a private interface of macOS. If an update changes that interface, "Hey Siri" stops working; recording and playback do not depend on it.

## Power

With the screen off and the tablet awake, listening takes about 30 to 54 mW more, on top of about 1.84 W. This comes from one measurement on battery, about half an hour with the switch on and half an hour with it off.

## Sleep

"Hey Siri" does not wake the tablet from sleep: the CPU that runs the model is off then. It works with the screen on, and with the screen off until the tablet goes to sleep. Closing the cover stops it, and it comes back after the tablet wakes.
