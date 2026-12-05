# "Hey Grok" wake word

Trains the model in `src/voice/hey_grok.tflite` with [microWakeWord](https://github.com/kahrendt/microWakeWord).
Everything runs on one Linux machine with an NVIDIA GPU (built on a Tesla P100, Rocky Linux 9, Python 3.11),
in `/opt/wake-train`:

1. `setup.sh`: a virtual environment with microWakeWord, TensorFlow, PyTorch and the
   [Piper sample generator](https://github.com/rhasspy/piper-sample-generator) with its LibriTTS-R voice model.
2. `get_data.py`: room impulse responses, AudioSet and Free Music Archive clips for background noise, and
   microWakeWord's ready-made negative spectrograms (about 26 GB).
3. `gen_grok.sh`: samples of "hey grok" from hundreds of synthetic speakers, and near misses, under
   `/opt/wake-train/grok/samples`.
4. `train_wake.py --root /opt/wake-train/grok`: mixes the samples with noise and echo, makes spectrograms, trains,
   and writes the quantised streaming model to
   `trained/wakeword/tflite_stream_state_internal_quant/stream_state_internal_quant.tflite`.
   Copy it to `src/voice/hey_grok.tflite`.

The training audio comes from sources with mixed licences, so, like microWakeWord's own models, this one is for
non-commercial personal use.

The firmware (src/Wake.cpp) computes the same 40-channel spectrogram with TensorFlow's micro frontend and must use
the same settings as training: 30 ms window, 10 ms step, 125-7500 Hz, and the noise reduction, gain control and
log scale values listed there.
