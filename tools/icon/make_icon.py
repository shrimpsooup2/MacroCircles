#!/usr/bin/env python3
"""Draw the Macro Circles logo: a hit circle whose hold ring is filling, with a tilted cube
inside it (the level being played underneath), and an approach ring.

usage: make_icon.py out.png [--size 336]
"""

import argparse
import math

import skia

PINK = (255, 107, 158)
BLUE = (97, 199, 255)


def color(c, a=1.0):
    return skia.Color(int(c[0]), int(c[1]), int(c[2]), int(255 * a))


def draw(canvas, S):
    cx = cy = S / 2

    # rounded dark tile
    tile = skia.RRect.MakeRectXY(skia.Rect(0, 0, S, S), S * 0.22, S * 0.22)
    bg = skia.Paint(AntiAlias=True, Shader=skia.GradientShader.MakeLinear(
        [skia.Point(0, 0), skia.Point(0, S)], [skia.Color(34, 30, 52), skia.Color(16, 14, 24)]))
    canvas.drawRRect(tile, bg)
    canvas.save()
    canvas.clipRRect(tile, doAntiAlias=True)

    # soft glow behind the circle
    glow = skia.Paint(AntiAlias=True, Shader=skia.GradientShader.MakeRadial(
        skia.Point(cx, cy), S * 0.48, [color(PINK, 0.30), color(PINK, 0.0)], [0.0, 1.0]))
    canvas.drawRect(skia.Rect(0, 0, S, S), glow)

    # approach ring
    ring = skia.Paint(AntiAlias=True, Style=skia.Paint.kStroke_Style, StrokeWidth=S * 0.018, Color=color(BLUE, 0.55))
    canvas.drawCircle(cx, cy, S * 0.445, ring)

    # hold ring: track, then the filled part from 12 o'clock clockwise
    R = S * 0.335
    track = skia.Paint(AntiAlias=True, Style=skia.Paint.kStroke_Style, StrokeWidth=S * 0.05, Color=color((255, 255, 255), 0.16))
    canvas.drawCircle(cx, cy, R, track)
    sweep = 250.0
    lead = 14.0  # start the gradient a little early so the round start cap is pink too
    fill = skia.Paint(AntiAlias=True, Style=skia.Paint.kStroke_Style, StrokeWidth=S * 0.075, StrokeCap=skia.Paint.kRound_Cap)
    m = skia.Matrix()
    m.setRotate(-90 - lead, cx, cy)
    span = (sweep + 2 * lead) / 360
    fill.setShader(skia.GradientShader.MakeSweep(
        cx, cy, [color(PINK), color(PINK), color((255, 196, 218)), color((255, 255, 255))],
        [0.0, lead / 360, span * 0.65, span], localMatrix=m))
    canvas.drawArc(skia.Rect(cx - R, cy - R, cx + R, cy + R), -90, sweep, False, fill)
    # the front of the fill glows
    a = math.radians(-90 + sweep)
    fx, fy = cx + R * math.cos(a), cy + R * math.sin(a)
    canvas.drawCircle(fx, fy, S * 0.07, skia.Paint(AntiAlias=True, Shader=skia.GradientShader.MakeRadial(
        skia.Point(fx, fy), S * 0.07, [color((255, 255, 255), 0.55), color((255, 255, 255), 0.0)], [0.0, 1.0])))

    # hit circle: flat pink, white edge
    r = S * 0.23
    shadow = skia.Paint(AntiAlias=True, Color=skia.Color(0, 0, 0, 90),
                        MaskFilter=skia.MaskFilter.MakeBlur(skia.kNormal_BlurStyle, S * 0.02))
    canvas.drawCircle(cx, cy + S * 0.012, r, shadow)
    canvas.drawCircle(cx, cy, r, skia.Paint(AntiAlias=True, Color=color(PINK)))
    canvas.drawCircle(cx, cy, r, skia.Paint(AntiAlias=True, Style=skia.Paint.kStroke_Style, StrokeWidth=S * 0.034, Color=color((255, 255, 255))))

    # the cube inside, tilted like it is mid-jump
    side = S * 0.17
    canvas.save()
    canvas.translate(cx, cy)
    canvas.rotate(-18)
    body = skia.RRect.MakeRectXY(skia.Rect(-side / 2, -side / 2, side / 2, side / 2), side * 0.12, side * 0.12)
    canvas.drawRRect(body, skia.Paint(AntiAlias=True, Color=skia.Color(0, 0, 0, 80),
                                      MaskFilter=skia.MaskFilter.MakeBlur(skia.kNormal_BlurStyle, S * 0.012)))
    canvas.drawRRect(body, skia.Paint(AntiAlias=True, Color=color((255, 255, 255))))
    inner = side * 0.5
    canvas.drawRRect(skia.RRect.MakeRectXY(skia.Rect(-inner / 2, -inner / 2, inner / 2, inner / 2), inner * 0.14, inner * 0.14),
                     skia.Paint(AntiAlias=True, Color=color(PINK)))
    dot = inner * 0.36
    canvas.drawRRect(skia.RRect.MakeRectXY(skia.Rect(-dot / 2, -dot / 2, dot / 2, dot / 2), dot * 0.2, dot * 0.2),
                     skia.Paint(AntiAlias=True, Color=color((255, 255, 255))))
    canvas.restore()

    canvas.restore()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--size", type=int, default=336)
    args = ap.parse_args()
    big = args.size * 4
    surface = skia.Surface(big, big)
    c = surface.getCanvas()
    c.clear(skia.Color(0, 0, 0, 0))
    draw(c, big)
    img = surface.makeImageSnapshot()
    small = skia.Surface(args.size, args.size)
    sc = small.getCanvas()
    sc.clear(skia.Color(0, 0, 0, 0))
    sc.drawImageRect(img, skia.Rect(0, 0, args.size, args.size), skia.SamplingOptions(skia.CubicResampler.Mitchell()))
    small.makeImageSnapshot().save(args.out, skia.kPNG)


if __name__ == "__main__":
    main()
