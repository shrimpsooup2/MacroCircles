#!/usr/bin/env python3
"""Render a Macro Circles preview video from levelgen's preview.json.

Draws the overlay the way the mod does in game (flat circles, approach rings, hold circles
whose ring fills while held, judgements from the simulated play) on a plain background,
mixes the song with hitsounds and encodes an MP4 with ffmpeg.

usage: render.py preview.json song.(mp3|ogg|wav) out.mp4 [--lead 1.5] [--size 1920x1080] [--fps 60]
                 [--workers 4] [--background game.mp4 [--dim 0.35]] [--caption TEXT]

With --background the overlay goes on top of a recording of the level (frame k = level time k / fps,
e.g. tools/webdashers/record.js), dimmed like the mod dims the game; held on its first frame during the
lead-in and on its last one after it ends.
"""

import argparse
import bisect
import json
import os
import subprocess
import sys
import tempfile
from multiprocessing import Process

import numpy as np
import skia

FONT_DIR = "/usr/share/fonts/opentype/inter"

# same palette as src/mod/Overlay.cpp
BG = (16, 16, 22)
COMBO_COLORS = [(255, 107, 158), (97, 199, 255), (255, 204, 92), (140, 235, 153)]
JUDGE_COLORS = {1: (115, 204, 255), 2: (115, 242, 115), 3: (255, 191, 77), 4: (255, 64, 64)}
RANK_COLORS = {"SS": (255, 214, 102), "S": (255, 214, 102), "A": (120, 230, 120), "B": (100, 180, 255), "C": (200, 140, 255)}


def font(name, size):
    path = os.path.join(FONT_DIR, name)
    tf = skia.Typeface.MakeFromFile(path) if os.path.exists(path) else skia.Typeface("DejaVu Sans")
    f = skia.Font(tf, size)
    f.setEdging(skia.Font.Edging.kSubpixelAntiAlias)
    f.setSubpixel(True)
    return f


def rgba(c, a=1.0):
    return skia.Color(int(c[0]), int(c[1]), int(c[2]), int(max(0, min(1, a)) * 255))


def clamp01(v):
    return max(0.0, min(1.0, v))


def smoother(u):
    u = clamp01(u)
    return u * u * u * (u * (u * 6 - 15) + 10)


