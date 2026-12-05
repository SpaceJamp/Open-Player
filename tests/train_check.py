"""Checks train.py, train_diag.py and model.py. The training runs need CUDA and ffmpeg, the rotation check ffmpeg.

    python tests/train_check.py
"""
import math
import random
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np
import torch

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
# the runs below write training.json for the player: into a temp folder, never the real settings folder
import os  # noqa: E402
os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="op-train-check-")
import train  # noqa: E402
import train_diag  # noqa: E402
from model import VSR  # noqa: E402

torch.manual_seed(0)
x = torch.rand(2, 3, 64, 96)

# --more restarts the cosine over the new steps only: base is where that run began
assert train.lr_at(100_000, 200_000, 2e-4, base=100_000) == 2e-4
assert abs(train.lr_at(200_000, 200_000, 2e-4, base=100_000) - 2e-4 / 20) < 1e-12

# batch size from the card's memory
G = 2**30
assert train.auto_batch(64 * G, 256, 8) == 8  # never above 8
assert train.auto_batch(G, 256, 8) == 1  # at least 1
assert train.auto_batch(4 * G, 512, 8) < train.auto_batch(4 * G, 256, 8) < train.auto_batch(4 * G, 256, 4)

# the DCT is orthonormal, so compressing and decompressing loses only what quantisation throws away
assert torch.allclose(train.DCT @ train.DCT.T, torch.eye(8), atol=1e-6)
near_lossless = (train.blocky(x, 100) - x).abs().max().item()
assert near_lossless < 0.02, near_lossless
crushed = (train.blocky(x, 30) - x).abs().mean().item()
assert crushed > 0.02, crushed

# blur keeps a flat image flat and keeps the shape
flat = torch.full((1, 3, 32, 32), 0.4)
assert torch.allclose(train.blur(flat, 1.2), flat, atol=1e-6)
assert train.blur(x, 0.7).shape == x.shape

# frequency loss: 0 for identical images, positive for a blurred copy, and gradients reach the prediction
assert train.fft_loss(x, x).item() == 0
soft = train.blur(x, 1.5)
assert train.fft_loss(soft, x).item() > 0
p = soft.clone().requires_grad_()
train.fft_loss(p, x).backward()
assert p.grad is not None and p.grad.abs().sum() > 0
assert train.fft_loss(x.bfloat16(), x).dtype == torch.float32  # computed in fp32 even for autocast outputs
# same per-pixel error, same loss, at any crop size: else --fft-loss W means something different per --crop and
# swamps the pixel loss (unnormalised FFTs grow with sqrt(h*w))
g = torch.Generator().manual_seed(0)
small, big = (torch.randn(1, 3, n, n, generator=g) * 0.05 for n in (32, 256))
fs, fb = train.fft_loss(small, torch.zeros_like(small)).item(), train.fft_loss(big, torch.zeros_like(big)).item()
assert 0.9 < fb / fs < 1.1 and fb < 0.1, (fs, fb)  # about 0.89 x the error's std (mean |complex gaussian|)

# degraded input: right size and range, and the same from the same seed (the validation set relies on that)
hr = torch.rand(2, 4, 3, 64, 64)
a = train.make_lr(hr, 2, torch.Generator().manual_seed(7))
b = train.make_lr(hr, 2, torch.Generator().manual_seed(7))
assert a.shape == (2, 4, 3, 32, 32) and a.min() >= 0 and a.max() <= 1
assert torch.equal(a, b)
# each clip in a batch gets its own damage, shared by its frames: same clip twice -> different inputs
same_clip = hr[:1].repeat(2, 1, 1, 1, 1)
two = train.make_lr(same_clip, 2, torch.Generator().manual_seed(3))
assert not torch.equal(two[0], two[1])

# validation score
val_hr = (torch.rand(3, 4, 3, 64, 64) * 255).byte()
val_lr = train.make_lr(val_hr.float() / 255, 2, torch.Generator().manual_seed(1)).half()
gain = train_diag.score(VSR(2, 16, 2).to(memory_format=torch.channels_last), val_lr, val_hr, 2, train.unroll)["gain"]  # real net runs
assert math.isfinite(gain), gain

