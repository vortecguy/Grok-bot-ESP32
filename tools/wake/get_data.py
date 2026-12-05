# Downloads the augmentation audio and microWakeWord negative features (sources as in the microWakeWord notebook).
import io, os, subprocess
from math import gcd
from pathlib import Path
import numpy as np, scipy.io.wavfile, soundfile as sf, datasets
from scipy.signal import resample_poly
from tqdm import tqdm
os.chdir("/opt/wake-train/data")
def sh(c): subprocess.run(c, shell=True, check=True)
def save16k(path, x, sr):
    if x.ndim > 1: x = x.mean(axis=1)
    if sr != 16000:
        g = gcd(sr, 16000); x = resample_poly(x, 16000 // g, sr // g)
    scipy.io.wavfile.write(path, 16000, (np.clip(x, -1, 1) * 32767).astype(np.int16))
if not os.path.exists("mit_rirs/.done"):
    from huggingface_hub import snapshot_download
    d = snapshot_download("davidscripka/MIT_environmental_impulse_responses", repo_type="dataset", allow_patterns=["16khz/*.wav"])
    os.makedirs("mit_rirs", exist_ok=True)
    for f in Path(d, "16khz").glob("*.wav"):
        x, sr = sf.read(str(f), dtype="float32")
        save16k("mit_rirs/" + f.name, x, sr)
    open("mit_rirs/.done", "w").close()
def convert(files, out, ext):
    os.makedirs(out, exist_ok=True)
    for f in tqdm(files):
        try:
            x, sr = sf.read(str(f), dtype="float32")
            save16k(os.path.join(out, f.name.replace(ext, ".wav")), x, sr)
        except Exception as e:
            print("skip", f.name, e)
    open(out + "/.done", "w").close()
if not os.path.exists("audioset_16k/.done"):
    import pyarrow.parquet as pq
    from huggingface_hub import hf_hub_download
    os.makedirs("audioset_16k", exist_ok=True)
    for part in ["08", "09", "10"]:
        t = pq.read_table(hf_hub_download("agkphysics/AudioSet", f"data/bal_train/{part}.parquet", repo_type="dataset"))
        col = [c for c in t.column_names if c == "audio"][0]
        for i, a in enumerate(tqdm(t.column(col).to_pylist())):
            try:
                x, sr = sf.read(io.BytesIO(a["bytes"]), dtype="float32")
                save16k(f"audioset_16k/{part}_{i}.wav", x, sr)
            except Exception as e:
                print("skip", part, i, e)
    open("audioset_16k/.done", "w").close()
if not os.path.exists("fma_16k/.done"):
    os.makedirs("fma", exist_ok=True)
    if not os.path.exists("fma/fma_xs.zip"):
        sh("wget -q -O fma/fma_xs.zip https://huggingface.co/datasets/mchl914/fma_xsmall/resolve/main/fma_xs.zip")
    sh("cd fma && unzip -q -o fma_xs.zip")
    convert(list(Path("fma/fma_small").glob("**/*.mp3")), "fma_16k", ".mp3")
os.makedirs("negative_datasets", exist_ok=True)
for f in ["dinner_party.zip", "dinner_party_eval.zip", "no_speech.zip", "speech.zip"]:
    if not os.path.exists("negative_datasets/" + f + ".done"):
        sh(f"wget -q -O negative_datasets/{f} https://huggingface.co/datasets/kahrendt/microwakeword/resolve/main/{f}")
        sh(f"cd negative_datasets && unzip -q -o {f} && rm {f}")
        open("negative_datasets/" + f + ".done", "w").close()
print("DATA-DONE")