class Scene:
    def __init__(self, data, args):
        self.d = data
        self.W, self.H = args.size
        self.fps = args.fps
        self.lead = args.lead
        m = data["map"]
        self.map = m
        self.objs = m["objects"]
        for o in self.objs:
            o.setdefault("hold", False)
        self.approach = m["approachTime"]
        self.fade_in = m["fadeInTime"]
        self.scale = self.H * 0.8 / 384.0
        self.ox = (self.W - 512 * self.scale) / 2
        self.oy = (self.H - 384 * self.scale) / 2 + self.H * 0.02
        self.r = m["radius"] * self.scale
        self.end_time = data["meta"]["endTime"]

        self.starts = [o["t"] for o in self.objs]
        self.first_t = self.objs[0]["t"] if self.objs else 0
        self.last_t = max((o["et"] for o in self.objs), default=0)

        # judge events
        play = data["play"]
        self.events = sorted(play["events"], key=lambda e: e["t"])
        self.ev_times = [e["t"] for e in self.events]
        self.final = {}
        self.head = {}
        for e in self.events:
            if e["head"]:
                self.head[e["obj"]] = e
            else:
                self.final[e["obj"]] = e
        self.final_stats = play["final"]
        # where each note was pressed (a circle's only event, a hold's or slider's first), for the timing bar
        self.hit_at = {}
        for e in self.events:
            o = self.objs[e["obj"]]
            if e["j"] == 4 or "off" not in e:
                continue
            if (o["hold"] or o["slider"]) and not e["head"]:
                continue
            self.hit_at.setdefault(e["obj"], (e["t"], e["off"]))

        # presses / releases of the simulated player
        self.presses = {}
        self.releases = {}
        for t, typ, key, obj, x, y in play["inputs"]:
            if typ == 0:
                self.presses[obj] = (t, x, y, key)
            else:
                self.releases[obj] = t

        self.build_cursor()

        self.f_num = font("Inter-Bold.otf", self.r * 0.8)
        self.num_dy = self.r * 0.29
        self.f_combo = font("Inter-Bold.otf", self.H * 0.05)
        self.f_acc = font("Inter-Bold.otf", self.H * 0.03)
        self.f_rank = font("Inter-Black.otf", self.H * 0.2)
        self.f_res = font("Inter-SemiBold.otf", self.H * 0.035)
        self.f_small = font("Inter-SemiBold.otf", self.H * 0.024)
        self.caption = getattr(args, "caption", "") or ""
        self.dim = getattr(args, "dim", 0.35)
        self.has_bg = bool(getattr(args, "background", ""))
        self.timing_bar = not getattr(args, "no_timing_bar", False)

    # ---------------------------------------------------------------- helpers

    def pf(self, x, y):
        return self.ox + x * self.scale, self.oy + y * self.scale

    def slider_pos(self, o, t):
        path = o["path"]
        if not path:
            return o["x"], o["y"]
        n = len(path)
        spans = o["repeats"] + 1
        dur = max(1e-6, (o["et"] - o["t"]) / spans)
        p = (t - o["t"]) / dur
        p = max(0.0, min(spans - 1e-9, p))
        k = int(p)
        frac = p - k
        if k % 2 == 1:
            frac = 1 - frac
        idx = frac * (n - 1)
        i0 = int(idx)
        i1 = min(n - 1, i0 + 1)
        u = idx - i0
        return path[i0][0] + (path[i1][0] - path[i0][0]) * u, path[i0][1] + (path[i1][1] - path[i0][1]) * u

    def slider_end(self, o):
        if not o["path"]:
            return o["x"], o["y"]
        return tuple(o["path"][-1]) if o["repeats"] % 2 == 0 else tuple(o["path"][0])

    def build_cursor(self):
        segs = []  # (t0, t1, kind, payload)
        order = sorted(self.presses.items(), key=lambda kv: kv[1][0])
        prev_t, prev_pos = -self.lead, (256.0, 192.0)
        for n, (obj, (tp, x, y, key)) in enumerate(order):
            o = self.objs[obj]
            gap = tp - prev_t
            move = min(max(0.12, gap * 0.85), 0.5)
            ts = max(prev_t, tp - move)
            segs.append((prev_t, ts, "hold", prev_pos))
            segs.append((ts, tp, "move", (prev_pos, (x, y))))
            if o["slider"]:
                tr = self.releases.get(obj, o["et"])
                off = (x - o["x"], y - o["y"])
                segs.append((tp, tr, "slider", (obj, off)))
                ex, ey = self.slider_pos(o, tr)
                prev_t, prev_pos = tr, (ex + off[0], ey + off[1])
            elif o["hold"]:
                nxt = order[n + 1][1][0] if n + 1 < len(order) else 1e9
                prev_t, prev_pos = max(tp, min(self.releases.get(obj, o["et"]), nxt)), (x, y)
            else:
                prev_t, prev_pos = tp, (x, y)
        segs.append((prev_t, 1e9, "hold", prev_pos))
        self.cur_segs = segs
        self.cur_starts = [s[0] for s in segs]

    def cursor(self, t):
        i = max(0, bisect.bisect_right(self.cur_starts, t) - 1)
        t0, t1, kind, p = self.cur_segs[i]
        if kind == "hold":
            return p
        if kind == "move":
            a, b = p
            u = smoother((t - t0) / max(1e-6, t1 - t0))
            return a[0] + (b[0] - a[0]) * u, a[1] + (b[1] - a[1]) * u
        obj, off = p
        x, y = self.slider_pos(self.objs[obj], min(t, t1))
        return x + off[0], y + off[1]

    def last_event(self, t):
        i = bisect.bisect_right(self.ev_times, t) - 1
        return i

    # ---------------------------------------------------------------- drawing
    # Mirrors src/mod/Overlay.cpp: flat circles, approach rings, hold rings that fill,
    # a dot for 100 / 50, an X for a miss, combo + accuracy + a progress line.

    def draw(self, canvas, vt, bg=None):
        t = vt - self.lead
        canvas.clear(skia.Color(*BG))
        if bg is not None:
            canvas.drawImage(bg, 0, 0)
            canvas.drawRect(skia.Rect(0, 0, self.W, self.H), skia.Paint(Color=rgba((0, 0, 0), self.dim)))
        self.draw_playfield(canvas, t)
        self.draw_effects(canvas, t)
        self.draw_cursor(canvas, t)
        self.draw_hud(canvas, t)
        if getattr(self, "timing_bar", True):
            self.draw_timing_bar(canvas, t)
        self.draw_caption(canvas, vt)
        self.draw_results(canvas, t)

    def draw_caption(self, c, vt):
        if not self.caption:
            return
        a = clamp01(vt / 0.4) * clamp01((5.5 - vt) / 0.8)
        if a <= 0:
            return
        y = self.H * 0.06
        for k, line in enumerate(self.caption.split("|")):
            f = self.f_acc if k == 0 else self.f_small
            self.text(c, line.strip(), self.H * 0.03, y, f, (255, 255, 255), 0.9 * a)
            y += self.H * 0.045

    def visible_range(self, t):
        hi = bisect.bisect_right(self.starts, t + self.approach)
        lo = hi
        while lo > 0 and self.objs[lo - 1]["et"] > t - 1.0:
            lo -= 1
        return max(0, lo - 2), hi

    def state(self, i, t):
        """'waiting', 'holding' or 'done' at time t."""
        e = self.final.get(i)
        if e and t >= e["t"]:
            return "done"
        h = self.head.get(i)
        o = self.objs[i]
        if (o["hold"] or o["slider"]) and h and t >= h["t"]:
            return "holding"
        return "waiting"

    def ring(self, c, x, y, radius, width, color, a):
        if a <= 0.003 or radius <= 0:
            return
        p = skia.Paint(AntiAlias=True, Style=skia.Paint.kStroke_Style, StrokeWidth=width, Color=rgba(color, a))
        c.drawCircle(x, y, radius, p)

    def arc(self, c, x, y, radius, width, frac, color, a):
        frac = clamp01(frac)
        if frac <= 0 or a <= 0.003:
            return
        p = skia.Paint(AntiAlias=True, Style=skia.Paint.kStroke_Style, StrokeWidth=width, Color=rgba(color, a),
                       StrokeCap=skia.Paint.kRound_Cap)
        c.drawArc(skia.Rect(x - radius, y - radius, x + radius, y + radius), -90, 360 * frac, False, p)

    def draw_playfield(self, c, t):
        lo, hi = self.visible_range(t)
        r = self.r
        # earlier notes on top: draw back to front
        for i in range(hi - 1, lo - 1, -1):
            o = self.objs[i]
            st = self.state(i, t)
            if st == "done":
                continue
            holding = st == "holding"
            color = COMBO_COLORS[o["color"] % len(COMBO_COLORS)]
            a = clamp01((t - (o["t"] - self.approach)) / max(1e-6, self.fade_in))
            if not holding and t > o["t"]:
                a *= clamp01(1 - (t - o["t"]) / max(0.02, o["w50"]))
            if a <= 0:
                continue
            x, y = self.pf(o["x"], o["y"])

            if o["slider"]:
                path = self.slider_path(o)
                edge = skia.Paint(AntiAlias=True, Style=skia.Paint.kStroke_Style, StrokeWidth=r * 2,
                                  StrokeCap=skia.Paint.kRound_Cap, StrokeJoin=skia.Paint.kRound_Join, Color=rgba((255, 255, 255), 0.75 * a))
                c.drawPath(path, edge)
                edge.setStrokeWidth(r * 2 * 0.86)
                edge.setColor(rgba(tuple(v * 0.35 for v in color), 0.85 * a))
                c.drawPath(path, edge)
                ex, ey = self.pf(*self.slider_end(o))
                self.ring(c, ex, ey, r * 0.86, r * 0.08, (255, 255, 255), 0.6 * a)

            if not (holding and o["slider"]):
                p = skia.Paint(AntiAlias=True, Color=rgba(color, 0.9 * a))
                c.drawCircle(x, y, r * 0.9, p)
                self.ring(c, x, y, r * 0.9, r * 0.09, (255, 255, 255), a)
                s = str(o["combo"])
                w = self.f_num.measureText(s)
                c.drawString(s, x - w / 2, y + self.num_dy, self.f_num, skia.Paint(AntiAlias=True, Color=rgba((255, 255, 255), a)))

            if o["hold"]:
                R = r * 1.22
                self.ring(c, x, y, R, r * 0.07, (255, 255, 255), 0.28 * a)
                if holding:
                    prog = clamp01((t - o["t"]) / max(1e-6, o["et"] - o["t"]))
                    self.arc(c, x, y, R, r * 0.17, prog, color, 1.0)
                    if prog >= 1:
                        self.ring(c, x, y, R, r * 0.2, (255, 255, 255), 0.9)

            if o["slider"] and t >= o["t"]:
                bx, by = self.pf(*self.slider_pos(o, t))
                c.drawCircle(bx, by, r * 0.75, skia.Paint(AntiAlias=True, Color=rgba(color, 1.0 if holding else 0.5)))
                self.ring(c, bx, by, r * 0.75, r * 0.08, (255, 255, 255), 1.0)
                if holding:
                    self.ring(c, bx, by, r * 1.9, r * 0.05, (255, 255, 255), 0.5)

            if t < o["t"] and not holding:
                k = (o["t"] - t) / self.approach
                self.ring(c, x, y, r * (1 + 2.6 * k), max(1.2, r * 0.06), color, a)

    def slider_path(self, o):
        path = skia.Path()
        pts = o["path"] or [[o["x"], o["y"]]]
        x, y = self.pf(*pts[0])
        path.moveTo(x, y)
        for px, py in pts[1:]:
            x, y = self.pf(px, py)
            path.lineTo(x, y)
        return path

    def draw_effects(self, c, t):
        r = self.r
        i = self.last_event(t)
        while i >= 0 and t - self.events[i]["t"] < 0.5:
            e = self.events[i]
            i -= 1
            o = self.objs[e["obj"]]
            age = t - e["t"]
            # where it happened: the circle (sliders end at their end point)
            if o["slider"] and not e["head"]:
                x, y = self.pf(*self.slider_end(o))
            else:
                x, y = self.pf(o["x"], o["y"])
            final = not e["head"]
            if final and e["j"] != 4 and age < 0.18:
                p = age / 0.18
                self.ring(c, x, y, r * (0.9 + 0.45 * p), r * 0.09, (255, 255, 255), 1 - p)
            if not final or age > 0.45:
                continue
            fade = 1 - age / 0.45
            if e["j"] in (2, 3):
                c.drawCircle(x, y + r * 0.2, r * 0.16, skia.Paint(AntiAlias=True, Color=rgba(JUDGE_COLORS[e["j"]], fade)))
            elif e["j"] == 4:
                s = r * 0.35
                p = skia.Paint(AntiAlias=True, Style=skia.Paint.kStroke_Style, StrokeWidth=r * 0.14,
                               StrokeCap=skia.Paint.kRound_Cap, Color=rgba(JUDGE_COLORS[4], fade))
                c.drawLine(x - s, y - s, x + s, y + s, p)
                c.drawLine(x - s, y + s, x + s, y - s, p)

    def draw_cursor(self, c, t):
        r = self.r
        p = skia.Paint(AntiAlias=True)
        n = 14
        for k in range(n, 0, -1):
            age = k / n
            x, y = self.pf(*self.cursor(t - age * 0.12))
            p.setColor(rgba((255, 217, 140), 0.45 * (1 - age)))
            c.drawCircle(x, y, r * 0.13, p)
        x, y = self.pf(*self.cursor(t))
        p.setColor(rgba((255, 230, 178), 0.95))
        c.drawCircle(x, y, r * 0.22, p)
        self.ring(c, x, y, r * 0.3, r * 0.05, (255, 255, 255), 0.85)

    def text(self, c, s, x, y, f, color, alpha=1.0, align="left"):
        w = f.measureText(s)
        if align == "right":
            x -= w
        elif align == "center":
            x -= w / 2
        c.drawString(s, x, y, f, skia.Paint(AntiAlias=True, Color=rgba(color, alpha)))
        return w

    def draw_hud(self, c, t):
        W, H = self.W, self.H
        i = self.last_event(t)
        e = self.events[i] if i >= 0 else None
        if e and e["combo"] > 0:
            self.text(c, f"{e['combo']}x", H * 0.022, H * 0.975, self.f_combo, (255, 255, 255), 0.86)
        if e:
            # over a recording of the game: below its pause button
            ay = H * 0.135 if self.has_bg else H * 0.055
            self.text(c, f"{e['acc'] * 100:.2f}%", W - H * 0.022, ay, self.f_acc, (255, 255, 255), 0.86, align="right")
        # progress: one thin line along the top edge
        if t > self.first_t:
            frac = clamp01((t - self.first_t) / max(1e-6, self.last_t - self.first_t))
            c.drawRect(skia.Rect(0, 0, W * frac, max(2, H * 0.004)), skia.Paint(Color=rgba((255, 255, 255), 0.35)))

    def draw_timing_bar(self, c, t):
        """Mirrors Overlay::drawTimingBar: each note's hit window scrolls down to the now line as a
        block as tall as the window (300 / 100 / 50 zones, each side its own size); a press leaves a tick."""
        H = self.H
        u = H / 320.0                      # the mod's units (points on a 320-high screen)
        span = 0.16
        half = min(110 * u, 0.34 * H)
        k = half / span
        x, w = 12 * u, 10 * u
        cy = H / 2
        top, bottom = cy - half, cy + half
        c.drawRect(skia.Rect(x - w / 2, top, x + w / 2, bottom), skia.Paint(Color=rgba((0, 0, 0), 0.35)))
        c.drawRect(skia.Rect(x - w / 2, top, x + w / 2, bottom),
                   skia.Paint(AntiAlias=True, Style=skia.Paint.kStroke_Style, StrokeWidth=0.6 * u, Color=rgba((255, 255, 255), 0.22)))

        def zone(y0, y1, a):
            y0, y1 = max(y0, top), min(y1, bottom)
            if y1 > y0:
                c.drawRect(skia.Rect(x - w / 2 + u, y0, x + w / 2 - u, y1), skia.Paint(Color=rgba((255, 255, 255), a)))

        def line(y, x0, x1, width, a):
            if top <= y <= bottom:
                c.drawRect(skia.Rect(x0, y - width / 2, x1, y + width / 2), skia.Paint(AntiAlias=True, Color=rgba((255, 255, 255), a)))

        # the next note gets its full 300 / 100 / 50 zones, later ones a faint 300 zone, pressed ones
        # only their middle and the tick (in bot spam the windows overlap a lot)
        lo = bisect.bisect_left(self.starts, t - span - 1.0)
        hi = bisect.bisect_right(self.starts, t + span + 1.0)

        def pressed(i):
            h = self.head.get(i) or self.final.get(i)
            return h is not None and t >= h["t"]

        nxt = next((i for i in range(lo, hi) if not pressed(i)), None)

        def draw(i):
            o = self.objs[i]
            p = pressed(i)
            cc = cy - (o["t"] - t) * k     # screen y grows down: due later = higher up
            late = lambda key: o.get(key + "l") or o[key]
            if cc + o["w50"] * k < top or cc - late("w50") * k > bottom:
                return
            if i == nxt:
                for key, alpha in (("w50", 0.18), ("w100", 0.34), ("w300", 0.6)):
                    zone(cc - late(key) * k, cc + o[key] * k, alpha)
            elif not p:
                zone(cc - late("w300") * k, cc + o["w300"] * k, 0.14)
            line(cc, x - w / 2 + u, x + w / 2 - u, 0.35 * u, 0.35 if p else 0.9)
            hit = self.hit_at.get(i)
            if hit and t >= hit[0]:
                line(cc - hit[1] * k, x - w / 2 - 2.5 * u, x + w / 2 + 2.5 * u, 0.7 * u, 0.95)

        for i in range(lo, hi):
            if i != nxt:
                draw(i)
        if nxt is not None:
            draw(nxt)
        line(cy, x - w / 2 - 4 * u, x + w / 2 + 4 * u, 0.8 * u, 0.95)

        if nxt is not None:
            o = self.objs[nxt]
            ef, lf = o.get("ef", -1), o.get("lf", -1)
            if ef >= 0 and lf >= 0:
                text = "1f" if ef == 0 and lf == 0 else f"\u00b1{ef}f" if ef == lf else f"\u2212{ef} +{lf}f"
            elif o.get("fw", 0) > 0:
                text = f"~{round(o['fw'] * 240.0 / o.get('wfps', 240.0))}f"
            else:
                text = ""
            if text:
                cc = min(max(cy - (o["t"] - t) * k, top + 4 * u), bottom - 4 * u)
                self.text(c, text, x + w / 2 + 5 * u, cc + self.H * 0.009, self.f_small, (255, 255, 255), 0.85)

    def draw_results(self, c, t):
        start = self.last_t + 0.6
        if t < start:
            return
        p = clamp01((t - start) / 0.35)
        W, H = self.W, self.H
        c.drawRect(skia.Rect(0, 0, W, H), skia.Paint(Color=rgba(BG, 0.6 * p)))
        st = self.final_stats
        rank = st["rank"]
        col = RANK_COLORS.get(rank, (255, 90, 90))
        s = 1.0 + 0.35 * (1 - p)
        cs = c.save()
        c.translate(W / 2, H * 0.5)
        c.scale(s, s)
        self.text(c, rank, 0, 0, self.f_rank, col, p, align="center")
        c.restoreToCount(cs)
        self.text(c, f"{st['acc'] * 100:.2f}%   {st['maxCombo']}x", W / 2, H * 0.63, self.f_res, (255, 255, 255), 0.9 * p, align="center")


