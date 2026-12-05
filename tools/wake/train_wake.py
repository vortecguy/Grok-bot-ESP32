#!/usr/bin/env python3
"""Trains the "Hey Grok" wake word model with microWakeWord (https://github.com/kahrendt/microWakeWord, Apache-2.0).

Follows microWakeWord's basic training notebook: Piper-generated samples of the phrase are mixed with room echo,
music and noise, turned into the same 40-channel spectrograms the firmware computes, and trained against
microWakeWord's negative sets plus near-miss phrases ("hey guru", "hey google", "hey croc"...).

Layout under --root (see tools/wake/README.md for how each part is made):
  samples/pos_*/          Piper samples of the wake phrase
  samples/neg/*/          Piper samples of near-miss phrases
  data/mit_rirs, data/audioset_16k, data/fma_16k   augmentation audio
  data/negative_datasets/{speech,dinner_party,no_speech,dinner_party_eval}   microWakeWord's negative features

The quantised streaming model ends up in <root>/trained/wakeword/tflite_stream_state_internal_quant/.
The augmentation audio has mixed licences, so the model is for non-commercial personal use.
"""
import argparse
import os
import subprocess
import sys
from pathlib import Path

import yaml

ap = argparse.ArgumentParser()
ap.add_argument("--root", default="/opt/wake-train")
ap.add_argument("--steps", default="10000,2000")
ap.add_argument("--rates", default="0.001,0.0001")
ap.add_argument("--skip-features", action="store_true")
args = ap.parse_args()
root = Path(args.root)
os.chdir(root)


def link_all(globs, out):
    """Clips reads one folder: link every sample into it."""
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    n = 0
    for g in globs:
        for d in sorted(root.glob(g)):
            for f in sorted(d.glob("*.wav")):
                dst = out / f"{d.name}_{f.name}"
                if not dst.exists():
                    dst.symlink_to(f)
                n += 1
    return n


def make_features(clip_dir, out_dir):
    from mmap_ninja.ragged import RaggedMmap
    from microwakeword.audio.augmentation import Augmentation
    from microwakeword.audio.clips import Clips
    from microwakeword.audio.spectrograms import SpectrogramGeneration

    clips = Clips(input_directory=str(clip_dir), file_pattern="*.wav", max_clip_duration_s=None,
                  remove_silence=False, random_split_seed=10, split_count=0.1)
    augmenter = Augmentation(
        augmentation_duration_s=3.2,
        augmentation_probabilities={"SevenBandParametricEQ": 0.1, "TanhDistortion": 0.1, "PitchShift": 0.1,
                                    "BandStopFilter": 0.1, "AddColorNoise": 0.1, "AddBackgroundNoise": 0.75,
                                    "Gain": 1.0, "RIR": 0.5},
        impulse_paths=["data/mit_rirs"],
        background_paths=["data/fma_16k", "data/audioset_16k"],
        background_min_snr_db=-5, background_max_snr_db=10,
        min_jitter_s=0.195, max_jitter_s=0.205)
    for split, name, rep, slide in (("training", "train", 2, 10), ("validation", "validation", 1, 10),
                                    ("testing", "test", 1, 1)):
        d = Path(out_dir, split)
        d.mkdir(parents=True, exist_ok=True)
        spec = SpectrogramGeneration(clips=clips, augmenter=augmenter, slide_frames=slide, step_ms=10)
        RaggedMmap.from_generator(out_dir=str(d / "wakeword_mmap"),
                                  sample_generator=spec.spectrogram_generator(split=name, repeat=rep),
                                  batch_size=100, verbose=True)


if not args.skip_features:
    print("positives:", link_all(["samples/pos_*"], "samples/all_pos"))
    print("near misses:", link_all(["samples/neg/*"], "samples/all_neg"))
    make_features("samples/all_pos", "features/pos")
    make_features("samples/all_neg", "features/near")

steps = [int(s) for s in args.steps.split(",")]
rates = [float(r) for r in args.rates.split(",")]
n = len(steps)
neg = "data/negative_datasets"
config = {
    "window_step_ms": 10,
    "train_dir": "trained/wakeword",
    "features": [
        {"features_dir": "features/pos", "sampling_weight": 2.0, "penalty_weight": 1.0, "truth": True,
         "truncation_strategy": "truncate_start", "type": "mmap"},
        {"features_dir": "features/near", "sampling_weight": 3.0, "penalty_weight": 1.0, "truth": False,
         "truncation_strategy": "truncate_start", "type": "mmap"},
        {"features_dir": f"{neg}/speech", "sampling_weight": 10.0, "penalty_weight": 1.0, "truth": False,
         "truncation_strategy": "random", "type": "mmap"},
        {"features_dir": f"{neg}/dinner_party", "sampling_weight": 10.0, "penalty_weight": 1.0, "truth": False,
         "truncation_strategy": "random", "type": "mmap"},
        {"features_dir": f"{neg}/no_speech", "sampling_weight": 5.0, "penalty_weight": 1.0, "truth": False,
         "truncation_strategy": "random", "type": "mmap"},
        {"features_dir": f"{neg}/dinner_party_eval", "sampling_weight": 0.0, "penalty_weight": 1.0, "truth": False,
         "truncation_strategy": "split", "type": "mmap"},
    ],
    "training_steps": steps,
    "positive_class_weight": [1] * n,
    "negative_class_weight": [20] * n,
    "learning_rates": rates,
    "batch_size": 128,
    "time_mask_max_size": [0] * n,
    "time_mask_count": [0] * n,
    "freq_mask_max_size": [0] * n,
    "freq_mask_count": [0] * n,
    "eval_step_interval": 500,
    "clip_duration_ms": 1500,
    "target_minimization": 0.9,
    "minimization_metric": None,
    "maximization_metric": "average_viable_recall",
}
with open("training_parameters.yaml", "w") as f:
    yaml.dump(config, f)

sys.exit(subprocess.call([
    sys.executable, "-m", "microwakeword.model_train_eval",
    "--training_config=training_parameters.yaml", "--train", "1", "--restore_checkpoint", "1",
    "--test_tf_nonstreaming", "0", "--test_tflite_nonstreaming", "0", "--test_tflite_nonstreaming_quantized", "0",
    "--test_tflite_streaming", "0", "--test_tflite_streaming_quantized", "1", "--use_weights", "best_weights",
    "mixednet", "--pointwise_filters", "64,64,64,64", "--repeat_in_block", "1, 1, 1, 1",
    "--mixconv_kernel_sizes", "[5], [7,11], [9,15], [23]", "--residual_connection", "0,0,0,0",
    "--first_conv_filters", "32", "--first_conv_kernel_size", "5", "--stride", "3"]))
