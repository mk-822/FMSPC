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


def ensemble(freq=960, src=17, seed=0, mode="hit", fourth=4):
    """Synthetic octave layers, detuned partials and noise played at two keys."""
    data = spc(pitch=3250, channels=2)
    struct.pack_into("<H", data, 0x10112, 4096)
    data[0x10104] = data[0x10114] = src
    struct.pack_into("<HH", data, 0x400+4*src, 0x400, 0x400)
    rng = random.Random(seed)
    ratios = [1, 2, fourth, .31, .42, .57, .7, .8, 1.25, 1.49, 1.58, 1.81,
              2.36, 2.584, 3.54, 3.73, 4.24, 4.51]
    layers = [(freq*r, rng.uniform(-math.pi, math.pi), 1 if i < 3 else .55)
              for i, r in enumerate(ratios)]
    points = []
    for j in range(6400):
        t = j/32000
        y = sum(a*math.sin(2*math.pi*f*t+phase) for f, phase, a in layers)
        if mode != "sharp":
            y += rng.uniform(-2, 2)
        if mode == "noise":
            y = rng.uniform(-6, 6)
        elif mode == "octaves":
            y = sum(math.sin(2*math.pi*freq*t*r) for r in [1, 2, 4])*2
        env = min(1, t/.05)*math.exp(-max(0, t-.05)*20)
        if mode == "swell":
            env = min(1, t/.14)**2*math.exp(-max(0, t-.14)*40)
        elif mode == "sharp":
            env = min(1, t/.012)*math.exp(-max(0, t-.012)*15)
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


