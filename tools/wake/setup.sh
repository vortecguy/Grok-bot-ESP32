# Sets up the training environment (Rocky Linux 9, Python 3.11, an NVIDIA GPU). Run from /opt/wake-train after
# cloning https://github.com/kahrendt/microWakeWord and https://github.com/rhasspy/piper-sample-generator there.
set -e
cd /opt/wake-train
python3.11 -m venv venv
. venv/bin/activate
pip install -q -U pip wheel
pip install -q "git+https://github.com/whatsnowplaying/audio-metadata@d4ebb238e6a401bb1a5aaaac60c9e2b3cb30929f"
pip install -q -e ./microWakeWord
# datasets 4 needs torchcodec to read audio; 3.6 reads WAV itself. microWakeWord needs AddColorNoise (audiomentations 0.36+).
pip install -q "datasets==3.6.0"
pip install -q "tensorflow[and-cuda]" tensorboard
pip install -q torch torchaudio --index-url https://download.pytorch.org/whl/cu126
pip install -q piper-phonemize-cross==1.2.1 scipy tqdm soundfile
pip install -q -e ./piper-sample-generator
pip install -q -U "audiomentations>=0.36"  # after Piper, which pins 0.33 (only needed for its own augment step)
mkdir -p piper-sample-generator/models
test -s piper-sample-generator/models/en_US-libritts_r-medium.pt || wget -q -O piper-sample-generator/models/en_US-libritts_r-medium.pt https://github.com/rhasspy/piper-sample-generator/releases/download/v2.0.0/en_US-libritts_r-medium.pt
pip freeze | grep -i -E "^(tensorflow|torch|microwakeword|numpy|piper)" 
python -c "import tensorflow as tf; print(\"TF\", tf.__version__, tf.config.list_physical_devices(\"GPU\"))"
python -c "import torch; print(\"torch\", torch.__version__, torch.cuda.is_available())"
echo SETUP-DONE