# validation set: made once from held-out videos, reused unchanged after a video is added, refused if --crop changes
class FakeClips:
    def __init__(self, names, crop=64):
        self.root, self.frames, self.crop = Path("/videos"), 2, crop
        self.videos = [(self.root / n, 128, 128, 60.0) for n in names]

    def decode(self):
        return np.random.randint(0, 256, (self.frames, 128, 128, 3), np.uint8)


with tempfile.TemporaryDirectory() as d:
    path = Path(d) / "vsr.val.pt"
    first = FakeClips(["a.mp4", "b.mp4", "c.mp4", "sub/d.mp4"])
    lr1, hr1, made = train.validation_set(first, 2, path)
    held = torch.load(path)["held"]
    assert made and len(held) == train.VAL_VIDEOS and lr1.shape[0] == train.VAL_CLIPS
    assert not {v[0].relative_to(first.root).as_posix() for v in first.videos} & set(held), "held-out videos left in"
    again = FakeClips(["a.mp4", "b.mp4", "c.mp4", "sub/d.mp4", "new.mp4"])  # a video added between runs
    lr2, hr2, made = train.validation_set(again, 2, path)
    assert not made and torch.equal(lr1, lr2) and torch.equal(hr1, hr2)
    assert len(again.videos) == 5 - train.VAL_VIDEOS and any(v[0].name == "new.mp4" for v in again.videos)
    try:
        train.validation_set(FakeClips(["a.mp4", "b.mp4"], crop=128), 2, path)
        raise AssertionError("a different --crop must be refused")
    except SystemExit:
        pass

# checkpoints are written whole or not at all (a kill mid-save must not corrupt the resume file), and a torn last
# line in the diagnostics log is skipped instead of stopping every later start
import train_diag  # noqa: E402
from model import load as load_model, save as save_model  # noqa: E402
with tempfile.TemporaryDirectory() as d:
    save_model(VSR(2, 8, 1), f"{d}/c.pt", step=7)
    assert load_model(f"{d}/c.pt", "cpu").scale == 2 and not list(Path(d).glob("*.tmp")), "save must leave no temp file"
    Path(f"{d}/x.diag.jsonl").write_text('{"type": "window", "step": 100}\n{"type": "val", "st')
    assert [r["step"] for r in train_diag.read(f"{d}/x.diag.jsonl")] == [100]

# training.json: the player's Training tab reads it from its settings folder; written whole or not at all
with tempfile.TemporaryDirectory() as d:
    import json, os, time
    old = os.environ.get("XDG_CONFIG_HOME")
    os.environ["XDG_CONFIG_HOME"] = d
    try:
        assert train.status_file() == Path(d) / "open-player" / "training.json"
        train.write_status(state="training", step=5, steps=10, loss=0.25, val_db=1.5, best_db=1.6, s_per_step=0.2,
                           eta_s=1.0, suggest="ok", out="x.pt")
        st = json.loads(train.status_file().read_text())
        assert st["state"] == "training" and st["step"] == 5 and st["steps"] == 10 and st["best_db"] == 1.6
        assert abs(st["updated"] - time.time()) < 60 and not list(train.status_file().parent.glob("*.tmp"))
        train.write_status(state="finished", step=10, steps=10, val_db=float("nan"))  # NaN can't break the JSON
        assert json.loads(train.status_file().read_text())["state"] == "finished"
    finally:
        if old is None: del os.environ["XDG_CONFIG_HOME"]
        else: os.environ["XDG_CONFIG_HOME"] = old

# the player counts the videos in the Training tab's folder by train.py's extensions
import re  # noqa: E402
cpp = (Path(train.__file__).parent / "player" / "training_run.cpp").read_text(encoding="utf-8")
assert set(re.search(r"exts\[\] = \{([^}]*)\}", cpp).group(1).replace('"', "").replace(" ", "").split(",")) == train.VIDEO_EXT
# model.py's own checks: the warp, the lean size, loading older checkpoints
subprocess.run([sys.executable, str(Path(train.__file__).with_name("model.py"))], check=True)

