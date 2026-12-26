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
# A drive for the DX7 page, and what an independent decoder makes of voice 5 of one bank.
python3 - "$T" <<'PY'
import base64, os, random, sqlite3, sys
T = sys.argv[1]; random.seed(7); D = T + '/drive'
MAXOP = [99]*11 + [3, 3, 7, 3, 7, 99, 1, 31, 99, 14]
MAXG = [99]*8 + [31, 7, 1, 99, 99, 99, 99, 1, 5, 7, 48]
def voice(name):
    v = [random.randint(0, m) for m in MAXOP * 6 + MAXG]
    return bytes(v) + name.ljust(10)[:10].encode()
def pack(v):
    o = b''
    for k in range(6):
        p = v[k*21:k*21+21]
        o += p[:11] + bytes([p[11] | p[12] << 2, p[13] | p[20] << 3, p[14] | p[15] << 2, p[16], p[17] | p[18] << 1, p[19]])
    g = v[126:]
    return o + g[:8] + bytes([g[8], g[9] | g[10] << 3]) + g[11:15] + bytes([g[15] | g[16] << 1 | g[17] << 4, g[18]]) + g[19:]
cs = lambda b: bytes([-sum(b) & 127])
def bank(n): vs = [voice('%s%d' % (n, i)) for i in range(32)]; b = b''.join(map(pack, vs)); return vs, b'\xf0\x43\x00\x09\x20\x00' + b + cs(b) + b'\xf7'
one = lambda v: b'\xf0\x43\x00\x00\x01\x1b' + v + cs(v) + b'\xf7'
def put(p, b): os.makedirs(os.path.dirname(D + '/' + p), exist_ok=True); open(D + '/' + p, 'wb').write(b)
vs, b10 = bank('TEN'); put('my/banks/Bank 10 élevé.SYX', b10); open(T + '/expect', 'wb').write(vs[4])
put('my/banks/Bank 2.syx', bank('TWO')[1]); put('my/banks/double.syx', bank('A')[1] + bank('B')[1])
put('my/banks/junk.syx', bytes(random.randint(0, 255) for _ in range(5000))); put('my/banks/._Bank 2.syx', b'x' * 200)
for i in range(5): put('my/single/v%d.syx' % i, one(voice('S%d' % i)))
db = sqlite3.connect(D + '/my/dexed+.db')
db.execute('CREATE TABLE "SYSEX"(\n NAME TEXT, VALUE TEXT, FULLPATH TEXT,\n CATEGORY TEXT, SUBCATEGORY NUM\n, ALGO text, IDX INTEGER)')
db.executemany('INSERT INTO SYSEX VALUES(?,?,?,?,0,?,?)', [('x', base64.b64encode(one(voice('DB VOICE%2d' % i))).decode(), 'BANKS/T/set.syx', 'Techno', 'a' * (9000 if i == 3 else 1), i) for i in range(32)])
db.commit()
os.symlink(D, D + '/my/loop')
PY
export FM1_PATCH_ROOTS="$T/drive:$T/drive/my" FM1_EXPECT="$T/expect" MPC_PLUGIN_FOLDER="$T/plugin"
for S in address,undefined thread; do
  rm -rf "$T/plugin"; mkdir -p "$T/plugin"
  rm -f "$T/in" "$T/out"; mkfifo "$T/in"
  ${CXX:-g++} -std=c++17 -O1 -g -Wall -Wextra -fsanitize=$S -I../../../framework sync_test.cpp -o "$T/t" -lpthread -ldl
  HOME="$T" USB_BRIDGE_PCM=fmtest USB_BRIDGE_FMT=32 USB_BRIDGE_TEST_PACE=1 OB_MIDI_DEV="$T/out" UB_MIDI_IN="$T/in" FM1_ASOUND="$T/asound" FM1_DEVSND="$T/asound/snd" "$T/t"
done
rm -rf "$T"
