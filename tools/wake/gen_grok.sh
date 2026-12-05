# Piper samples for the "Hey Grok" wake word, under /opt/wake-train/grok/samples (train with
# train_wake.py --root /opt/wake-train/grok, which needs a "data" link to /opt/wake-train/data).
# Whisper transcribed "hey grawk" as "Hey Grock" 16/16 times, "hey grock" 13/16, "hey grok" 10/16, so the
# plain spelling gets fewer samples; mixing spellings also varies the vowel.
set -e
cd /opt/wake-train/piper-sample-generator
S=/opt/wake-train/grok/samples
G() { PYTHONPATH=. ../venv/bin/python -m piper_sample_generator "$1" --model models/en_US-libritts_r-medium.pt --max-samples $2 --batch-size 64 --max-speakers 700 --length-scales 0.8 0.9 1.0 1.1 1.2 --noise-scales 0.5 0.667 0.8 --output-dir "$3" 2>&1 | tail -1; }
G "hey grawk" 5000 $S/pos_a
G "hey grock" 2000 $S/pos_b
G "hey, grok" 1000 $S/pos_c
G "hey grok" 2000 $S/pos_d
# Near misses, which must not trigger this model.
for t in "hey rock" "hey groot" "hey crock" "hey brock" "hey greg" "hey grow" "hey gross" "hey frog" "hey glock" \
         "hey croc" "grok" "okay rock" "hey google" "hey guru" "hey you" "hey there" "hey groovy"; do
  G "$t" 400 "$S/neg/$(echo $t | tr " " _)"
done
echo GEN-DONE
