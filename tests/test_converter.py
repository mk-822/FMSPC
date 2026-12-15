"""End-to-end tests. No game data required. Set MDX_RENDER to test a real decoder."""
from array import array
from pathlib import Path
import csv
import math
import os
import random
import struct
import subprocess
import tempfile
import unittest
import wave

ROOT = Path(__file__).resolve().parents[1]
EXE = Path(os.environ.get("FMSPC", ROOT / "FMSPC.exe")).resolve()
RENDER = Path(os.environ["MDX_RENDER"]).resolve() if os.getenv("MDX_RENDER") else None


def spc(pitch=3604, channels=1, harmonic=0, silent=False):
    """A minimal SPC700 BRA loop with one 64-sample, 500 Hz looping BRR sample."""
    data = bytearray(0x10200)
    ident = b"SNES-SPC700 Sound File Data v0.30\x1a\x1a\x1a\x1e"
    data[:len(ident)] = ident
    data[169:172] = b"002"
    data[172:177] = b"00000"
    data[37:39] = struct.pack("<H", 0x200)
    ram = memoryview(data)[256:0x10100]
    ram[0x200:0x202] = b"\x2f\xfe"
    ram[0x300:0x304] = struct.pack("<HH", 0x400, 0x400)
    points = []
    for i in range(64):
        phi = 2 * math.pi * i / 64
        points.append(round(7*(math.sin(phi)+harmonic*math.sin(3*phi))/(1+harmonic)) & 15)
    for block in range(4):
        addr = 0x400 + block * 9
        ram[addr] = 0xb0 + (3 if block == 3 else 0)
        for j in range(8):
            k = block * 16 + j * 2
            ram[addr + 1 + j] = 16 * points[k] + points[k + 1]
    dsp = memoryview(data)[0x10100:0x10180]
    for ch in range(channels):
        dsp[16*ch:16*ch+8] = struct.pack("<BBHBBBB", 95, 0 if channels == 1 else 95,
                                         pitch + ch * 55, 0, 0, 0, 127)
    dsp[0x0c] = dsp[0x1c] = 100
    dsp[0x4c] = 0 if silent else (1 << channels) - 1
    dsp[0x5d] = 3
    dsp[0x6c] = 0x20
    return data


