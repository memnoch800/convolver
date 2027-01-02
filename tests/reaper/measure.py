"""Makes the test tone, and judges what test.lua rendered. Standard library only."""
import array, math, os, struct, sys

FS = 48000


def write_tone(path):
    a = array.array("h")
    for i in range(8 * FS):
        a.append(int(6000 * math.sin(2 * math.pi * 440 * i / FS)))
        a.append(int(6000 * math.sin(2 * math.pi * 550 * i / FS)))
    d = a.tobytes()
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 36 + len(d)) + b"WAVEfmt " +
                struct.pack("<IHHIIHH", 16, 1, 2, FS, FS * 4, 4, 16) + b"data" + struct.pack("<I", len(d)) + d)


def read(path):
    b = open(path, "rb").read()
    i = 12
    while i + 8 <= len(b):
        t, n = b[i:i + 4], struct.unpack("<I", b[i + 4:i + 8])[0]
        if t == b"fmt ":
            fmt = struct.unpack("<HHIIHH", b[i + 8:i + 24])
        if t == b"data":
            d = b[i + 8:i + 8 + n]
        i += 8 + n + (n & 1)
    assert fmt[1] == 2 and fmt[2] == FS and fmt[5] == 32, fmt
    a = array.array("f", d[:len(d) // 8 * 8])
    return a[0::2], a[1::2]


def rms(x, t0, t1):
    s = x[int(t0 * FS):int(t1 * FS)]
    return math.sqrt(sum(v * v for v in s) / len(s))


def db(x):
    return 20 * math.log10(max(x, 1e-12))


def main(out):
    bad = []

    def check(ok, what):
        print(("ok    " if ok else "FAIL  ") + what)
        if not ok:
            bad.append(what)

    res = dict(l.rstrip("\n").split("=", 1) for l in open(os.path.join(out, "result.txt")) if "=" in l)
    print("REAPER", res.get("reaper"))
    check(res.get("done") == "1" and "missing" not in res and "error" not in res,
          "the script ran to its end %s%s" % (res.get("missing", ""), res.get("error", "")))
    # REAPER also looks in the system's plugin folders: an installed copy must not stand in.
    here = os.path.basename(os.path.dirname(os.path.abspath(out)))
    check(here in res.get("file", ""), "the built plugin was loaded: %s" % res.get("file", "").split("<")[0])
    w = lambda n: read(os.path.join(out, n + ".wav"))
    l, r = w("plain")
    check(all(map(math.isfinite, l)) and all(map(math.isfinite, r)), "only numbers in the render")
    check(rms(l, 3, 7) > 1e-3 and rms(r, 3, 7) > 1e-3, "sound: %.1f and %.1f dB" % (db(rms(l, 3, 7)), db(rms(r, 3, 7))))
    diff = [a - b for a, b in zip(l, r)]
    check(rms(diff, 3, 7) > 0.3 * rms(l, 3, 7), "stereo: the sides differ")
    al, ar = w("auto")
    # The gain knob at 0.5 and 0.1, two seconds each; the last half second of each stretch.
    lv = [db(rms(al, 2 * k + 1.5, 2 * k + 2)) for k in range(4)]
    check(min(lv[0], lv[2]) - max(lv[1], lv[3]) > 12, "automated knob: " + ", ".join("%.1f" % v for v in lv) + " dB")
    bl, br = w("reopened")
    d = max(max(abs(a - b) for a, b in zip(al, bl)), max(abs(a - b) for a, b in zip(ar, br)))
    check(d < 1e-3, "the reopened project sounds the same (largest difference %.1e)" % d)
    check(abs(float(res.get("macro_after", -1)) - 0.25) < 1e-4 and float(res.get("dry_after", -1)) == 0, "knobs saved in the project")
    ll, lr = w("loud")
    pk = max(max(map(abs, ll)), max(map(abs, lr)))
    check(0.5 < pk <= 1.0001, "the limiter holds a loud board: peak %.4f" % pk)
    old, ref = os.path.join(out, "old_project.wav"), os.environ.get("KC_OLD_RENDER")
    if os.path.exists(old) and ref:
        ol, _ = read(old)
        rl, _ = read(ref)
        d = max(abs(a - b) for a, b in zip(ol, rl))
        check(d < 1e-3, "a project from an older version sounds as it did (largest difference %.1e)" % d)
    print("REAPER TEST FAILED" if bad else "REAPER TEST PASSED")
    return 1 if bad else 0


if __name__ == "__main__":
    if sys.argv[1] == "tone":
        write_tone(sys.argv[2])
    else:
        sys.exit(main(sys.argv[1]))
