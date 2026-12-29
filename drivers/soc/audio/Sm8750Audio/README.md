# Sm8750Audio

The parts ErhaiAudio and ErhaiAudioOutput build from (`drivers/soc/audio/compile.py`, `drivers/soc/audio-output/compile.py`).

| File | What |
|---|---|
| `Sm8750AudioDevice.cpp`, `AudioPcm.h` | the Speaker, the Mic and the external display as IOAudio2Devices for the HAL, and the PCM transports they run on |
| `AudioInputTap.h` | the Mic's second type of user client, which only reads its ring |
| `AudioControl.h`, `AudioControlNotification.h`, `AudioLevelDictionary.h`, `AudioCapture.h`, `AudioTiming.h` | the devices' controls, level maps, the Mic's gain map and the batching |
| `Sm8750Gpr.{h,c}` | the GPR packet codec |
| `Sm8750AudioReach.{h,c}` | the APM/PRM packets: graphs, clocks, memory map, write/read, answers |
| `AudioSequence.{h,c}` | one DSP command at a time with its answer checked, the reverse unwind, the period pump |
| `BitI2c.h` | the software I2C master |
| `tests/` | host tests of the codecs, the sequencer, the controls and the timing |

Sources and licences: `UPSTREAM`, `LICENSE`.
