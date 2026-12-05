# Bundled libraries

Copied in so the firmware builds the same way every time, for the "Hey Grok" wake word (src/Wake.cpp).

| Folder | What | Source | Licence |
|---|---|---|---|
| tflm | TensorFlow Lite Micro, Espressif's port (only the runtime and kernels; tests, examples and the signal library's sources left out) | [espressif/esp-tflite-micro](https://github.com/espressif/esp-tflite-micro) 1.4.4, commit 131773e | Apache-2.0 (tflm/LICENSE); FlatBuffers Apache-2.0 |
| espnn | Espressif's optimised neural network kernels for the ESP32-S3 (RISC-V and P4 sources left out) | [espressif/esp-nn](https://github.com/espressif/esp-nn) v1.5.0 | Apache-2.0 (espnn/LICENSE) |
| microfrontend | TensorFlow's micro audio frontend (the spectrogram microWakeWord trains on) with KISS FFT | [rhasspy/pymicro-features](https://github.com/rhasspy/pymicro-features), commit 96bd69c | Apache-2.0 (microfrontend/LICENSE); KISS FFT BSD-3-Clause (in its source) |

The library.json in each folder replaces the original CMake build for PlatformIO.