# -------------------------------------------------------------------- audio

def decode_audio(path, rate=48000):
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-f", "f32le", "-ac", "2", "-ar", str(rate), "-"],
                         check=True, stdout=subprocess.PIPE).stdout
    return np.frombuffer(raw, dtype=np.float32).reshape(-1, 2).copy()


def hitsound(rate, kind="normal"):
    n = int(rate * 0.09)
    t = np.arange(n) / rate
    rng = np.random.default_rng(1)
    if kind == "normal":
        s = 0.55 * np.sin(2 * np.pi * 1650 * t) * np.exp(-t / 0.012)
        s += 0.35 * np.sin(2 * np.pi * 220 * t) * np.exp(-t / 0.03)
        noise = rng.standard_normal(n)
        noise = np.diff(noise, prepend=0)  # crude high-pass
        s += 0.25 * noise * np.exp(-t / 0.008)
    else:  # slider end / tick
        s = 0.4 * np.sin(2 * np.pi * 2400 * t) * np.exp(-t / 0.006)
    return (s / np.max(np.abs(s))).astype(np.float32)


def build_audio(scene, song_path, out_wav, lead, rate=48000):
    song = decode_audio(song_path, rate)
    end = scene.end_time
    song = song[: int(end * rate)]
    fade = int(1.5 * rate)
    if len(song) > fade:
        song[-fade:] *= np.linspace(1, 0, fade, dtype=np.float32)[:, None]
    total = int((lead + end) * rate) + 1
    mix = np.zeros((total, 2), dtype=np.float32)
    off = int(lead * rate)
    mix[off: off + len(song)] += song * 0.85
    hn = hitsound(rate, "normal") * 0.33
    ht = hitsound(rate, "tick") * 0.18
    for e in scene.events:
        if e["j"] == 4:
            continue
        o = scene.objs[e["obj"]]
        if (o["slider"] or o.get("hold")) and not e["head"]:
            s, tt = ht, e["t"]
        else:
            s, tt = hn, e["t"]
        i = int((lead + tt) * rate)
        j = min(total, i + len(s))
        if 0 <= i < total:
            mix[i:j] += s[: j - i, None]
    peak = np.max(np.abs(mix))
    if peak > 0.98:
        mix *= 0.98 / peak
    pcm = (mix * 32767).astype(np.int16)
    import wave
    with wave.open(out_wav, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm.tobytes())