def brr_sample(data, samples, loop=None):
    """Encode range-11, filter-0 blocks at the test instrument address."""
    assert len(samples) % 16 == 0
    if loop is not None:
        assert loop % 16 == 0
        struct.pack_into("<H", data, 0x402, 0x400+9*(loop//16))
    for i in range(0, len(samples), 16):
        addr = 0x500+9*(i//16)
        flags = (3 if loop is not None else 1) if i+16 == len(samples) else 0
        data[addr] = 0xb0+flags
        chunk = [round(max(-7, min(7, x))) & 15 for x in samples[i:i+16]]
        data[addr+1:addr+9] = bytes(a*16+b for a, b in zip(chunk[::2], chunk[1::2]))
    return data


def inspect(file, levels=None):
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
                if cmd == 0xfb and levels is not None and not tracks:
                    levels.append((ticks, data[cursor]-128))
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

    @unittest.skipUnless(os.name == "nt", "Windows RSN reader")
    def test_rsn(self):
        from rsn import archive, archive5
        src = self.root / "music"
        src.mkdir()
        for writer, name in [(archive, "album.RSN"), (archive5, "曲集.rsn")]:
            (src / name).write_bytes(b"".join(writer([
                ("disc/02.SPC", spc(4000)), ("notes.txt", b"ignore"), ("01.spc", spc())
            ])))
        self.convert("--fit", "legacy", src)
        files = list(self.out.rglob("*.mdx"))
        self.assertEqual(len(files), 4)
        self.assertFalse(list(src.rglob("*.spc")))
        lines = (self.out / "FMSPC.m3u8").read_text(encoding="utf-8").splitlines()
        self.assertEqual(len(lines), 5)
        self.assertTrue(all((self.out / line).is_file() for line in lines[1:]))
        bad = self.root / "bad.rsn"
        for data in [b"not RAR", b"".join(archive([("readme", b"text")])),
                     (src / "album.RSN").read_bytes()[:100]]:
            bad.write_bytes(data)
            self.convert(bad, status=1)

    def test_sampled_minor_third(self):
        # Two close lines with separate, slightly detuned overtones.
        samples = [sum(a*math.sin(2*math.pi*f*t/32000)
                       for a, f in [(3.7, 1870), (1.45, 1574), (.7, 3758), (.6, 3742)])
                   for t in range(16000)]
        self.file.write_bytes(brr_sample(spc(pitch=1143), samples, loop=0))
        self.convert("--details", self.file)
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
        self.assertEqual((row["type"], row["route"]), ("tone", "FM"))
        self.assertAlmostEqual(float(row["root_hz"]), 313, delta=2)
        if RENDER:
            subprocess.run([str(RENDER), "out/tone.mdx", "third.wav"], cwd=self.root, check=True)
            with wave.open(str(self.root / "third.wav")) as f:
                f.setpos(4410)
                values = array("h", f.readframes(11025))[::2]
            for hz in (439, 522):
                phase = 2*math.pi*hz/44100
                step = complex(math.cos(phase), math.sin(phase))
                value = 0j
                for sample in values:
                    value = value*step+sample
                self.assertGreater(abs(value), .06*math.sqrt(len(values)*sum(x*x for x in values)))

    def test_bright_snare_with_low_resonance(self):
        rng = random.Random(33)
        samples = [(rng.uniform(-5, 5)+1.2*math.sin(2*math.pi*345*t/32000))*math.exp(-t/3900)
                   for t in range(6400)]
        self.file.write_bytes(brr_sample(spc(pitch=4096), samples))
        self.convert("--details", self.file)
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
        self.assertEqual((row["type"], row["route"]), ("snare", "PCM-snare"))
        self.assertTrue(inspect(self.out / "tone.mdx")[8][1])

    def test_inharmonic_attack_with_clear_loop(self):
        # A noisy partial competes with the note at first, then recedes.
        rng = random.Random(20)
        samples = [3.8*math.sin(2*math.pi*1305*t/32000)
                   + (2.6 if t < 4096 else 1.2)*math.sin(2*math.pi*4920*t/32000)
                   + rng.uniform(-.6, .6) for t in range(16000)]
        self.file.write_bytes(brr_sample(spc(pitch=1461), samples, loop=4096))
        self.convert("--details", self.file)
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
        self.assertEqual((row["type"], row["route"]), ("tone", "FM"))
        self.assertAlmostEqual(float(row["root_hz"]), 1305, delta=1)
        note = inspect(self.out / "tone.mdx")[0][1][0]
        self.assertAlmostEqual(note+14.92-int(row["key_shift"]), 70, delta=.15)

    def test_stretched_bell_partials(self):
        partials = [(2.8, 1510), (1.6, 6213), (.9, 4492), (.9, 6167), (.7, 3054)]
        x = [sum(a*math.sin(2*math.pi*t*f/32000) for a,f in partials) for t in range(16000)]
        self.file.write_bytes(brr_sample(spc(pitch=792), x, loop=0))
        self.convert("--details", self.file)
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
        self.assertEqual((row["type"], row["route"]), ("tone", "FM"))
        self.assertAlmostEqual(float(row["root_hz"]), 1510, delta=3)
        self.assertGreater(int(row["auditions"]), 300)
        self.assertAlmostEqual(inspect(self.out / "tone.mdx")[0][1][0]+14.92, 62, delta=.15)

    def test_low_resonances_use_spectral_search(self):
        rng = random.Random(45)
        partials = [(1.8, 317), (1.8, 568), (1.5, 489), (.7, 358), (.8, 1665), (.7, 375)]
        x = [rng.uniform(-2.7, 2.7)+sum(a*math.sin(2*math.pi*t*f/32000) for a,f in partials)
             for t in range(16000)]
        self.file.write_bytes(brr_sample(spc(pitch=1241), x, loop=0))
        self.convert("--details", "--fm-only", self.file)
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
        self.assertEqual((row["type"], row["route"]), ("spectrum", "FM"))
        self.assertGreater(int(row["auditions"]), 500)
        self.assertGreater(float(row["fit_score"]), float(row["reference_score"]))
        self.assertTrue(all(row[f"alg{i}_score"] for i in range(8)))

    def test_noise_blend_preserves_resolved_pitch(self):
        weights = []
        for level in (0, 2, 3, 4, 5):
            rng = random.Random(12)
            x = [3*math.sin(2*math.pi*t/64) + level*rng.uniform(-1, 1)
                 for t in range(16000)]
            self.file.write_bytes(brr_sample(spc(pitch=4096), x, loop=0))
            self.convert("--details", "--force", "--fm-only", self.file)
            with (self.out / "tone.csv").open() as f:
                row = next(csv.DictReader(f))
            weights.append(float(row["harmonic_weight"]))
            self.assertAlmostEqual(float(row["root_hz"]), 500, delta=2)
            key = inspect(self.out / "tone.mdx")[0][1][0]+14.92-int(row["key_shift"])
            self.assertAlmostEqual(440*2**((key-69)/12), 500, delta=3)
        self.assertTrue(all(0 < b < a < 1 for a,b in zip(weights, weights[1:])))
        self.assertGreater(weights[0]-weights[-1], .6)

    def test_inharmonic_bell_loop(self):
        # A bright partial at 25/3 of the main line disrupts lag selection.
        samples = [5*math.sin(2*math.pi*i*3/176)+1.7*math.sin(2*math.pi*i*25/176)
                   for i in range(176)]
        self.file.write_bytes(brr_sample(spc(pitch=5249), samples, loop=0))
        self.convert("--details", self.file)
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
        self.assertEqual((row["type"], row["route"]), ("tone", "FM"))
        self.assertAlmostEqual(float(row["root_hz"]), 32000*3/176, delta=1)
        note = inspect(self.out / "tone.mdx")[0][1][0]
        self.assertAlmostEqual(note+14.92-int(row["key_shift"]), 77, delta=.2)

        self.assertGreater(int(row["auditions"]), 500)
        self.assertGreater(float(row["fit_score"]), float(row["reference_score"])+.01)
        if RENDER:
            subprocess.run([str(RENDER), "out/tone.mdx", "bell.wav"], cwd=self.root, check=True)
            with wave.open(str(self.root / "bell.wav")) as f:
                f.setpos(2000)
                values = array("h", f.readframes(4410))[::2]

            def amplitude(hz):
                phase = 2*math.pi*hz/44100
                step = complex(math.cos(phase), math.sin(phase))
                value = 0j
                for sample in values:
                    value = value*step+sample
                return abs(value)

            # The high line should be audible, weaker than F5, and resolved
            # from either neighbouring integer harmonic.
            fundamental = amplitude(699)
            high = max(amplitude(hz) for hz in range(5680, 5970, 4))
            self.assertGreater(high, .12*fundamental)
            self.assertLess(high, .55*fundamental)
            self.assertGreater(high, 3*max(amplitude(699*h) for h in (8, 9)))

    def test_looped_high_note_with_noise(self):
        # At 4.2 kHz the period is not an integer number of BRR samples.
        # Despite moderate autocorrelation, a persistent narrow peak at
        # this rate plays near G6 when the SPC pitch is 1523.
        rng = random.Random(82)
        samples = [4*math.sin(2*math.pi*i*4200/32000) + 1.3*rng.uniform(-2, 2)
                   for i in range(8000)]
        self.file.write_bytes(brr_sample(spc(pitch=1523), samples, loop=0))
        self.convert("--details", self.file)
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
        self.assertEqual((row["type"], row["route"]), ("tone", "FM"))
        self.assertLess(float(row["periodicity"]), .88)
        self.assertAlmostEqual(float(row["root_hz"]), 4200, delta=20)
        note = inspect(self.out / "tone.mdx")[0][1][0]
        self.assertAlmostEqual(note+14.92-int(row["key_shift"]), 91, delta=.2)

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

    def test_octave_layers_below_mdx_floor(self):
        # The same sample plays at 15.625 and 31.25 Hz. The lower layer
        # would otherwise be clamped to MDX key zero (~19.3 Hz).
        data = spc(pitch=128, channels=2)
        struct.pack_into("<H", data, 0x10112, 256)
        self.file.write_bytes(data)
        self.convert(self.file)
        mdx = self.out / "tone.mdx"
        low, high = inspect(mdx)[:2]
        self.assertAlmostEqual(high[1][0]-low[1][0], 12, delta=.02)
        self.assertAlmostEqual(low[1][0]+14.92-12, 69+12*math.log2(15.625/440), delta=.04)
        voice = mdx.read_bytes()[-27:]
        alg = voice[1] & 7
        carriers = ([3] if alg < 4 else [2, 3] if alg == 4 else
                    [1, 2, 3] if alg < 7 else [0, 1, 2, 3])
        self.assertIn(0, [voice[3+i] & 15 for i in carriers])
        if RENDER:
            subprocess.run([str(RENDER), "out/tone.mdx", "low.wav"], cwd=self.root, check=True)
            with wave.open(str(self.root / "low.wav")) as wav:
                audio = array("h", wav.readframes(88200))[12000::2]
            def power(hz):
                step = 2*math.pi*hz/44100
                return math.hypot(*(sum(x*fn(i*step) for i,x in enumerate(audio))
                                    for fn in (math.sin, math.cos)))
            for hz in (15.625, 31.25):
                self.assertGreater(power(hz), 5*power(19.35))

    @unittest.skipUnless(RENDER, "set MDX_RENDER for the mdxmini check")
    def test_low_organ_octave_above_fifth(self):
        # Check the decoded audio, since a correct key code alone cannot
        # prevent the upper fifth from taking over the perceived pitch.
        partials = {1:.45, 2:1, 3:.36, 4:.33, 6:.46, 8:.30, 12:.65, 16:.15}
        samples = [2*sum(a*math.sin(2*math.pi*i*h/160) for h,a in partials.items())
                   for i in range(1600)]
        self.file.write_bytes(brr_sample(spc(pitch=352), samples, loop=0))
        self.convert(self.file)
        subprocess.run([str(RENDER), "out/tone.mdx", "tone.wav"], cwd=self.root, check=True)
        with wave.open(str(self.root / "tone.wav")) as w:
            data = array("h", w.readframes(44100))[8000::2]
        def amplitude(h):
            phase = 2*math.pi*200*352/4096*h/44100
            return math.hypot(*(sum(x*fn(i*phase) for i,x in enumerate(data))
                                for fn in (math.sin, math.cos)))
        self.assertGreater(amplitude(8), amplitude(12))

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

    def test_power_snare_and_metal_separation(self):
        rng = random.Random(7)
        for is_snare, expected in ((True, "PCM-snare"), (False, "FM")):
            with self.subTest(is_snare=is_snare):
                data = spc(pitch=2048, channels=1)
                x = []
                prev = 0.
                for j in range(4800):
                    t = j / 32000
                    env = math.exp(-t * 28)
                    noise = rng.uniform(-1, 1)
                    hp = noise - prev
                    prev = noise
                    if is_snare:
                        body = 4.8 * math.sin(2 * math.pi * (240 + 180 * math.exp(-t * 40)) * t)
                        y = (body + 2.4 * hp) * env
                    else:
                        y = 5.5 * hp * env
                    x.append(round(max(-7, min(7, y))) & 15)
                for block in range(len(x) // 16):
                    addr = 256 + 0x400 + 9 * block
                    data[addr] = 0xb0 + (block == len(x) // 16 - 1)
                    for j in range(8):
                        k = 16 * block + j * 2
                        data[addr + 1 + j] = 16 * x[k] + x[k + 1]
                self.file.write_bytes(data)
                self.convert("--force", "--pcm", "drums", "--details", self.file)
                with (self.out / "tone.csv").open() as f:
                    row = next(csv.DictReader(f))
                self.assertEqual(row["route"], expected)
                self.assertEqual(row["type"], "snare" if is_snare else "metal")
                if is_snare:
                    self.assertGreater(float(row["brightness"]), 0.87)

    def test_bright_snare_and_pitched_toms(self):
        for kind, pitch, expected in [("snare", 4096, "PCM-snare"),
                                      ("tom", 4096, "PCM-tom"),
                                      ("tom", 6600, "FM")]:
            with self.subTest(kind=kind, pitch=pitch):
                data = spc(pitch=pitch, channels=2)
                struct.pack_into("<H", data, 0x10112, 3072)
                rng = random.Random(17)
                samples = []
                for i in range(6400):
                    t = i/32000
                    noise = 5*rng.uniform(-1, 1)
                    if kind == "snare":
                        y = (2*math.sin(2*math.pi*230*t)+noise)*math.exp(-t*24)
                    else:
                        y = 5*math.sin(2*math.pi*250*t)*math.exp(-t*14)+noise*math.exp(-t*170)
                    samples.append(round(max(-7, min(7, y))) & 15)
                for i in range(len(samples)//16):
                    addr = 0x500+i*9
                    data[addr] = 0xb0 + (i == len(samples)//16-1)
                    for j in range(8):
                        k = 16*i+2*j
                        data[addr+1+j] = 16*samples[k]+samples[k+1]
                self.file.write_bytes(data)
                self.convert("--force", "--pcm", "drums", "--details", self.file)
                with (self.out / "tone.csv").open() as f:
                    row = next(csv.DictReader(f))
                self.assertEqual(row["route"], expected)
                tracks = inspect(self.out / "tone.mdx")
                if expected != "FM":
                    self.assertEqual(row["pdx_slots"], "2")
                    self.assertTrue(tracks[8][1] and tracks[9][1])
                else:
                    self.assertTrue(tracks[0][1] and tracks[1][1])

    def test_falling_tom_with_noisy_attack(self):
        rng = random.Random(312)
        x = []
        for j in range(4000):
            t = j/32000
            body = 6*math.sin(2*math.pi*(260*t-420*t*t))*math.exp(-t*22)
            x.append(body+5*rng.uniform(-1, 1)*math.exp(-t*115))
        self.file.write_bytes(brr_sample(spc(pitch=4096), x))
        self.convert("--details", "--pcm", "drums", self.file)
        self.assertIn("PCM-tom", (self.out / "tone.csv").read_text())
        self.assertTrue(inspect(self.out / "tone.mdx")[8][1])

    def test_noisy_loop_can_be_a_snare_or_a_crash(self):
        rng = random.Random(173)
        samples = [rng.uniform(-4.5, 4.5)+2.6*math.sin(i*2*math.pi/128) for i in range(6400)]
        self.file.write_bytes(brr_sample(spc(pitch=4096), samples, 2048))
        for duration, kind, route in [(.085, "snare", "PCM-snare"), (.65, "metal", "FM")]:
            with self.subTest(duration=duration):
                self.convert("--details", "--force", "--seconds", duration, self.file)
                with (self.out / "tone.csv").open() as f:
                    row = next(csv.DictReader(f))
                self.assertEqual((row["type"], row["route"]), (kind, route))
                inspect(self.out / "tone.mdx")

    def test_cymbal_noise_and_release(self):
        for length in (2560, 9600):
            with self.subTest(length=length):
                rng = random.Random(137)
                x = [rng.uniform(-4, 4) for _ in range(length+1)]
                noise = [b-a for a, b in zip(x, x[1:])]
                self.file.write_bytes(brr_sample(spc(pitch=4096), noise))
                self.convert("--details", "--force", self.file)
                with (self.out / "tone.csv").open() as f:
                    row = next(csv.DictReader(f))
                self.assertEqual((row["type"], row["route"]), ("metal", "FM"))
                self.assertFalse(list(self.out.glob("*.pdx")))
                inspect(self.out / "tone.mdx")
                short = length == 2560
                bank = (self.out / "tone.opm").read_text()
                self.assertGreater(int(row["auditions"]), 300)
                self.assertGreaterEqual(float(row["fit_score"]), float(row["reference_score"]))
                self.assertTrue(all(row[f"alg{i}_score"] for i in range(8)))
                self.assertIn(f"CH: 192 {row['feedback']} {row['algorithm']} ", bank)
                if not RENDER:
                    continue
                subprocess.run([str(RENDER), "out/tone.mdx", "tone.wav"], cwd=self.root,
                               capture_output=True, check=True)
                with wave.open(str(self.root / "tone.wav")) as w:
                    y = array("h", w.readframes(w.getnframes()))[::2]
                segment = y[300:3000]
                power = sum(v*v for v in segment)
                # A pitched ring gives a strong autocorrelation peak.
                periodic = max(abs(sum(a*b for a, b in zip(segment, segment[lag:])))
                               for lag in range(20, 320))
                self.assertLess(periodic, .45*power)
                off = round(length*44100/32000)
                tail = sum(v*v for v in y[off+1323:off+2646])
                self.assertGreater(tail, .005*power)
                if short:
                    self.assertLess(sum(v*v for v in y[off+8820:off+10143]), .001*power)
                else:
                    # Track brightness independently of the decay in short
                    # windows. A moving FM index used to produce a swirling tail.
                    brightness = []
                    for start in range(512, 11392, 160):
                        block = y[start:start+160]
                        diff = sum((a-b)**2 for a, b in zip(block, block[1:]))
                        brightness.append(10*math.log10(diff / sum(v*v for v in block)))
                    mean = sum(brightness)/len(brightness)
                    variance = sum((v-mean)**2 for v in brightness)/len(brightness)
                    self.assertLess(math.sqrt(variance), .55)

    def test_cymbal_legacy_and_short_search(self):
        for length, mode in [(2560, "legacy"), (320, "auto")]:
            rng = random.Random(137)
            x = [rng.uniform(-4, 4) for _ in range(length+1)]
            noise = [b-a for a, b in zip(x, x[1:])]
            self.file.write_bytes(brr_sample(spc(pitch=4096), noise))
            self.convert("--details", "--force", "--fit", mode, self.file)
            with (self.out / "tone.csv").open() as f:
                row = next(csv.DictReader(f))
            self.assertEqual(row["type"], "metal")
            if mode == "legacy":
                self.assertEqual(row["auditions"], "0")
                self.assertIn("CH: 192 7 4", (self.out / "tone.opm").read_text())
            else:
                self.assertGreater(int(row["auditions"]), 300)
                self.assertLess(float(row["harmonic_weight"]), .2)

    def test_slap_bass_strike_and_register(self):
        # A 62.5 Hz loop, with an optional short high partial before the loop.
        banks = []
        for harmonic, pitch, duration, kind in [(36, 4096, .25, "slap"), (58, 4096, .25, "slap"),
                                                (0, 4096, .25, "tone"), (36, 9600, .25, "tone"),
                                                (36, 4096, 1, "tone")]:
            with self.subTest(harmonic=harmonic, pitch=pitch, duration=duration):
                data = spc(pitch=pitch, channels=3)
                for ch, ratio in enumerate((.8, 1., 1.25)):
                    struct.pack_into("<H", data, 0x10102+16*ch, round(pitch*ratio))
                x = []
                for i in range(4096):
                    phase = 2*math.pi*i/512
                    body = 3*math.sin(phase)+2*math.sin(2*phase)+math.sin(3*phase)
                    x.append(body+2.5*math.sin(harmonic*phase)*max(0, 1-i/2304))
                self.file.write_bytes(brr_sample(data, x, 3584))
                self.convert("--details", "--force", "--seconds", duration, self.file)
                with (self.out / "tone.csv").open() as f:
                    row = next(csv.DictReader(f))
                self.assertEqual((row["type"], row["route"]), (kind, "FM"))
                self.assertAlmostEqual(float(row["root_hz"]), 62.5, delta=1)
                if kind == "slap":
                    self.assertGreater(int(row["auditions"]), 500)
                    self.assertGreaterEqual(float(row["fit_score"]), float(row["reference_score"]))
                    key = inspect(self.out / "tone.mdx")[1][1][0]
                    hz = 440*2**((key+14.92-int(row["key_shift"])-69)/12)
                    self.assertAlmostEqual(hz, 62.5, delta=.3)
                    self.convert("--fit", "legacy", "--force", "--seconds", duration, self.file)
                    banks.append((self.out / "tone.opm").read_text())
                    self.assertIn("CH: 192 7 0 ", banks[-1])
                    self.assertIn(" 3 8 6 0 0", banks[-1].split("C1: ")[1].splitlines()[0])
                    mdx = self.out / "tone.mdx"
                    voice = mdx.read_bytes()[-27:]
                    self.assertEqual(voice[1], 7 << 3)
                    self.assertEqual([v >> 6 for v in voice[11:15]], [1, 1, 3, 0])
                    self.assertEqual(voice[6] & 15, 0)
                    key = inspect(mdx)[1][1][0]
                    self.assertAlmostEqual(440*2**((key+14.92-69)/12)/2, 62.5, delta=.3)
        self.assertEqual(len(banks), 2)
        self.assertNotEqual(banks[0], banks[1])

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

    def test_distorted_guitar_needs_melodic_use(self):
        melody = [0, 2, 4, 5, 7, 9]
        for keys, noise, expected in [([0]*6, 4.8, False), (melody, 4.8, True), (melody, 3.2, False)]:
            rng = random.Random(42)
            samples = []
            for i in range(6400):
                t = 2*math.pi*i/160
                upper = sum(math.sin(t*h+.8*h*h) for h in range(6, 27, 2))
                samples.append(upper+1.6*math.sin(t*17)+rng.uniform(-noise, noise))
            data = spc(pitch=2048, channels=6)
            for ch, key in enumerate(keys):
                struct.pack_into("<H", data, 0x10102+16*ch, round(2048*2**(key/12)))
            self.file.write_bytes(brr_sample(data, samples, loop=0))
            self.convert("--force", "--details", self.file)
            with (self.out / "tone.csv").open() as f:
                row = next(csv.DictReader(f))
            self.assertEqual(row["type"] == "guitar", expected)
            if noise == 3.2:
                self.assertEqual(row["type"], "tone")
                self.assertAlmostEqual(float(row["root_hz"]), 200, delta=1)
            if expected:
                self.assertAlmostEqual(float(row["root_hz"]), 400, delta=1)
                self.assertEqual(row["route"], "FM")
                self.assertGreater(int(row["auditions"]), 200)
                automatic = (self.out / "tone.mdx").read_bytes()
                self.convert("--fit", "legacy", "--force", self.file)
                voice = (self.out / "tone.mdx").read_bytes()[-27:]
                self.assertEqual(voice[1], 5 << 3)
                self.assertEqual(list(voice[3:7]), [0x71, 1, 1, 1])
                self.assertEqual(list(voice[7:11]), [22, 21, 25, 0])
                self.convert("--force", "--fit", "search", "--details", self.file)
                self.assertEqual(automatic, (self.out / "tone.mdx").read_bytes())
                with (self.out / "tone.csv").open() as f:
                    fitted = next(csv.DictReader(f))
                self.assertEqual(fitted["route"], "FM")
                self.assertGreater(int(fitted["auditions"]), 200)
                self.assertEqual(fitted["root_hz"], row["root_hz"])

    def test_periodic_distortion_keeps_pitch(self):
        data = spc(pitch=2048, channels=6)
        for ch, key in enumerate([0, 2, 4, 5, 7, 9]):
            struct.pack_into("<H", data, 0x10102+16*ch, round(2048*2**(key/12)))
        rng = random.Random(5)
        samples = []
        for i in range(6400):
            t = 2*math.pi*i/80
            harmonics = [2, 3, 4, 5, 6, 14, 17, 20, 21, 23, 25]
            samples.append(sum(math.sin(t*h+.8*h*h) for h in harmonics)+rng.uniform(-2.5, 2.5))
        self.file.write_bytes(brr_sample(data, samples, loop=0))
        self.convert("--details", self.file)
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
        self.assertGreater(float(row["periodicity"]), .5)
        self.assertEqual(row["type"], "guitar")
        self.assertAlmostEqual(float(row["root_hz"]), 400, delta=1)
        self.assertGreater(int(row["auditions"]), 200)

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

    def test_detuned_fourth_partial(self):
        for ratio, hit in [(3.92, True), (3.86, False)]:
            with self.subTest(ratio=ratio):
                self.file.write_bytes(ensemble(freq=540, fourth=ratio))
                self.convert("--force", "--details", self.file)
                self.assertEqual(",hit," in (self.out / "tone.csv").read_text(), hit)

    def test_sharp_pitched_hit(self):
        data = ensemble(freq=600, mode="sharp")
        self.file.write_bytes(data)
        self.convert("--details", self.file)
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
        self.assertGreaterEqual(float(row["periodicity"]), .5)
        self.assertEqual(row["route"], "PCM-hit")
        self.assertEqual(row["pdx_slots"], "2")
        for flags in (("--no-hits",), ("--pcm", "drums")):
            self.convert("--force", *flags, self.file)
            self.assertTrue(inspect(self.out / "tone.mdx")[0][1])
        struct.pack_into("<H", data, 0x10112, 3250)
        self.file.write_bytes(data)
        self.convert("--force", "--details", self.file)
        self.assertNotIn(",hit,", (self.out / "tone.csv").read_text())

    def test_hit_exclusions(self):
        for mode in ("noise", "octaves", "swell", "loop"):
            with self.subTest(mode=mode):
                self.file.write_bytes(ensemble(mode=mode))
                self.convert("--force", "--details", self.file)
                self.assertNotIn(",hit,", (self.out / "tone.csv").read_text())

    def test_hit_modes(self):
        self.file.write_bytes(ensemble())
        for args in (("--no-hits",), ("--pcm-hits", "--no-hits"), ("--pcm", "drums"), ("--fm-only",)):
            self.convert("--force", "--details", *args, self.file)
            mdx = self.out / "tone.mdx"
            notes = inspect(mdx)[0][1]
            self.assertLess(max(notes)-min(notes), 1)
            self.assertIn(",hit,", (self.out / "tone.csv").read_text())
            self.assertFalse(list(self.out.glob("*.pdx")))
        self.convert("--force", "--details", "--no-hits", "--pcm-add", "17", self.file)
        self.assertIn("PCM-added", (self.out / "tone.csv").read_text())

    def test_looped_top_heavy_hit(self):
        """A looped hit with a dominant upper octave still matches when gated short."""
        data = spc(pitch=2048, channels=2)
        struct.pack_into("<H", data, 0x10112, 3072)
        data[0x10104] = data[0x10114] = 25
        struct.pack_into("<HH", data, 0x400 + 4 * 25, 0x400, 0x400 + 9 * 40)
        # Use ADSR so the looped sample rises in ~30 ms and decays within ~350 ms.
        for ch in range(2):
            data[0x10100 + 16 * ch + 5] = 0xcb  # ADSR on, AR=11, DR=4
            data[0x10100 + 16 * ch + 6] = 0x1a  # SL=0, SR=26
        rng = random.Random(3)
        base = 1700
        ratios = [1, 2, 4, .25, .75, 1.5, 2.5, 3, .42, .63, 1.18, 1.37, 2.21, 3.31]
        amps = [0.34, 0.72, 2.1] + [0.72] * (len(ratios) - 3)
        layers = [(base * r, rng.uniform(-math.pi, math.pi), a) for r, a in zip(ratios, amps)]
        points = []
        for j in range(5120):
            t = j / 32000
            y = sum(a * math.sin(2 * math.pi * f * t + ph) for f, ph, a in layers) + rng.uniform(-1.8, 1.8)
            points.append(round(max(-7, min(7, y))) & 15)
        for i in range(len(points) // 16):
            addr = 0x500 + i * 9
            data[addr] = 0xb0 + (3 if i == len(points) // 16 - 1 else 0)
            for j in range(8):
                k = 16 * i + j * 2
                data[addr + 1 + j] = 16 * points[k] + points[k + 1]
        self.file.write_bytes(data)
        self.convert("--force", "--details", self.file)
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
        self.assertEqual(row["looped"], "1")
        self.assertEqual((row["type"], row["route"]), ("hit", "PCM-hit"))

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

    def test_sampled_attack_and_beating_tail(self):
        data = spc(pitch=4096)
        # A quiet introduction followed by a sharp swell, then a loop
        # whose internal beating must not become repeated volume commands.
        samples = []
        for i in range(8192):
            amplitude = (1 if i < 2400 else 6) if i < 4096 else 4+3*math.sin(2*math.pi*i/2048)
            samples.append(amplitude*math.sin(2*math.pi*i/64))
        self.file.write_bytes(brr_sample(data, samples, loop=4096))
        self.convert(self.file)
        levels = []
        ticks, _ = inspect(self.out / "tone.mdx", levels)[0]
        self.assertEqual(ticks, 372)
        self.assertGreater(levels[0][1]-min(v for _, v in levels), 8)
        self.assertLessEqual(max(abs(a-b) for (_, a), (_, b) in zip(levels, levels[1:])), 4)
        self.assertLess(levels[-1][0], 100)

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

    def test_all_algorithm_trials_and_reproducibility(self):
        self.file.write_bytes(spc(harmonic=.55))
        self.convert("--details", self.file)
        mdx = self.out / "tone.mdx"
        first = mdx.read_bytes()
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
        self.assertGreaterEqual(int(row["auditions"]), 200)
        self.assertEqual(int(row["algorithm"]), first[-26] & 7)
        self.assertEqual(int(row["feedback"]), first[-26] >> 3)
        for i in range(8):
            score = float(row[f"alg{i}_score"])
            self.assertTrue(math.isfinite(score))
            self.assertLessEqual(score, float(row["fit_score"])+.0011)
        self.assertGreaterEqual(float(row["fit_score"]), float(row["reference_score"]))
        self.convert("--force", "--fit", "auto", self.file)
        self.assertEqual(first, mdx.read_bytes())
        self.convert("--force", "--details", "--fit", "legacy", self.file)
        with (self.out / "tone.csv").open() as f:
            row = next(csv.DictReader(f))
        self.assertEqual((row["algorithm"], row["auditions"]), ("4", "0"))
        self.convert("--fit", "bad", self.file, status=2)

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