def ensemble(freq=960, src=17, seed=0, mode="hit"):
    """Synthetic octave layers, detuned partials and noise played at two keys."""
    data = spc(pitch=3250, channels=2)
    struct.pack_into("<H", data, 0x10112, 4096)
    data[0x10104] = data[0x10114] = src
    struct.pack_into("<HH", data, 0x400+4*src, 0x400, 0x400)
    rng = random.Random(seed)
    ratios = [1, 2, 4, .31, .42, .57, .7, .8, 1.25, 1.49, 1.58, 1.81,
              2.36, 2.584, 3.54, 3.73, 4.24, 4.51]
    layers = [(freq*r, rng.uniform(-math.pi, math.pi), 1 if i < 3 else .55)
              for i, r in enumerate(ratios)]
    points = []
    for j in range(6400):
        t = j/32000
        y = sum(a*math.sin(2*math.pi*f*t+phase) for f, phase, a in layers) + rng.uniform(-2, 2)
        if mode == "noise":
            y = rng.uniform(-6, 6)
        elif mode == "octaves":
            y = sum(math.sin(2*math.pi*freq*t*r) for r in [1, 2, 4])*2
        env = min(1, t/.05)*math.exp(-max(0, t-.05)*20)
        if mode == "swell":
            env = min(1, t/.14)**2*math.exp(-max(0, t-.14)*40)
        points.append(round(max(-7, min(7, y*env))) & 15)
    for i in range(len(points)//16):
        addr = 0x500+i*9
        data[addr] = 0xb0 + ((3 if mode == "loop" else 1) if i == len(points)//16-1 else 0)
        for j in range(8):
            k = 16*i+j*2
            data[addr+1+j] = 16*points[k]+points[k+1]
    return data


def sampled_tone(channels=1, loop=False):
    """Loop with strong amplitude beating, or a short voice-like one-shot."""
    data = spc(pitch=4096, channels=channels)
    if channels == 2:
        struct.pack_into("<H", data, 0x10112, 5461)
    rng = random.Random(42)
    points = []
    for i in range(4096 if loop else 8000):
        phase = 2*math.pi*i/64
        if loop:
            y = math.sin(phase)*(4+3*math.sin(phase/32))
        else:
            if i % 4 == 0:
                noise = rng.uniform(-5, 5)
            env = min(i/2400, 1, (8000-i)/3600)
            y = (4*math.sin(phase)+1.6*math.sin(phase*2)+noise)*env
        points.append(round(max(-7, min(7, y))) & 15)
    for i in range(len(points)//16):
        addr = 0x500+i*9
        data[addr] = 0xb0 + (i == len(points)//16-1)*(3 if loop else 1)
        for j in range(8):
            k = 16*i+j*2
            data[addr+1+j] = 16*points[k]+points[k+1]
    return data


def inspect(file):
    header = file.read_bytes().split(b"\r\n\x1a", 1)[1]
    name, data = header.split(b"\0", 1)
    width = int.from_bytes(data[2:4], "big")
    assert width in (20, 34) and (data[width] == 0xe8) == (width == 34)
    bank, *offsets = struct.unpack(f">{width//2}H", data[:width])
    assert len(data) <= 65535 and offsets[0] == width
    slots = set()
    if name:
        pdx = (file.parent / (name.decode("ascii") + ".pdx")).read_bytes()
        end = 768
        for i in range(96):
            addr, length = struct.unpack_from(">II", pdx, 8*i)
            if length:
                assert addr == end and length % 2 == 0
                end = addr + length
                slots.add(i)
        assert slots and end == len(pdx)
    assert sorted(set(offsets + [bank])) == offsets + [bank]
    assert len(data) > bank and (len(data)-bank) % 27 == 0
    ids = set(data[bank::27])
    tracks = []
    for start, end in zip(offsets, offsets[1:]+[bank]):
        cursor = start
        ticks = 0
        notes = []
        detune = 0
        while cursor < end:
            cmd = data[cursor]
            cursor += 1
            if cmd < 128:
                ticks += cmd+1
            elif cmd < 224:
                if len(tracks) >= 8:
                    assert cmd-128 in slots
                notes.append(cmd-128+detune/64)
                ticks += data[cursor]+1
                cursor += 1
            elif cmd == 0xf1:
                assert data[cursor] == 0 and cursor+1 == end
                break
            elif cmd == 0xf3:
                detune, = struct.unpack(">h", data[cursor:cursor+2])
                cursor += 2
            elif cmd in (0xff, 0xfd, 0xfc, 0xfb, 0xed):
                if cmd == 0xfd:
                    assert data[cursor] in ids
                cursor += 1
            else:
                assert cmd in (0xf7, 0xe8)
        else:
            raise AssertionError("Missing track terminator")
        tracks.append((ticks, notes))
    assert len(set(n for n, _ in tracks[:8])) == 1
    if not name:
        assert tracks[8] == (0, [])
    else:
        assert all(n in (0, tracks[0][0]) for n, _ in tracks[8:])
    return tracks


class Converter(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.file = self.root / "tone.spc"
        self.file.write_bytes(spc())
        self.out = self.root / "out"

    def convert(self, *args, status=0):
        result = subprocess.run([str(EXE), "-o", str(self.out), *map(str, args)],
                                capture_output=True, timeout=60)
        self.assertEqual(result.returncode, status, result.stdout + result.stderr)
        return result.stdout

    def test_pitch_and_tie(self):
        self.convert("--details", self.file)
        track = inspect(self.out / "tone.mdx")[0]
        self.assertAlmostEqual(track[0]*0.005376, 2, delta=.003)
        self.assertGreaterEqual(len(track[1]), 2)
        for pitch in track[1]:
            self.assertAlmostEqual(pitch+14.92, 69, delta=.04)
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
            self.assertAlmostEqual(float(row["root_hz"]), 500, delta=1)
            self.assertEqual(row["type"], "tone")

    def test_eight_voices(self):
        self.file.write_bytes(spc(channels=8))
        self.convert("--seconds", "0.85", "--fade", "0.25", self.file)
        tracks = inspect(self.out / "tone.mdx")
        self.assertEqual(len(set(n[0] for _, n in tracks[:8])), 8)
        self.assertAlmostEqual(tracks[0][0]*.005376, .85, delta=.003)

    def test_manual_pcm_and_fm_modes(self):
        self.convert("--pcm-src", "0", "--details", self.file)
        tracks = inspect(self.out / "tone.mdx")
        self.assertEqual(len(tracks), 9)
        self.assertFalse(any(t[1] for t in tracks[:8]))
        self.assertEqual(set(tracks[8][1]), {0})
        self.assertIn("PCM-manual", (self.out / "tone.csv").read_text())
        self.convert("--fm-only", self.file)
        self.assertTrue(inspect(self.out / "tone (2).mdx")[0][1])
        self.assertEqual(len(list(self.out.glob("*.pdx"))), 1)
        self.convert("--pcm-src", "256", self.file, status=2)
        self.convert("--pcm-src", "2", self.file, status=1)

    def kick(self, with_tone=False):
        data = spc(pitch=4096, channels=2 if with_tone else 1)
        if with_tone:
            # A simple looping instrument must remain FM even on SRCN 6.
            data[0x1900:0x1900+36] = data[0x500:0x500+36]
            struct.pack_into("<HH", data, 0x400+4*6, 0x1800, 0x1800)
            data[0x10114] = 6
        # Decaying, downward-swept low drum. No copyrighted sample data.
        phase = 0.
        x = []
        for j in range(3200):
            phase += 2*math.pi*(40+340*math.exp(-j/550))/32000
            x.append(round(7*math.sin(phase)*math.exp(-j/1450)) & 15)
        for block in range(len(x)//16):
            addr = 256+0x400+9*block
            data[addr] = 0xb0 + (block == len(x)//16-1)
            for j in range(8):
                k = 16*block+j*2
                data[addr+1+j] = 16*x[k]+x[k+1]
        return data

    def test_automatic_kick(self):
        self.file.write_bytes(self.kick())
        self.convert("--pcm", "drums", "--details", self.file)
        self.assertIn("PCM-kick", (self.out / "tone.csv").read_text())
        tracks = inspect(self.out / "tone.mdx")
        self.assertFalse(tracks[0][1])
        self.assertTrue(tracks[8][1])

    def test_extra_pcm_keeps_drums(self):
        self.file.write_bytes(self.kick(with_tone=True))
        self.convert("--details", self.file)
        tracks = inspect(self.out / "tone.mdx")
        self.assertTrue(tracks[1][1])
        self.assertNotIn("PCM-hit", (self.out / "tone.csv").read_text())
        self.assertEqual(set(tracks[8][1]), {0})
        for i, mode in enumerate(("auto", "drums"), 2):
            self.convert("--pcm-add", "6", "--pcm", mode, "--details", self.file)
            stem = f"tone ({i})"
            rows = (self.out / (stem + ".csv")).read_text()
            self.assertIn("PCM-kick", rows)
            self.assertIn("PCM-added", rows)
            tracks = inspect(self.out / (stem + ".mdx"))
            self.assertFalse(any(t[1] for t in tracks[:8]))
            self.assertEqual(set(tracks[8][1]), {0})
            self.assertEqual(set(tracks[9][1]), {1})
        self.convert("--pcm-src", "6", self.file)
        tracks = inspect(self.out / "tone (4).mdx")
        self.assertTrue(tracks[0][1])
        self.assertFalse(tracks[1][1])

    def test_extra_pcm_invalid(self):
        for args in [("--fm-only",), ("--pcm", "off"), ("--pcm-src", "0")]:
            self.convert(*args, "--pcm-add", "0", self.file, status=2)
            self.convert("--pcm-add", "0", *args, self.file, status=2)
        self.convert("--pcm-add", "0,256", self.file, status=2)
        self.convert("--pcm-add", "6", self.file, status=1)
        self.convert("--pcm-add", "0", "--seconds", "4.5", self.file, status=1)

    def test_hit_across_waveforms(self):
        for freq, src, seed in [(540, 7, 0), (960, 51, 1), (1450, 14, 2)]:
            with self.subTest(freq=freq):
                self.file.write_bytes(ensemble(freq, src, seed))
                self.convert("--force", "--details", self.file)
                with (self.out / "tone.csv").open() as f:
                    row = next(csv.DictReader(f))
                self.assertEqual(row["route"], "PCM-hit")
                self.assertEqual(row["pdx_slots"], "2")
                self.assertAlmostEqual(float(row["root_hz"]), freq/4, delta=2)
                tracks = inspect(self.out / "tone.mdx")
                self.assertFalse(any(t[1] for t in tracks[:8]))
                self.assertTrue(tracks[8][1] and tracks[9][1])

    def test_hit_exclusions(self):
        for mode in ("noise", "octaves", "swell", "loop"):
            with self.subTest(mode=mode):
                self.file.write_bytes(ensemble(mode=mode))
                self.convert("--force", "--details", self.file)
                self.assertNotIn("PCM-hit", (self.out / "tone.csv").read_text())

    def test_hit_modes(self):
        self.file.write_bytes(ensemble())
        for args in (("--no-hits",), ("--pcm", "drums"), ("--fm-only",)):
            self.convert("--force", "--details", *args, self.file)
            self.assertTrue(inspect(self.out / "tone.mdx")[0][1])
            self.assertIn(",hit,", (self.out / "tone.csv").read_text())
            self.assertFalse(list(self.out.glob("*.pdx")))
        self.convert("--force", "--details", "--no-hits", "--pcm-add", "17", self.file)
        self.assertIn("PCM-added", (self.out / "tone.csv").read_text())

    def test_voice_at_multiple_pitches_stays_fm(self):
        self.file.write_bytes(sampled_tone())
        self.assertIn(b"PCM-voice?", self.convert(self.file))
        self.file.write_bytes(sampled_tone(channels=2))
        self.convert("--force", "--details", self.file)
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
        self.assertEqual((row["type"], row["route"]), ("voice", "FM"))
        self.assertAlmostEqual(float(row["root_hz"]), 500, delta=10)
        a, b = inspect(self.out / "tone.mdx")[:2]
        self.assertAlmostEqual(b[1][0]-a[1][0], 5, delta=.06)
        self.assertIn(b"PCM-added", self.convert("--pcm-add", "0", self.file))

    def test_loop_beating_is_not_volume_automation(self):
        self.file.write_bytes(sampled_tone(loop=True))
        self.convert(self.file)
        ticks, notes = inspect(self.out / "tone.mdx")[0]
        self.assertEqual(ticks, 372)
        # Two spans for the 256-tick limit, with no repeated volume updates.
        self.assertEqual(len(notes), 2)
        self.convert("--force", "--fade", ".5", self.file)
        self.assertGreater(len(inspect(self.out / "tone.mdx")[0][1]), 2)

    def test_pcm8(self):
        self.file.write_bytes(spc(channels=8))
        self.convert("--pcm-src", "0", self.file)
        tracks = inspect(self.out / "tone.mdx")
        self.assertEqual(len(tracks), 16)
        self.assertFalse(any(t[1] for t in tracks[:8]))
        self.assertEqual(len({t[1][0] for t in tracks[8:]}), 8)
        if RENDER:
            result = subprocess.run([str(RENDER), "out/tone.mdx"], cwd=self.root,
                                    capture_output=True, check=True)
            self.assertIn(b"clipped=0", result.stdout)

    @unittest.skipUnless(RENDER, "set MDX_RENDER for the mdxmini check")
    def test_pcm_playback(self):
        self.convert("--pcm-src", "0", self.file)
        subprocess.run([str(RENDER), "out/tone.mdx", "tone.wav"], cwd=self.root, check=True)
        with wave.open(str(self.root / "tone.wav")) as w:
            samples = array("h", w.readframes(88200))[::2]
        edges = [i for i in range(1000,len(samples)-1000) if samples[i-1]<0<=samples[i]]
        self.assertAlmostEqual(44100*(len(edges)-1)/(edges[-1]-edges[0]), 440, delta=1)
        self.assertGreater(max(samples[72000:]), 1000)

    def test_timbre_responds_to_spectrum(self):
        self.convert("--bank-only", self.file)
        self.file.write_bytes(spc(harmonic=.8))
        self.convert("--bank-only", self.file)
        banks = list(self.out.glob("*.opm"))
        self.assertEqual(len(banks), 2)
        self.assertFalse(list(self.out.glob("*.mdx")))
        self.assertNotEqual(banks[0].read_bytes(), banks[1].read_bytes())

    def test_invalid_and_silent(self):
        for bad in (b"123", bytes(0x10200), spc(silent=True)):
            self.file.write_bytes(bad)
            self.convert(self.file, status=1)
        self.convert("--seconds", "nan", self.file, status=2)
        self.assertFalse(list(self.out.glob("*")))

    def test_xid6_and_unicode(self):
        data = spc()
        chunk = b"".join(struct.pack("<BBHI", key, 4, 4, val) for key, val in
                         [(0x30, 64000), (0x31, 16000), (0x33, 8000)])
        self.file.write_bytes(data+b"xid6"+struct.pack("<I", len(chunk))+chunk)
        other = self.root / "サンプル" / "曲.SPC"
        other.parent.mkdir()
        other.write_bytes(spc())
        self.convert(self.root)
        tracks = inspect(self.out / self.root.name / "tone.mdx")
        self.assertAlmostEqual(tracks[0][0]*.005376, 1.625, delta=.003)
        names = (self.out / "FMSPC.m3u8").read_text("utf8").splitlines()[1:]
        self.assertEqual(len(names), 2)
        for name in names:
            inspect(self.out / name)

    @unittest.skipUnless(RENDER, "set MDX_RENDER for the mdxmini check")
    def test_decoder_pitch_and_pan(self):
        self.convert(self.file)
        subprocess.run([str(RENDER), "out/tone.mdx", "tone.wav"], cwd=self.root, check=True)
        with wave.open(str(self.root / "tone.wav")) as w:
            self.assertEqual(w.getframerate(), 44100)
            data = array("h", w.readframes(88200))
        self.assertEqual(max(map(abs, data[1::2])), 0)
        left = data[10000::2]
        # Count cycles from positive-going zero crossings, ignoring startup.
        edges = [i for i in range(1, len(left)) if left[i-1]<0<=left[i]]
        hz = 44100*(len(edges)-1)/(edges[-1]-edges[0])
        self.assertAlmostEqual(hz, 440, delta=1)
        print(f"Rendered A4: {hz:.3f} Hz")


if __name__ == "__main__":
    unittest.main()