# --pairs: the player's --collect files (format in player/collect.h) read back as low-res frames and their upscale
with tempfile.TemporaryDirectory() as d:
    lr8 = np.random.randint(0, 256, (2, 3, 4, 6), np.uint8)
    hr8 = np.random.randint(0, 256, (2, 3, 8, 12), np.uint8)
    head = b"OPPAIR1\0" + np.array([2, 6, 4, 12, 8], "<i4").tobytes()
    Path(f"{d}/pair-1.bin").write_bytes(head + lr8.tobytes() + hr8.tobytes())
    Path(f"{d}/pair-2.bin.tmp").write_bytes(b"half written")  # the player renames only whole files
    Path(f"{d}/pair-3.bin").write_bytes(head + lr8.tobytes())  # cut short
    Path(f"{d}/pair-4.bin").write_bytes(b"OPPAIR1\0" + np.array([2, 6, 4, 18, 12], "<i4").tobytes()
                                        + lr8.tobytes() + np.zeros(2 * 3 * 12 * 18, np.uint8).tobytes())  # 3x
    Path(f"{d}/pair-5.bin").write_bytes(head + lr8.tobytes() + hr8.tobytes())  # deleted below, mid-run
    pairs = train.Pairs(d, 2)
    assert [f.name for f in pairs.files] == ["pair-1.bin", "pair-5.bin"], pairs.files
    Path(f"{d}/pair-5.bin").unlink()
    for _ in range(8):  # the missing file is skipped, not a crash
        plr, phr = pairs[0]
    assert plr.shape == (2, 3, 4, 6) and phr.shape == (2, 3, 8, 12) and plr.dtype == torch.uint8
    assert np.array_equal(plr.numpy(), lr8) and np.array_equal(phr.numpy(), hr8)
    assert [f.name for f in train.Pairs(d, 3).files] == ["pair-4.bin"]  # a 3x model takes only the 3x file

# clip sampling: each title (a top-level file or folder, e.g. a whole series) is picked equally often
w = train.title_weights([Path("/v/a.mp4"), Path("/v/S/e1.mkv"), Path("/v/S/e2.mkv"), Path("/v/S/x/e3.mkv")], Path("/v"))
assert w == [1.0, 1 / 3, 1 / 3, 1 / 3], w

# distillation: W=0 is the plain loss; the teacher gets no gradient and does not change; a tiny run with --teacher works
dh, dl = torch.rand(2, 3, 3, 32, 32), torch.rand(2, 3, 3, 16, 16)
student, teacher = VSR(2, 8, 1), VSR(2, 8, 1)
souts, _ = train.unroll(student, dl)
with torch.no_grad():
    touts = train.unroll(teacher, dl)[0]
plain = train.pixel_loss(souts, dh)
assert torch.equal(train.pixel_loss(souts, dh, touts, 0.0), plain), "W=0 must equal the plain loss"
assert not torch.equal(train.pixel_loss(souts, dh, touts, 0.5), plain)
before = [p.clone() for p in teacher.parameters()]
opt = torch.optim.SGD(student.parameters(), lr=0.1)
train.pixel_loss(souts, dh, touts, 1.0).backward()
opt.step()
assert all(p.grad is None for p in teacher.parameters()) and not any(t.requires_grad for t in touts)
assert all(torch.equal(a, b) for a, b in zip(before, teacher.parameters())), "teacher changed"