# -------------------------------------------------------------------- video

class Background:
    """Frames of a recording, in order: frame(i) for i = 0, 1, 2 ... (held at both ends)."""

    def __init__(self, path, W, H, fps):
        self.W, self.H = W, H
        self.proc = subprocess.Popen(["ffmpeg", "-v", "error", "-i", path, "-vf", f"scale={W}:{H}:flags=lanczos,fps={fps}",
                                      "-f", "rawvideo", "-pix_fmt", "bgra", "-"], stdout=subprocess.PIPE,
                                     stderr=subprocess.DEVNULL)   # stopped early on purpose: no broken-pipe noise
        self.index = -1
        self.image = None

    def frame(self, i):
        i = max(0, i)
        while self.index < i:
            raw = self.proc.stdout.read(self.W * self.H * 4) if self.proc else b""
            if len(raw) < self.W * self.H * 4:
                if self.proc:
                    self.proc.stdout.close()
                    self.proc.wait()
                    self.proc = None
                break   # ended: keep the last one
            arr = np.frombuffer(raw, dtype=np.uint8).reshape(self.H, self.W, 4)
            self.image = skia.Image.fromarray(arr, colorType=skia.kBGRA_8888_ColorType)
            self.index += 1
        return self.image

    def close(self):
        if self.proc:
            self.proc.kill()
            self.proc = None


