#include "InputMap.hpp"

#include <algorithm>
#include <cmath>

namespace mc {

namespace {
constexpr double kPi = 3.14159265358979323846;

struct Rot {
    double c, s;
    explicit Rot(double degrees) : c(std::cos(degrees * kPi / 180.0)), s(std::sin(degrees * kPi / 180.0)) {}
};
} // namespace

Vec2 ScreenLayout::toPlayfield(double sx, double sy) const {
    return {static_cast<float>((sx - fieldX) / fieldW * 512.0), static_cast<float>((sy - fieldY) / fieldH * 384.0)};
}

Vec2 ScreenLayout::toScreen(Vec2 p) const {
    return {static_cast<float>(fieldX + p.x / 512.0 * fieldW), static_cast<float>(fieldY + p.y / 384.0 * fieldH)};
}

ScreenLayout ScreenLayout::forScreen(double w, double h) {
    ScreenLayout l;
    l.screenW = w;
    l.screenH = h;
    double scale = std::min(w / 512.0, h * 0.8 / 384.0);
    l.fieldW = 512.0 * scale;
    l.fieldH = 384.0 * scale;
    l.fieldX = (w - l.fieldW) / 2.0;
    l.fieldY = (h - l.fieldH) / 2.0 + h * 0.02;
    return l;
}

TabletArea sanitizeArea(TabletArea a, double targetAspect) {
    a.tabletWidth = std::max(1.0, a.tabletWidth);
    a.tabletHeight = std::max(1.0, a.tabletHeight);
    a.width = std::clamp(a.width, 1.0, a.tabletWidth);
    a.height = std::clamp(a.height, 1.0, a.tabletHeight);
    if (a.lockAspect && targetAspect > 0) {
        // keep the width, fit the height; shrink both if that overflows the tablet
        a.height = a.width / targetAspect;
        if (a.height > a.tabletHeight) {
            a.height = a.tabletHeight;
            a.width = a.height * targetAspect;
        }
    }
    a.rotation = std::fmod(a.rotation, 360.0);
    if (a.rotation < 0) a.rotation += 360.0;
    // the rotated area's bounding box must stay on the tablet
    Rot r(a.rotation);
    double bw = std::abs(a.width * r.c) + std::abs(a.height * r.s);
    double bh = std::abs(a.width * r.s) + std::abs(a.height * r.c);
    double fit = std::min({1.0, a.tabletWidth / bw, a.tabletHeight / bh});
    if (fit < 1.0) {
        a.width *= fit;
        a.height *= fit;
        bw *= fit;
        bh *= fit;
    }
    a.centerX = std::clamp(a.centerX, bw / 2, a.tabletWidth - bw / 2);
    a.centerY = std::clamp(a.centerY, bh / 2, a.tabletHeight - bh / 2);
    return a;
}

namespace {

void targetRect(InputMapSettings const& s, ScreenLayout const& l, double& x, double& y, double& w, double& h) {
    if (s.target == MapTarget::Playfield) {
        x = l.fieldX; y = l.fieldY; w = l.fieldW; h = l.fieldH;
    } else {
        x = 0; y = 0; w = l.screenW; h = l.screenH;
    }
}

} // namespace

Vec2 mapAbsolute(double nx, double ny, InputMapSettings const& s, ScreenLayout const& layout) {
    double tx, ty, tw, th;
    targetRect(s, layout, tx, ty, tw, th);
    TabletArea a = sanitizeArea(s.area, tw / th);

    // pen position on the tablet, mm, relative to the area centre
    double px = nx * a.tabletWidth - a.centerX;
    double py = ny * a.tabletHeight - a.centerY;
    // undo the area's rotation
    Rot r(-a.rotation);
    double ux = px * r.c - py * r.s;
    double uy = px * r.s + py * r.c;
    double u = ux / a.width + 0.5;
    double v = uy / a.height + 0.5;
    if (a.clampToArea) {
        u = std::clamp(u, 0.0, 1.0);
        v = std::clamp(v, 0.0, 1.0);
    }
    return layout.toPlayfield(tx + u * tw, ty + v * th);
}

Vec2 playfieldToTablet(Vec2 p, InputMapSettings const& s, ScreenLayout const& layout) {
    double tx, ty, tw, th;
    targetRect(s, layout, tx, ty, tw, th);
    TabletArea a = sanitizeArea(s.area, tw / th);
    Vec2 sp = layout.toScreen(p);
    double u = (sp.x - tx) / tw - 0.5;
    double v = (sp.y - ty) / th - 0.5;
    double ux = u * a.width, uy = v * a.height;
    Rot r(a.rotation);
    return {static_cast<float>(ux * r.c - uy * r.s + a.centerX), static_cast<float>(ux * r.s + uy * r.c + a.centerY)};
}

Vec2 mapRelative(Vec2 cursor, double dxPixels, double dyPixels, InputMapSettings const& s, ScreenLayout const& layout) {
    double k = s.mouseSensitivity;
    Vec2 out{static_cast<float>(cursor.x + dxPixels * k / layout.fieldW * 512.0),
             static_cast<float>(cursor.y + dyPixels * k / layout.fieldH * 384.0)};
    // allow the cursor to leave the playfield up to the screen edges, like osu!
    Vec2 lo = layout.toPlayfield(0, 0), hi = layout.toPlayfield(layout.screenW, layout.screenH);
    out.x = std::clamp(out.x, lo.x, hi.x);
    out.y = std::clamp(out.y, lo.y, hi.y);
    return out;
}

} // namespace mc
