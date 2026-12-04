#pragma once

// Small GD-like physics model used by the example level generator.
// It is NOT Geometry Dash: constants are the commonly quoted 2.2 cube values
// (1x speed 311.58 u/s, jump 11.18 u/tick@60, gravity 0.958 u/tick^2@60) and
// ship/wave are approximations. It is only used to build a level and a macro that
// agree with each other, measure frame windows, and drive the preview renderer.

#include <cstdint>
#include <vector>

namespace lg {

constexpr double TPS = 240.0;
constexpr double DT = 1.0 / TPS;
constexpr double VX = 311.58;          // 1x speed, units per second
constexpr double JUMP_V = 670.8;       // cube jump
constexpr double GRAVITY = 3449.5;     // cube gravity
constexpr double MAX_FALL = 810.0;
constexpr double ORB_V = 670.8;        // yellow orb
constexpr double SHIP_UP = 1350.0;
constexpr double SHIP_DOWN = 1250.0;
constexpr double SHIP_VMAX = 400.0;
constexpr double CEILING = 330.0;      // top of the play area for ship / wave

enum class Mode : uint8_t { Cube, Ship, Wave };

enum class Kind : uint8_t {
    Block,
    Spike,        // ground spike, hitbox 6x12 around its centre
    SpikeDown,    // ceiling spike
    Orb,          // yellow orb
    PortalCube,
    PortalShip,
    PortalWave,
    Deco,         // non-colliding decoration block
};

struct Obj {
    Kind kind = Kind::Block;
    double x = 0, y = 0;   // centre, GD units
    int section = 0;
};

struct Rect {
    double x0, y0, x1, y1;
    bool overlaps(Rect const& o) const { return x0 < o.x1 && o.x0 < x1 && y0 < o.y1 && o.y0 < y1; }
};

class Level {
public:
    std::vector<Obj> objs;

    int add(Obj o);
    void remove(int index);          // marks removed (keeps indices stable)
    bool alive(int index) const { return !m_removed[static_cast<size_t>(index)]; }
    template <class F> void query(double x0, double x1, F&& f) const {
        int c0 = column(x0) - 1, c1 = column(x1) + 1;
        for (int c = c0; c <= c1; ++c) {
            if (c < 0 || c >= static_cast<int>(m_cols.size())) continue;
            for (int idx : m_cols[static_cast<size_t>(c)]) {
                if (!m_removed[static_cast<size_t>(idx)]) f(idx, objs[static_cast<size_t>(idx)]);
            }
        }
    }
    static int column(double x) { return static_cast<int>(x >= 0 ? x / 30.0 : -1); }

private:
    std::vector<std::vector<int>> m_cols;
    std::vector<bool> m_removed;
};

Rect hitbox(Obj const& o);   // solid / hazard box of an object
bool isSolid(Kind k);
bool isHazard(Kind k);

struct PState {
    int64_t frame = 0;
    double x = 0, y = 15, vy = 0;
    double rot = 0;
    Mode mode = Mode::Cube;
    bool grounded = true;
    bool held = false;
    bool consumed = true;     // the current press already did something
    bool dead = false;
    int lastPortal = -1;
    std::vector<int> usedOrbs;
};

/// Advance one tick with the button state `held`.
void step(PState& s, bool held, Level const& level);

struct Input {
    int64_t frame;
    bool down;
};

/// Button state at `frame` given a sorted input list.
bool heldAt(std::vector<Input> const& inputs, int64_t frame);

/// Run from `start` until `endFrame` (exclusive). Records every state if `trace` is set.
/// Returns false if the player died (state left at the death frame).
bool simulate(PState& s, std::vector<Input> const& inputs, int64_t endFrame, Level const& level, std::vector<PState>* trace = nullptr);

} // namespace lg
