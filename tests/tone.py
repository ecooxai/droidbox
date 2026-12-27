"""tone.py FILE.wav HZ: checks that a recorded tone is steady: its length, level and phase breaks (clicks, gaps)."""
import cmath, math, struct, sys, wave

w = wave.open(sys.argv[1]); hz = float(sys.argv[2])
rate, ch = w.getframerate(), w.getnchannels()
raw = w.readframes(1 << 30)  # sizes in a streamed file's header are not reliable
x = struct.unpack(f"<{len(raw) // 2}h", raw[: len(raw) // 2 * 2])[::ch]
n = rate // 100
blocks = []
for b in range(len(x) // n):
    z = sum(x[b * n + i] * cmath.exp(-2j * math.pi * hz * (b * n + i) / rate) for i in range(n)) / n * 2
    blocks.append(z)
loud = [i for i, z in enumerate(blocks) if abs(z) > 100]
if not loud:
    sys.exit("no tone")
first, last = loud[0] + 5, loud[-1] - 5
level = sorted(abs(z) for z in blocks[first:last])[(last - first) // 2]
drift = sorted(cmath.phase(blocks[i + 1] / blocks[i]) for i in range(first, last) if blocks[i])[(last - first) // 2]
breaks = [i / 100 for i in range(first, last)
          if abs(blocks[i + 1] - blocks[i] * cmath.exp(1j * drift)) > level * 0.1]
print(f"{(last - first) / 100:.2f} s, level {20 * math.log10(level / 32768):.1f} dBFS, "
      f"frequency {hz + drift * 100 / 2 / math.pi:.3f} Hz, {len(breaks)} breaks {breaks[:20]}")