if torch.cuda.is_available() and shutil.which("ffmpeg"):  # train.py trains on cuda only
    with tempfile.TemporaryDirectory() as d:
        for i in range(3):
            subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size=96x96:rate=25", "-t", "3",
                            "-pix_fmt", "yuv420p", f"{d}/v{i}.mp4"], check=True)
        from model import save
        save(VSR(2, 8, 2, False), f"{d}/teacher.pt")
        cmd = [sys.executable, str(Path(train.__file__)), d, "--out", f"{d}/s.pt", "--teacher", f"{d}/teacher.pt",
               "--distill", "0.5", "--size", "fast", "--crop", "32", "--frames", "2", "--batch", "2", "--steps", "100",
               "--workers", "0"]
        r = subprocess.run(cmd, capture_output=True, text=True)
        assert r.returncode == 0 and "distill" in r.stdout, r.stdout + r.stderr
        ck = torch.load(f"{d}/s.pt")
        assert Path(ck["teacher"]) == Path(f"{d}/teacher.pt").resolve() and ck["distill"] == 0.5  # stored absolute

        status = Path(os.environ["XDG_CONFIG_HOME"]) / "open-player" / "training.json"
        quick = [sys.executable, str(Path(train.__file__)), d, "--size", "fast", "--crop", "32", "--frames", "2",
                 "--batch", "2", "--workers", "0"]
        # the player's Stop: a training.stop file next to training.json; train.py saves, deletes it and exits
        import json, time
        stop = status.with_name("training.stop")
        stop.write_text("")  # a stale one from an earlier run must not stop the next run at once
        p = subprocess.Popen(quick + ["--out", f"{d}/stop.pt", "--steps", "100000"], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True)
        fresh = 0
        for line in p.stdout:  # once it is training, ask it to stop
            if line.startswith("step 100 "):
                # the status is written every 2 s, not only every 100 steps: within 3 s it is past step 100
                time.sleep(3)
                live = json.loads(status.read_text())
                fresh = live["step"]
                stop.write_text("")
        p.wait(timeout=120)
        assert fresh > 100, fresh
        # what the player parses (player/training_run.cpp's test reads tests/training_status.json): the same fields
        example = json.loads((Path(__file__).parent / "training_status.json").read_text(encoding="utf-8"))
        assert set(live) == set(example), set(live) ^ set(example)
        assert p.returncode == 0 and json.loads(status.read_text())["state"] == "stopped" and not stop.exists()
        assert 100 <= torch.load(f"{d}/stop.pt")["step"] < 100000
        # Stop pressed while it's still starting (Python, torch, the GPU): it stops at the first step, not 100000 later
        p = subprocess.Popen(quick + ["--out", f"{d}/early.pt", "--steps", "100000"], stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL)
        time.sleep(2)
        stop.write_text("")
        p.wait(timeout=120)
        assert json.loads(status.read_text())["state"] == "stopped" and torch.load(f"{d}/early.pt")["step"] < 100
        # --more: another N steps on a finished model, its schedule over the new N only
        r = subprocess.run(quick + ["--out", f"{d}/s.pt", "--resume", f"{d}/s.pt", "--more", "100"],
                           capture_output=True, text=True)
        assert r.returncode == 0, r.stdout + r.stderr
        ck = torch.load(f"{d}/s.pt")
        assert ck["step"] == 200 and ck["base"] == 100, (ck["step"], ck.get("base"))
        # a resumed run keeps its checkpoint's teacher (s.pt was trained with one)
        assert ck["teacher"] and ck["distill"] == 0.5, (ck.get("teacher"), ck.get("distill"))
        # --more-if-done N (the player's Start): an unfinished checkpoint just resumes, a finished one gets N more
        p = subprocess.Popen(quick + ["--out", f"{d}/u.pt", "--steps", "200"], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True)
        for line in p.stdout:
            if line.startswith("step 100 "):
                stop.write_text("")
        p.wait(timeout=120)
        assert torch.load(f"{d}/u.pt")["step"] < 200
        again = quick + ["--out", f"{d}/u.pt", "--resume", f"{d}/u.pt", "--more-if-done", "50"]
        r = subprocess.run(again, capture_output=True, text=True)
        ck = torch.load(f"{d}/u.pt")
        assert r.returncode == 0 and ck["step"] == 200 and ck.get("base", 0) == 0, (r.stderr, ck["step"])
        r = subprocess.run(again, capture_output=True, text=True)
        ck = torch.load(f"{d}/u.pt")
        assert r.returncode == 0 and ck["step"] == 250 and ck["base"] == 200, (r.stderr, ck["step"])
        # out of GPU memory at batch 8 (PyTorch's own cap, set low): the batch halves and training goes on
        capped = ("import sys, runpy, torch; torch.cuda.set_per_process_memory_fraction(0.15 * 2**30 / "
                  "torch.cuda.get_device_properties(0).total_memory); sys.argv = sys.argv[1:]; "
                  "runpy.run_path(sys.argv[0], run_name='__main__')")
        r = subprocess.run([sys.executable, "-c", capped, str(Path(train.__file__)), d, "--out", f"{d}/oom.pt",
                            "--size", "fast", "--crop", "96", "--frames", "8", "--batch", "8", "--workers", "0",
                            "--steps", "100"], capture_output=True, text=True)
        assert r.returncode == 0 and "out of GPU memory: batch now" in r.stdout, r.stdout + r.stderr
        assert json.loads(status.read_text())["batch"] < 8
        # a failed run says so in training.json, with the reason
        empty = Path(d) / "empty"
        empty.mkdir()
        r = subprocess.run(quick[:2] + [str(empty), "--out", f"{d}/e.pt"], capture_output=True, text=True)
        st = json.loads(status.read_text())
        assert r.returncode != 0 and st["state"] == "failed" and "no usable videos" in st["reason"], st
    distilled = "distill run ok"
