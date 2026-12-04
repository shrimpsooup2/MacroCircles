#include "Physics.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace lg {

int Level::add(Obj o) {
    int idx = static_cast<int>(objs.size());
    objs.push_back(o);
    m_removed.push_back(false);
    Rect r = hitbox(o);
    int c0 = std::max(0, column(std::min(r.x0, o.x - 15)));
    int c1 = std::max(0, column(std::max(r.x1, o.x + 15)));
    if (static_cast<size_t>(c1) >= m_cols.size()) m_cols.resize(static_cast<size_t>(c1) + 64);
    for (int c = c0; c <= c1; ++c) m_cols[static_cast<size_t>(c)].push_back(idx);
    return idx;
}

void Level::remove(int index) {
    m_removed[static_cast<size_t>(index)] = true;
}

bool isSolid(Kind k) { return k == Kind::Block; }
bool isHazard(Kind k) { return k == Kind::Spike || k == Kind::SpikeDown; }

Rect hitbox(Obj const& o) {
    switch (o.kind) {
        case Kind::Block: return {o.x - 15, o.y - 15, o.x + 15, o.y + 15};
        case Kind::Spike:
        case Kind::SpikeDown: return {o.x - 3, o.y - 6, o.x + 3, o.y + 6};
        case Kind::Orb: return {o.x - 18, o.y - 18, o.x + 18, o.y + 18};
        case Kind::PortalCube:
        case Kind::PortalShip:
        case Kind::PortalWave: return {o.x - 10, o.y - 45, o.x + 10, o.y + 45};
        default: return {o.x - 15, o.y - 15, o.x + 15, o.y + 15};
    }
}

namespace {

struct Size { double hw, hh, inner; };

Size sizeFor(Mode m) {
    switch (m) {
        case Mode::Cube: return {15, 15, 4.5};
        case Mode::Ship: return {15, 10, 4.5};
        case Mode::Wave: return {5, 5, 4.9};
    }
    return {15, 15, 4.5};
}

bool isPortal(Kind k) { return k == Kind::PortalCube || k == Kind::PortalShip || k == Kind::PortalWave; }

} // namespace

