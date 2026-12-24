#!/bin/sh
# Desktop test of FM-1 Control (Linux, no hardware): AddressSanitizer + UBSan, then ThreadSanitizer.
set -e
cd "$(dirname "$0")"
T=$(mktemp -d)
python3 - "$T/in.raw" <<'PY'
import math, sys
with open(sys.argv[1], 'wb') as f:
    for i in range(44100 * 30):
        v = math.sin(2 * math.pi * 1000 * i / 44100)
        for g in (.5, .25): f.write(int(g * v * 8388607).to_bytes(3, 'little', signed=True))
PY
cat > "$T/.asoundrc" <<CONF
pcm.fmtest { type file slave.pcm "null" file "/dev/null" infile "$T/in.raw" format "raw" }
CONF
for S in address,undefined thread; do
  rm -f "$T/in" "$T/out"; mkfifo "$T/in"
  ${CXX:-g++} -std=c++17 -O1 -g -Wall -Wextra -fsanitize=$S -I../../../framework sync_test.cpp -o "$T/t" -lpthread -ldl
  HOME="$T" USB_BRIDGE_PCM=fmtest USB_BRIDGE_FMT=32 USB_BRIDGE_TEST_PACE=1 OB_MIDI_DEV="$T/out" UB_MIDI_IN="$T/in" FM1_ASOUND="$T/asound" FM1_DEVSND="$T/asound/snd" "$T/t"
done
rm -rf "$T"