else:
    distilled = "distill run skipped (no cuda/ffmpeg)"
# diagnostics (train_diag.py): metrics with known answers, suggestions engine, and a diag.jsonl from a tiny run
import json
import train_diag as td  # noqa: E402

gt = torch.zeros(1, 3, 3, 16, 16)
gt[..., 8:] = 1.0  # vertical step edge, constant over time
assert torch.allclose(td.ssim(gt, gt), torch.ones(1))
m = td.edge_mask(gt)
assert m[..., 7:9].all() and not m[..., :5].any() and not m[..., 11:].any(), "edge mask must hug the step"
noisy = gt + 0.1 * m + 0.01 * ~m  # error 0.1 on edges, 0.01 on flat areas
se_e, n_e, se_f, n_f = td.edge_flat_se(noisy, gt)
assert abs(td.db(se_e, n_e).item() - 20) < 1e-3 and abs(td.db(se_f, n_f).item() - 40) < 1e-3
flick = gt[:, :1].repeat(1, 4, 1, 1, 1) * 0 + 0.5
flick_out = flick.clone()
flick_out[:, 1::2] += 0.1  # output alternates 0.5/0.6, ground truth is steady
assert abs(td.flicker(flick_out, flick).item() - 0.1) < 1e-6
assert abs(td.flicker(flick, flick).item()) < 1e-9
assert td.flicker(flick, flick_out).item() < -0.09  # smoother than the truth is negative


def win(**kw):
    return {"type": "window", "step": 100, "steps_per_s": 5.0, "wait_frac": 0.02, "gpu_frac": 0.95, "mem_gb": 4.0,
            "lr": 1e-4, "gnorm_mean": 1.0, "gnorm_max": 1.5, "loss": 0.05, "nonfinite": 0, **kw}


def val(gain=3.0, **kw):
    return {"type": "val", "step": 1000, "gain": gain, "ssim": 0.9, "flicker": 0.0, "edge_db": 25.0, "flat_db": 30.0,
            "train_gain": gain + 0.3, "since_best": 0, "clips": [{"name": f"clip {i}", "gain": gain} for i in range(6)], **kw}