def render_chunk(args, data, f0, f1, out_path):
    scene = Scene(data, args)
    W, H = args.size
    bg = Background(args.background, W, H, args.fps) if args.background else None
    lead_frames = int(round(args.lead * args.fps))
    cmd = ["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "bgra", "-s", f"{W}x{H}", "-r", str(args.fps),
           "-i", "-", "-c:v", "libx264", "-preset", "medium", "-crf", str(args.crf), "-pix_fmt", "yuv420p", out_path]
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE)
    surface = skia.Surface(W, H)
    for f in range(f0, f1):
        canvas = surface.getCanvas()
        scene.draw(canvas, f / args.fps, bg.frame(f - lead_frames) if bg else None)
        proc.stdin.write(surface.makeImageSnapshot().tobytes())
    proc.stdin.close()
    proc.wait()
    if bg:
        bg.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("preview")
    ap.add_argument("song")
    ap.add_argument("out")
    ap.add_argument("--lead", type=float, default=1.5)
    ap.add_argument("--size", default="1920x1080")
    ap.add_argument("--fps", type=int, default=60)
    ap.add_argument("--crf", type=int, default=20)
    ap.add_argument("--workers", type=int, default=4)
    ap.add_argument("--frames", default="", help="debug: render only these frame indices as PNGs (comma list)")
    ap.add_argument("--background", default="", help="a recording of the level to draw the overlay on")
    ap.add_argument("--dim", type=float, default=0.35, help="how much the background is darkened (the mod's default)")
    ap.add_argument("--caption", default="", help="shown at the start; | starts a new line")
    ap.add_argument("--no-timing-bar", action="store_true", help="leave out the timing bar on the left")
    args = ap.parse_args()
    args.size = tuple(int(v) for v in args.size.split("x"))
    with open(args.preview) as f:
        data = json.load(f)

    tmp = tempfile.mkdtemp(prefix="mc_render_", dir=os.path.dirname(os.path.abspath(args.out)))
    wav = os.path.join(tmp, "audio.wav")
    probe = Scene(data, args)
    build_audio(probe, args.song, wav, args.lead)

    if args.frames:
        scene = probe
        W, H = args.size
        surface = skia.Surface(W, H)
        bg = Background(args.background, W, H, args.fps) if args.background else None
        lead_frames = int(round(args.lead * args.fps))
        for fi in sorted(int(v) for v in args.frames.split(",")):
            canvas = surface.getCanvas()
            scene.draw(canvas, fi / args.fps, bg.frame(fi - lead_frames) if bg else None)
            surface.makeImageSnapshot().save(os.path.join(os.path.dirname(os.path.abspath(args.out)), f"frame_{fi:05d}.png"))
        return

    total = int((args.lead + probe.end_time) * args.fps)
    n = max(1, args.workers)
    bounds = [total * k // n for k in range(n + 1)]
    procs, parts = [], []
    for k in range(n):
        part = os.path.join(tmp, f"part{k}.mp4")
        parts.append(part)
        p = Process(target=render_chunk, args=(args, data, bounds[k], bounds[k + 1], part))
        p.start()
        procs.append(p)
    for p in procs:
        p.join()
        if p.exitcode != 0:
            sys.exit("render worker failed")
    lst = os.path.join(tmp, "parts.txt")
    with open(lst, "w") as f:
        for part in parts:
            f.write(f"file '{part}'\n")
    silent = os.path.join(tmp, "video.mp4")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "concat", "-safe", "0", "-i", lst, "-c", "copy", silent], check=True)
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", silent, "-i", wav, "-c:v", "copy", "-c:a", "aac", "-b:a", "192k",
                    "-shortest", "-movflags", "+faststart", args.out], check=True)
    print(f"wrote {args.out} ({total} frames)")


if __name__ == "__main__":
    main()