void step(PState& s, bool held, Level const& level) {
    if (s.dead) return;
    bool pressed = held && !s.held;
    s.held = held;
    if (pressed) s.consumed = false;

    double nx = s.x + VX * DT;

    // portals crossed this tick
    level.query(s.x, nx, [&](int idx, Obj const& o) {
        if (!isPortal(o.kind) || idx == s.lastPortal) return;
        if (!(o.x > s.x && o.x <= nx)) return;
        s.lastPortal = idx;
        Mode next = o.kind == Kind::PortalShip ? Mode::Ship : o.kind == Kind::PortalWave ? Mode::Wave : Mode::Cube;
        if (next == s.mode) return;
        if (next == Mode::Cube) s.vy *= 0.5;
        if (next == Mode::Ship) s.vy *= 0.5;
        s.mode = next;
        s.grounded = false;
    });

    Size sz = sizeFor(s.mode);

    switch (s.mode) {
        case Mode::Cube: {
            if (held && !s.consumed && !s.grounded) {
                Rect pb{s.x - sz.hw, s.y - sz.hh, s.x + sz.hw, s.y + sz.hh};
                bool hit = false;
                level.query(s.x - 40, s.x + 40, [&](int idx, Obj const& o) {
                    if (hit || o.kind != Kind::Orb) return;
                    if (std::find(s.usedOrbs.begin(), s.usedOrbs.end(), idx) != s.usedOrbs.end()) return;
                    if (!pb.overlaps(hitbox(o))) return;
                    s.usedOrbs.push_back(idx);
                    s.vy = ORB_V;
                    s.consumed = true;
                    hit = true;
                });
            }
            if (s.grounded && held) {
                s.vy = JUMP_V;
                s.grounded = false;
                s.consumed = true;
            }
            if (!s.grounded) s.vy = std::max(s.vy - GRAVITY * DT, -MAX_FALL);
            break;
        }
        case Mode::Ship: {
            s.vy += (held ? SHIP_UP : -SHIP_DOWN) * DT;
            s.vy = std::clamp(s.vy, -SHIP_VMAX, SHIP_VMAX);
            break;
        }
        case Mode::Wave: {
            s.vy = held ? VX : -VX;
            break;
        }
    }

    double ny = s.y + s.vy * DT;

    // vertical resolution against the surfaces we were above / below last tick
    double const eps = s.mode == Mode::Cube ? 4.0 : 1.0;
    double floorTop = 0.0;
    double ceilBottom = s.mode == Mode::Cube ? std::numeric_limits<double>::infinity() : CEILING;
    double prevBottom = s.y - sz.hh, prevTop = s.y + sz.hh;
    level.query(nx - sz.hw - 30, nx + sz.hw + 30, [&](int, Obj const& o) {
        if (!isSolid(o.kind)) return;
        Rect r = hitbox(o);
        if (!(r.x0 < nx + sz.hw && r.x1 > nx - sz.hw)) return;
        if (r.y1 <= prevBottom + eps) floorTop = std::max(floorTop, r.y1);
        else if (r.y0 >= prevTop - eps) ceilBottom = std::min(ceilBottom, r.y0);
    });
    s.grounded = false;
    if (ny - sz.hh <= floorTop && s.vy <= 0) {
        ny = floorTop + sz.hh;
        s.vy = 0;
        s.grounded = true;
    }
    if (ny + sz.hh >= ceilBottom && s.vy >= 0) {
        if (s.mode == Mode::Cube) {
            s.dead = true;  // head hit
        } else {
            ny = ceilBottom - sz.hh;
            s.vy = 0;
            s.grounded = true;  // sliding along a ceiling
        }
    }
    s.x = nx;
    s.y = ny;

    // deaths: solids with the inner box, hazards with the outer box
    Rect inner{s.x - sz.inner, s.y - sz.inner, s.x + sz.inner, s.y + sz.inner};
    Rect outer{s.x - sz.hw + 0.01, s.y - sz.hh + 0.01, s.x + sz.hw - 0.01, s.y + sz.hh - 0.01};
    level.query(s.x - 45, s.x + 45, [&](int, Obj const& o) {
        if (s.dead) return;
        Rect r = hitbox(o);
        if (isSolid(o.kind) && inner.overlaps(r)) s.dead = true;
        else if (isHazard(o.kind) && outer.overlaps(r)) s.dead = true;
    });

    // visual rotation (degrees, clockwise positive)
    switch (s.mode) {
        case Mode::Cube:
            if (!s.grounded) {
                s.rot += 425.0 * DT;
            } else {
                double target = std::round(s.rot / 90.0) * 90.0;
                double d = target - s.rot;
                s.rot += std::clamp(d, -900.0 * DT, 900.0 * DT);
            }
            break;
        case Mode::Ship: s.rot = -std::atan2(s.vy, VX) * 180.0 / 3.14159265358979; break;
        case Mode::Wave: s.rot = s.vy > 0 ? -45.0 : s.vy < 0 ? 45.0 : 0.0; break;
    }
    ++s.frame;
}

bool heldAt(std::vector<Input> const& inputs, int64_t frame) {
    auto it = std::upper_bound(inputs.begin(), inputs.end(), frame, [](int64_t f, Input const& in) { return f < in.frame; });
    if (it == inputs.begin()) return false;
    return std::prev(it)->down;
}

bool simulate(PState& s, std::vector<Input> const& inputs, int64_t endFrame, Level const& level, std::vector<PState>* trace) {
    auto it = std::upper_bound(inputs.begin(), inputs.end(), s.frame, [](int64_t f, Input const& in) { return f < in.frame; });
    bool held = it == inputs.begin() ? false : std::prev(it)->down;
    while (s.frame < endFrame) {
        while (it != inputs.end() && it->frame <= s.frame) {
            held = it->down;
            ++it;
        }
        if (trace) trace->push_back(s);
        step(s, held, level);
        if (s.dead) return false;
    }
    return true;
}

} // namespace lg