healthy = [win(), win(), val(2.0), val(2.5), val(3.0)]
assert td.suggest(healthy) == ["ok"], td.suggest(healthy)
has = lambda recs, word: any(word in x for x in td.suggest(recs))
assert has([win(wait_frac=0.4), win(wait_frac=0.4)], "data-bound")
assert has(healthy + [val(3.0, since_best=td.PLATEAU_EVALS)], "plateau")
assert has([val(3.0, train_gain=3.0 + td.OVERFIT_DB + 0.5)], "overfitting")
assert has([win(), win(), win(gnorm_max=50.0)], "unstable")
assert has([win(nonfinite=2)], "unstable")
bad = val(3.0)
bad["clips"][2] = {"name": "movie.mp4", "gain": 3.0 - td.WEAK_CLIP_DB - 1}
assert has([bad], "movie.mp4") and has([bad], "weak content")
# a near-flat clip (dark scene, black frames) bilinear already gets near-perfect: a small loss there isn't weak content
flat = val(3.0)
flat["clips"][2] = {"name": "clip 2", "gain": -2.0, "psnr": td.EASY_CLIP_DB + 2}
assert not has([flat], "weak content"), td.suggest([flat])
assert has([val(3.0, flicker=td.FLICKER_MAX * 2)], "flicker")
assert has([val(3.0, edge_db=10.0, flat_db=10.0 + td.EDGE_LAG_DB + 1)], "edges lag")

with tempfile.TemporaryDirectory() as d:
    dpath = Path(d) / "t.diag.jsonl"
    dg = td.Diag(dpath, window=2)
    tiny = VSR(2, 8, 1).to(memory_format=torch.channels_last)
    vhr = (torch.rand(2, 3, 3, 32, 32) * 255).byte()
    vlr = train.make_lr(vhr.float() / 255, 2, torch.Generator().manual_seed(1)).half()
    opt = torch.optim.SGD(tiny.parameters(), lr=1e-4)
    for step in range(1, 5):
        h = dg.next(iter([torch.rand(2, 3, 3, 32, 32)]))
        l = train.make_lr(h, 2)
        dg.got_batch(h, l)
        outs, _ = train.unroll(tiny, l)
        loss = sum(o.float().sub(h[:, t]).abs().mean() for t, o in enumerate(outs))
        opt.zero_grad(), loss.backward()
        gn = torch.nn.utils.clip_grad_norm_(tiny.parameters(), 1.0)
        opt.step()
        dg.end(step, loss, gn, 1e-4)
    gain, line = dg.validation(tiny, vlr, vhr, 2, 4, train.unroll)
    recs = [json.loads(x) for x in dpath.read_text().splitlines()]
    assert [r["type"] for r in recs] == ["window", "window", "val"], recs
    assert recs[0]["step"] == 2 and recs[0]["gnorm_max"] >= recs[0]["gnorm_mean"] > 0 and math.isfinite(recs[0]["loss"])
    v = recs[2]
    assert len(v["clips"]) == 2 and v["clips"][0]["name"] == "clip 0" and v["gain"] == gain and math.isfinite(gain)
    assert "clip 0" in td.summary(dpath)

# a video tagged as rotated (as phones save them) must decode to its stored pixels, not turned and scrambled
if shutil.which("ffmpeg"):
    with tempfile.TemporaryDirectory() as d:
        ff = ["ffmpeg", "-v", "error", "-y"]
        subprocess.run(ff + ["-f", "lavfi", "-i", "testsrc2=size=320x192:rate=25", "-t", "3", "-c:v", "libx264",
                             "-pix_fmt", "yuv420p", f"{d}/plain.mp4"], check=True)
        Path(d, "rot").mkdir(), Path(d, "plain").mkdir()
        subprocess.run(ff + ["-display_rotation", "90", "-i", f"{d}/plain.mp4", "-c", "copy", f"{d}/rot/v.mp4"], check=True)
        shutil.copy(f"{d}/plain.mp4", f"{d}/plain/v.mp4")
        frames = []
        for sub in ("plain", "rot"):
            random.seed(5)  # same start time and skip for both
            frames.append(train.Clips(f"{d}/{sub}", 2, 64).decode())
        assert np.array_equal(*frames), "rotated video decoded differently from its unrotated twin"
    rotation = "rotated video ok"
else:
    rotation = "rotation check skipped (no ffmpeg)"

print(f"train checks passed ({rotation}; {distilled}; compression error q100 {near_lossless:.4f}, q30 {crushed:.4f}; "
      f"untrained net {gain:+.2f} dB)")
