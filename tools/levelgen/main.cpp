// Example content generator for Macro Circles.
//
//   song (mono f32 PCM) --> GD-style level + bot macro (.gdr2) + frame windows (.fwc)
//                       --> the osu! map the mod builds from them (same core code)
//                       --> a simulated osu! play, all dumped as JSON for the preview renderer.
//
// The level is generated *from* the macro timing: clicks are put on strong song onsets that
// sit on the beat grid, and obstacles are then placed so those exact clicks survive in the
// physics model (tools/levelgen/Physics.*). Frame windows are measured like Frame Window
// Counter does: shift each input by +-N ticks and re-simulate.
//
// usage: levelgen <song.f32> <out-dir> [--rate 44100] [--title T] [--artist A] [--seed N]

#include "Physics.hpp"

#include "core/Beatmap.hpp"
#include "core/FrameWindows.hpp"
#include "core/Judge.hpp"
#include "core/Macro.hpp"
#include "core/SongAnalysis.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

using namespace lg;

namespace {

// ------------------------------------------------------------------ utils

struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {}
    uint64_t next() {
        uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    double uniform() { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }
    double normal() {
        double u1 = std::max(1e-12, uniform()), u2 = uniform();
        return std::sqrt(-2.0 * std::log(u1)) * std::cos(2 * 3.14159265358979 * u2);
    }
    int pick(std::vector<double> const& w) {
        double sum = 0;
        for (double v : w) sum += std::max(0.0, v);
        double r = uniform() * sum;
        for (size_t i = 0; i < w.size(); ++i) {
            r -= std::max(0.0, w[i]);
            if (r <= 0 && w[i] > 0) return static_cast<int>(i);
        }
        return static_cast<int>(w.size()) - 1;
    }
};

int64_t frameOf(double t) { return static_cast<int64_t>(std::llround(t * TPS)); }
double timeOf(int64_t f) { return static_cast<double>(f) / TPS; }
double snap(double v, double g) { return std::round(v / g) * g; }

char const* modeName(Mode m) {
    switch (m) {
        case Mode::Cube: return "cube";
        case Mode::Ship: return "ship";
        case Mode::Wave: return "wave";
    }
    return "?";
}

char const* kindName(Kind k) {
    switch (k) {
        case Kind::Block: return "block";
        case Kind::Spike: return "spike";
        case Kind::SpikeDown: return "spike_down";
        case Kind::Orb: return "orb";
        case Kind::PortalCube: return "portal_cube";
        case Kind::PortalShip: return "portal_ship";
        case Kind::PortalWave: return "portal_wave";
        case Kind::Deco: return "deco";
    }
    return "?";
}

struct Section {
    double t0 = 0, t1 = 0;
    Mode mode = Mode::Cube;
    int density = 1;
    double intensity = 0;
};

// ------------------------------------------------------------------ generator

class Generator {
public:
    Generator(mc::SongAnalysis const& song, uint64_t seed) : m_song(song), m_rng(seed) {}

    Level level;
    std::vector<Input> inputs;
    std::vector<Section> sections;
    double endTime = 0;
    std::vector<std::string> log;

    void plan();
    void build();
    /// Rebuild a level around an existing macro (inputs already at TPS, sorted).
    void planFromInputs(std::vector<Input> const& given, double endT);
    void fitToInputs(std::vector<Input> const& given);

private:
    mc::SongAnalysis const& m_song;
    Rng m_rng;
    PState m_cur;             // committed simulation state
    double m_lastClick = -10;

    double strengthAt(double t) const { return m_song.onsetStrengthNear(t, 0.04); }
    void advanceTo(int64_t frame);
    void addTap(int64_t frame, int64_t len = 4);
    void removeInputsFrom(size_t count) { inputs.resize(count); }
    void sortInputs() {
        std::stable_sort(inputs.begin(), inputs.end(), [](Input const& a, Input const& b) { return a.frame < b.frame; });
    }
    bool trial(int64_t endFrame) const {
        PState s = m_cur;
        return simulate(s, inputs, endFrame, level);
    }
    std::vector<PState> traceFrom(PState s, int64_t endFrame) const {
        std::vector<PState> tr;
        simulate(s, inputs, endFrame, level, &tr);
        tr.push_back(s);
        return tr;
    }

    std::vector<double> gridTimes(double t0, double t1, double division) const;
    void genCube(Section const& sec, Section const* next);
    void genFlight(Section const& sec);
    void buildCorridor(Mode mode, int64_t fEnd);
    void decorateCube(int64_t fStart, int64_t fEnd);
    int placePortal(Mode mode, double x);
};

void Generator::advanceTo(int64_t frame) {
    if (frame <= m_cur.frame) return;
    if (!simulate(m_cur, inputs, frame, level)) {
        log.push_back("warning: committed path died at frame " + std::to_string(m_cur.frame));
        m_cur.dead = false;
    }
}

void Generator::addTap(int64_t frame, int64_t len) {
    inputs.push_back({frame, true});
    inputs.push_back({frame + len, false});
    sortInputs();
}

std::vector<double> Generator::gridTimes(double t0, double t1, double division) const {
    std::vector<double> out;
    double step = m_song.beatLength() / division;
    double k0 = std::ceil((t0 - m_song.beatOffset) / step);
    for (double k = k0;; k += 1) {
        double t = m_song.beatOffset + k * step;
        if (t > t1) break;
        if (t >= t0) out.push_back(t);
    }
    return out;
}

void Generator::plan() {
    double beat = m_song.beatLength();
    double firstDown = m_song.beatOffset + m_song.downbeatIndex * beat;
    while (firstDown - 4 * beat > 0.5) firstDown -= 4 * beat;
    double blockLen = 16 * beat;  // 4 bars
    endTime = m_song.duration - 0.6;

    std::vector<Section> blocks;
    double t = 0;
    double edge = firstDown + blockLen;
    while (t < endTime - 0.5) {
        double t1 = std::min(edge, endTime);
        if (endTime - t1 < blockLen * 0.5) t1 = endTime;  // merge a short tail
        Section s;
        s.t0 = t;
        s.t1 = t1;
        double sum = 0;
        int n = 0;
        for (double x = s.t0; x < s.t1; x += 0.05, ++n) sum += m_song.intensityAt(x);
        s.intensity = n ? sum / n : 0;
        blocks.push_back(s);
        t = t1;
        edge += blockLen;
    }

    double mean = 0, var = 0;
    for (auto& b : blocks) mean += b.intensity;
    mean /= blocks.size();
    for (auto& b : blocks) var += (b.intensity - mean) * (b.intensity - mean);
    double sd = std::sqrt(var / blocks.size()) + 1e-6;

    for (size_t i = 0; i < blocks.size(); ++i) {
        auto& b = blocks[i];
        double z = (b.intensity - mean) / sd;
        bool edgeBlock = i == 0 || i + 1 == blocks.size();
        if (!edgeBlock && z >= 1.0) b.mode = Mode::Wave;
        else if (!edgeBlock && z >= 0.35) b.mode = Mode::Ship;
        else b.mode = Mode::Cube;
        b.density = z < -0.6 ? 1 : z < 0.2 ? 2 : 3;
        if (i == 0) b.density = 1;
    }
    // guarantee one ship and one wave part in songs long enough for them
    auto hasMode = [&](Mode m) { return std::any_of(blocks.begin(), blocks.end(), [m](Section const& s) { return s.mode == m; }); };
    if (blocks.size() >= 5) {
        for (Mode want : {Mode::Wave, Mode::Ship}) {
            if (hasMode(want)) continue;
            int best = -1;
            for (size_t i = 1; i + 1 < blocks.size(); ++i) {
                if (blocks[i].mode != Mode::Cube) continue;
                bool nearFlight = blocks[i - 1].mode != Mode::Cube || blocks[i + 1].mode != Mode::Cube;
                if (nearFlight) continue;
                if (best < 0 || blocks[i].intensity > blocks[static_cast<size_t>(best)].intensity) best = static_cast<int>(i);
            }
            if (best >= 0) blocks[static_cast<size_t>(best)].mode = want;
        }
    }
    // merge neighbours with the same mode (cube parts keep their own density)
    for (auto& b : blocks) {
        if (!sections.empty() && sections.back().mode == b.mode && b.mode != Mode::Cube) {
            sections.back().t1 = b.t1;
            continue;
        }
        sections.push_back(b);
    }
}

int Generator::placePortal(Mode mode, double x) {
    Kind k = mode == Mode::Ship ? Kind::PortalShip : mode == Mode::Wave ? Kind::PortalWave : Kind::PortalCube;
    return level.add({k, x, 165, 0});
}

void Generator::build() {
    m_cur = PState{};
    m_cur.y = 15;
    for (size_t i = 0; i < sections.size(); ++i) {
        auto const& sec = sections[i];
        Section const* next = i + 1 < sections.size() ? &sections[i + 1] : nullptr;
        int64_t f0 = frameOf(sec.t0);
        advanceTo(f0);
        if (sec.mode != m_cur.mode) placePortal(sec.mode, m_cur.x + VX * DT * 1.5);
        if (sec.mode == Mode::Cube) genCube(sec, next);
        else genFlight(sec);
    }
    advanceTo(frameOf(endTime + 0.5));
}

// ---- cube

void Generator::genCube(Section const& sec, Section const* next) {
    int64_t f0 = frameOf(sec.t0);
    advanceTo(f0);
    // after a flight part, wait for the cube to land
    double start = sec.t0 + (sec.t0 < 1.0 ? 1.6 : 0.3);
    {
        PState s = m_cur;
        int64_t limit = frameOf(sec.t1);
        while (!s.grounded && s.frame < limit) step(s, false, level);
        start = std::max(start, timeOf(s.frame) + 0.25);
    }
    double stop = sec.t1 - (next && next->mode != Mode::Cube ? 0.55 : 0.35);

    struct Cand { double t; bool beat; double strength; };
    std::vector<Cand> cands;
    auto grid = gridTimes(start, stop, 2.0);
    for (size_t k = 0; k < grid.size(); ++k) {
        double t = grid[k];
        double beatPos = (t - m_song.beatOffset) / m_song.beatLength();
        bool isBeat = std::abs(beatPos - std::round(beatPos)) < 0.1;
        double st = strengthAt(t);
        bool take = false;
        switch (sec.density) {
            case 1: take = isBeat && st >= 0.45 && ((static_cast<int64_t>(std::llround(beatPos)) % 2 == 0) || st >= 0.85); break;
            case 2: take = (isBeat && st >= 0.35) || (!isBeat && st >= 0.8); break;
            default: take = (isBeat && st >= 0.3) || (!isBeat && st >= 0.6); break;
        }
        if (take) cands.push_back({t, isBeat, st});
    }

    std::optional<size_t> forced;     // planned jump-off from a platform
    bool dbg = std::getenv("LG_DEBUG") != nullptr;
    if (dbg) std::printf("[cube %.2f-%.2f d%d] %zu candidates\n", sec.t0, sec.t1, sec.density, cands.size());
    auto why = [&](double t, char const* r) { if (dbg) std::printf("   %.3f %s\n", t, r); };
    for (size_t ci = 0; ci < cands.size(); ++ci) {
        auto const& c = cands[ci];
        int64_t fc = frameOf(c.t);
        advanceTo(fc);
        if (m_cur.mode != Mode::Cube) break;
        PState const s = m_cur;
        bool onPlatform = s.grounded && s.y > 40;

        if (forced && ci < *forced) {
            why(c.t, "skip: waiting for planned platform jump");
            continue;
        }

        if (!s.grounded) {
            // mid-air click: yellow orb
            if (sec.density < 2 || c.t - m_lastClick < 0.12 || s.y < 50 || s.vy > 300) { why(c.t, "skip: airborne, no orb possible"); continue; }
            if (m_rng.uniform() > (sec.density >= 3 ? 0.75 : 0.45)) { why(c.t, "skip: airborne, orb dice"); continue; }
            size_t mark = inputs.size();
            int orb = level.add({Kind::Orb, s.x + VX * DT * 2, std::round(s.y), sec.mode == Mode::Cube ? 0 : 0});
            // where would the cube come down without the orb? make that deadly
            PState ghost = s;
            while (!ghost.grounded && ghost.frame < fc + 240) step(ghost, false, level);
            std::vector<int> added;
            if (ghost.y < 20) {
                for (int k = -1; k <= 1; ++k) added.push_back(level.add({Kind::Spike, ghost.x + 10 + k * 30.0, 15, 0}));
            }
            addTap(fc);
            if (!trial(fc + 200)) {
                for (int idx : added) level.remove(idx);
                added.clear();
                if (!trial(fc + 200)) {
                    level.remove(orb);
                    removeInputsFrom(mark);
                    continue;
                }
            }
            m_lastClick = c.t;
            continue;
        }

        if (c.t - m_lastClick < 0.30) { why(c.t, "skip: too close"); continue; }

        // the jump itself, on an empty stretch, to see where it goes
        size_t mark = inputs.size();
        addTap(fc);
        auto tr = traceFrom(s, fc + 240);
        size_t takeoff = 0, apex = 0, land = tr.size() - 1;
        for (size_t k = 1; k < tr.size(); ++k) {
            if (tr[k].y > tr[apex].y) apex = k;
            if (k > 4 && tr[k].grounded) { land = k; break; }
        }
        double xT = tr[takeoff].x, xA = tr[apex].x, xL = tr[land].x;
        double floorY = onPlatform ? 30.0 : 0.0;

        // next usable candidate for platform plans
        std::optional<size_t> nextJ;
        for (size_t j = ci + 1; j < cands.size(); ++j) {
            double dt = cands[j].t - c.t;
            if (dt > 2.6) break;
            if (dt >= 0.36 && cands[j].beat) { nextJ = j; break; }
        }

        enum Opt { Spikes1, Spikes2, Spikes3, StepUp, StepDown, Gap };
        std::vector<double> w(6, 0.0);
        double inten = m_song.intensityAt(c.t);
        if (!onPlatform) {
            w[Spikes1] = 3.0;
            w[Spikes2] = 1.0 + sec.density * 0.8;
            w[Spikes3] = (sec.density - 1) * 0.6 + (c.strength > 0.8 ? 0.8 : 0.0);
            w[StepUp] = nextJ ? 1.2 + inten : 0.0;
        } else {
            bool soon = nextJ && cands[*nextJ].t - c.t < 0.46;  // dropping to the ground takes longer than a beat
            w[StepDown] = soon ? 0.25 : 2.0;
            w[Gap] = nextJ ? (soon ? 3.0 : 1.5 + inten) : 0.0;
        }

        bool placed = false;
        for (int attempt = 0; attempt < 4 && !placed; ++attempt) {
            int opt = m_rng.pick(w);
            std::vector<int> added;
            std::optional<size_t> newForced;
            switch (opt) {
                case Spikes1:
                case Spikes2:
                case Spikes3: {
                    int n = opt - Spikes1 + 1;
                    for (int k = 0; k < n; ++k) {
                        double x = std::round(xA + (k - (n - 1) / 2.0) * 30.0);
                        added.push_back(level.add({Kind::Spike, x, 15, 0}));
                    }
                    break;
                }
                case StepUp: {
                    double xs = std::floor((xA + 10) / 30.0) * 30.0;
                    double xe = std::floor((timeOf(frameOf(cands[*nextJ].t)) * VX + 15 + m_rng.uniform() * 30) / 30.0) * 30.0 + 30;
                    for (double x = xs; x < xe - 1; x += 30) added.push_back(level.add({Kind::Block, x + 15, 15, 0}));
                    newForced = *nextJ;
                    break;
                }
                case StepDown: {
                    // platform already ends near xT: spikes on the ground in the landing zone
                    double first = std::ceil((xT + 20) / 30.0) * 30.0 + 15;
                    for (double x = first; x < xL - 25; x += 30) added.push_back(level.add({Kind::Spike, x, 15, 0}));
                    break;
                }
                case Gap: {
                    double xs = std::floor((xL - 10) / 30.0) * 30.0;
                    double first = std::ceil((xT + 20) / 30.0) * 30.0 + 15;
                    for (double x = first; x < xs - 1; x += 30) added.push_back(level.add({Kind::Spike, x, 15, 0}));
                    double xe = std::floor((timeOf(frameOf(cands[*nextJ].t)) * VX + 15 + m_rng.uniform() * 30) / 30.0) * 30.0 + 30;
                    for (double x = xs; x < xe - 1; x += 30) added.push_back(level.add({Kind::Block, x + 15, 15, 0}));
                    newForced = *nextJ;
                    break;
                }
            }
            // the committed path must survive up to the next planned click (or a while)
            int64_t until = fc + 200;
            if (newForced) until = frameOf(cands[*newForced].t) + 1;
            if (trial(until)) {
                if (dbg) std::printf("   %.3f placed opt %d (forced -> %s) y=%.1f\n", c.t, opt, newForced ? std::to_string(cands[*newForced].t).c_str() : "-", s.y);
                placed = true;
                forced = newForced;
                if (!newForced) forced.reset();
            } else {
                if (dbg) std::printf("   %.3f opt %d failed\n", c.t, opt);
                for (int idx : added) level.remove(idx);
                w[static_cast<size_t>(opt)] = 0;
                if (std::all_of(w.begin(), w.end(), [](double v) { return v <= 0; })) break;
            }
        }
        if (!placed) {
            if (onPlatform) {
                // must leave the platform anyway: keep the bare jump
                placed = trial(fc + 200);
            }
            if (!placed) {
                why(c.t, "skip: nothing could be placed");
                removeInputsFrom(mark);
                continue;
            }
        }
        m_lastClick = c.t;
        (void)floorY;
    }
    // walk off a platform cleanly if the section ends on one
    advanceTo(frameOf(stop));
}

// ---- ship / wave: input pattern from the music, then a corridor around the path

void Generator::genFlight(Section const& sec) {
    Mode mode = sec.mode;
    int64_t f0 = frameOf(sec.t0);
    advanceTo(f0 + 3);  // through the portal
    double lo = mode == Mode::Ship ? 55 : 50;
    double hi = mode == Mode::Ship ? 235 : 255;
    double thr = mode == Mode::Ship ? 0.45 : 0.4;
    double minDur = mode == Mode::Ship ? 0.2 : 0.14;
    double division = mode == Mode::Wave && sec.intensity > 0.75 ? 4.0 : 2.0;
    double stopPress = sec.t1 - 0.55;

    auto grid = gridTimes(sec.t0 + 0.12, sec.t1 - 0.05, division);
    bool held = false;
    double lastToggle = sec.t0;
    size_t inputStart = inputs.size();
    PState s = m_cur;
    for (double g : grid) {
        int64_t fg = frameOf(g);
        while (s.frame < fg) step(s, held, level);
        double dur = g - lastToggle;
        double st = strengthAt(g);
        double ahead = 0.24;
        double pred;
        if (mode == Mode::Ship) {
            double a = held ? SHIP_UP : -SHIP_DOWN;
            pred = s.y + s.vy * ahead + 0.5 * a * ahead * ahead;
        } else {
            pred = s.y + (held ? VX : -VX) * ahead;
        }
        bool want = st >= thr && dur >= minDur;
        bool toggle = false;
        if (g > stopPress) {
            toggle = held;
        } else if (held) {
            if (pred > hi && dur >= 0.06) toggle = true;
            else if (want && s.y > lo + 20) toggle = true;
        } else {
            if (pred < lo && dur >= 0.06) toggle = true;
            else if (want && s.y < hi - 25) toggle = true;
        }
        if (toggle) {
            held = !held;
            inputs.push_back({fg, held});
            lastToggle = g;
        }
    }
    if (held) inputs.push_back({frameOf(sec.t1 - 0.3), false});
    sortInputs();

    buildCorridor(mode, frameOf(sec.t1));
    (void)inputStart;
    advanceTo(frameOf(sec.t1));
}

void Generator::buildCorridor(Mode mode, int64_t fEnd) {
    // fly the path on the empty stretch
    auto tr = traceFrom(m_cur, fEnd + 2);
    double hw = mode == Mode::Ship ? 15 : 5, hh = mode == Mode::Ship ? 10 : 5;
    double xStart = std::ceil((m_cur.x + 40) / 30.0) * 30.0;
    double xEnd = std::floor((tr.back().x - 20) / 30.0) * 30.0;

    std::vector<int> corridor;
    for (double clearance = mode == Mode::Ship ? 22.0 : 16.0; clearance < 80; clearance += 6) {
        for (int idx : corridor) level.remove(idx);
        corridor.clear();
        size_t k = 0;
        for (double cx = xStart; cx < xEnd; cx += 30) {
            double yMin = 1e9, yMax = -1e9;
            while (k < tr.size() && tr[k].x < cx - hw - 4) ++k;
            for (size_t j = k; j < tr.size() && tr[j].x <= cx + 30 + hw + 4; ++j) {
                yMin = std::min(yMin, tr[j].y);
                yMax = std::max(yMax, tr[j].y);
            }
            if (yMin > yMax) continue;
            double low = yMin - hh - clearance;
            double high = yMax + hh + clearance;
            int floorRows = static_cast<int>(std::floor(low / 30.0));
            int ceilRow = static_cast<int>(std::ceil(high / 30.0));
            for (int r = 0; r < floorRows; ++r) corridor.push_back(level.add({Kind::Block, cx + 15, 15 + 30.0 * r, 0}));
            for (int r = ceilRow; r < 11; ++r) corridor.push_back(level.add({Kind::Block, cx + 15, 15 + 30.0 * r, 0}));
            double floorTop = std::max(0, floorRows) * 30.0;
            double ceilBottom = std::min(11, ceilRow) * 30.0;
            // hazards where there is room for them
            if ((yMin - hh) - (floorTop + 21) > 10 && m_rng.uniform() < 0.55) {
                corridor.push_back(level.add({Kind::Spike, cx + 15, floorTop + 15, 0}));
            }
            if (ceilRow < 11 && (ceilBottom - 21) - (yMax + hh) > 10 && m_rng.uniform() < 0.55) {
                corridor.push_back(level.add({Kind::SpikeDown, cx + 15, ceilBottom - 15, 0}));
            }
        }
        if (trial(fEnd + 2)) break;
        log.push_back(std::string(modeName(mode)) + " corridor: widening (clearance " + std::to_string(clearance) + ")");
    }
}

// ---- rebuilding a level around a recorded macro

void Generator::planFromInputs(std::vector<Input> const& given, double endT) {
    endTime = endT;
    struct Hold { double t, len; };
    std::vector<Hold> holds;
    for (size_t i = 0; i < given.size(); ++i) {
        if (!given[i].down) continue;
        double t = timeOf(given[i].frame), len = 0.05;
        for (size_t j = i + 1; j < given.size(); ++j) {
            if (!given[j].down) { len = timeOf(given[j].frame) - t; break; }
        }
        holds.push_back({t, len});
    }
    // section edges: the widest input gap near every ~10 s mark
    std::vector<double> edges{0.0};
    for (double mark = 10.0; mark < endT - 6.0; mark += 10.0) {
        double best = mark, bestGap = -1;
        for (size_t i = 1; i < holds.size(); ++i) {
            double gapStart = holds[i - 1].t + holds[i - 1].len, gapEnd = holds[i].t;
            double mid = (gapStart + gapEnd) / 2;
            if (std::abs(mid - mark) > 2.0) continue;
            if (gapEnd - gapStart > bestGap) { bestGap = gapEnd - gapStart; best = mid; }
        }
        edges.push_back(best);
    }
    edges.push_back(endT);
    std::vector<Section> secs;
    for (size_t i = 0; i + 1 < edges.size(); ++i) {
        Section sc;
        sc.t0 = edges[i];
        sc.t1 = edges[i + 1];
        double held = 0;
        for (auto const& h : holds) if (h.t >= sc.t0 && h.t < sc.t1) held += h.len;
        sc.intensity = held / std::max(0.1, sc.t1 - sc.t0);  // fraction of time the button is down
        sc.density = 2;
        secs.push_back(sc);
    }
    // the two most hold-heavy middle sections fly
    std::vector<size_t> order;
    for (size_t i = 1; i + 1 < secs.size(); ++i) order.push_back(i);
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return secs[a].intensity > secs[b].intensity; });
    if (order.size() >= 1) secs[order[0]].mode = Mode::Wave;
    for (size_t k = 1; k < order.size(); ++k) {
        size_t i = order[k];
        if (std::abs(static_cast<long>(i) - static_cast<long>(order[0])) > 1) { secs[i].mode = Mode::Ship; break; }
    }
    sections = secs;
}

void Generator::fitToInputs(std::vector<Input> const& given) {
    inputs = given;
    m_cur = PState{};
    m_cur.y = 15;
    for (size_t i = 0; i < sections.size(); ++i) {
        auto const& sec = sections[i];
        int64_t f0 = frameOf(sec.t0), f1 = frameOf(sec.t1);
        advanceTo(f0);
        if (sec.mode != m_cur.mode) placePortal(sec.mode, m_cur.x + VX * DT * 1.5);
        if (sec.mode != Mode::Cube) {
            advanceTo(f0 + 3);
            buildCorridor(sec.mode, f1);
            advanceTo(f1);
            continue;
        }
        int64_t start = m_cur.frame;
        // every click has to do something: mid-air clicks get a yellow orb
        for (auto const& in : given) {
            if (!in.down || in.frame < f0 || in.frame >= f1) continue;
            advanceTo(in.frame);
            if (m_cur.mode == Mode::Cube && !m_cur.grounded && m_cur.y > 22) {
                level.add({Kind::Orb, m_cur.x + VX * DT * 2, std::round(m_cur.y), 0});
            }
        }
        advanceTo(f1);
        decorateCube(start, f1);
    }
    advanceTo(frameOf(endTime + 0.5));
}

void Generator::decorateCube(int64_t fStart, int64_t fEnd) {
    // spikes on the ground wherever the cube is safely above them
    PState s;
    s.y = 15;
    std::vector<PState> tr;
    simulate(s, inputs, fEnd, level, &tr);
    if (tr.empty()) return;
    auto at = [&](int64_t f) -> PState const& { return tr[static_cast<size_t>(std::clamp<int64_t>(f, 0, static_cast<int64_t>(tr.size()) - 1))]; };
    double x0 = std::ceil((at(fStart).x + 60) / 30.0) * 30.0, x1 = at(fEnd).x - 60;
    size_t k = static_cast<size_t>(fStart);
    for (double cx = x0 + 15; cx < x1; cx += 30) {
        double lo = 1e9;
        bool grounded = false;
        while (k < tr.size() && tr[k].x < cx - 30) ++k;
        for (size_t j = k; j < tr.size() && tr[j].x <= cx + 30; ++j) {
            lo = std::min(lo, tr[j].y - 15);
            grounded = grounded || (tr[j].grounded && tr[j].y < 20);
        }
        if (grounded || lo < 21 + 7) continue;
        if (m_rng.uniform() < 0.8) level.add({Kind::Spike, cx, 15, 0});
    }
}

// ------------------------------------------------------------------ frame windows

struct WindowResult {
    int64_t frame;
    bool down;
    double window;
};

std::vector<WindowResult> measureWindows(std::vector<Input> const& inputs, Level const& level, std::vector<PState> const& trace) {
    std::vector<WindowResult> out;
    int64_t lastFrame = static_cast<int64_t>(trace.size()) - 1;
    for (size_t i = 0; i < inputs.size(); ++i) {
        auto const& in = inputs[i];
        // taps (press + release within a few ticks) move as one input; their release has no window
        bool tapPress = in.down && i + 1 < inputs.size() && !inputs[i + 1].down && inputs[i + 1].frame - in.frame <= 8;
        bool tapRelease = !in.down && i > 0 && inputs[i - 1].down && in.frame - inputs[i - 1].frame <= 8;
        if (tapRelease) continue;
        size_t pairEnd = tapPress ? i + 1 : i;

        // horizon: the next press after this input, plus a margin
        int64_t nextPress = lastFrame;
        for (size_t j = pairEnd + 1; j < inputs.size(); ++j) {
            if (inputs[j].down) { nextPress = inputs[j].frame; break; }
        }
        int64_t horizon = std::min(lastFrame, std::max(in.frame + 120, nextPress + 84));

        int counts[2] = {0, 0};
        for (int dir = -1; dir <= 1; dir += 2) {
            for (int d = 1; d <= 60; ++d) {
                int64_t shift = dir * d;
                // may not cross neighbouring inputs
                if (i > 0 && in.frame + shift <= inputs[i - 1].frame) break;
                if (pairEnd + 1 < inputs.size() && inputs[pairEnd].frame + shift >= inputs[pairEnd + 1].frame) break;
                std::vector<Input> mod = inputs;
                for (size_t k = i; k <= pairEnd; ++k) mod[k].frame += shift;
                int64_t startFrame = std::max<int64_t>(0, std::min(in.frame, in.frame + shift) - 1);
                PState s = trace[static_cast<size_t>(startFrame)];
                if (!simulate(s, mod, horizon, level)) break;
                ++counts[dir > 0];
            }
        }
        out.push_back({in.frame, in.down, static_cast<double>(counts[0] + counts[1] + 1)});
    }
    return out;
}

// ------------------------------------------------------------------ json

class Json {
public:
    std::ostringstream o;
    Json() { o.precision(6); o << std::fixed; }
    void raw(std::string const& s) { o << s; }
    void str(std::string const& s) {
        o << '"';
        for (char c : s) {
            if (c == '"' || c == '\\') o << '\\' << c;
            else if (c == '\n') o << "\\n";
            else o << c;
        }
        o << '"';
    }
    void num(double v) {
        if (std::abs(v - std::round(v)) < 1e-9 && std::abs(v) < 1e15) o << static_cast<long long>(std::llround(v));
        else o << v;
    }
};

std::vector<uint8_t> readFile(std::filesystem::path const& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

void writeFile(std::filesystem::path const& p, std::vector<uint8_t> const& d) {
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<char const*>(d.data()), static_cast<std::streamsize>(d.size()));
}

void writeText(std::filesystem::path const& p, std::string const& s) {
    std::ofstream f(p, std::ios::binary);
    f << s;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: levelgen <song.f32> <out-dir> [--rate 44100] [--title T] [--artist A] [--seed N]\n");
        return 2;
    }
    std::filesystem::path pcmPath = argv[1], outDir = argv[2];
    double rate = 44100;
    std::string title = "Generated Level", artist = "", license = "", slug = "level";
    uint64_t seed = 7;
    std::string macroPath;
    double cutAfter = 1.5;
    bool noLevel = false;
    double timingSpread = 0.018;
    double holdMin = 0.15, layoutDiff = 5.0;
    mc::HoldStyle holdStyle = mc::HoldStyle::Auto;
    for (int i = 3; i + 1 < argc; i += 2) {
        std::string k = argv[i];
        if (k == "--rate") rate = std::stod(argv[i + 1]);
        else if (k == "--title") title = argv[i + 1];
        else if (k == "--artist") artist = argv[i + 1];
        else if (k == "--license") license = argv[i + 1];
        else if (k == "--slug") slug = argv[i + 1];
        else if (k == "--seed") seed = std::stoull(argv[i + 1]);
        else if (k == "--macro") macroPath = argv[i + 1];
        else if (k == "--tail") cutAfter = std::stod(argv[i + 1]);
        else if (k == "--no-level") noLevel = std::string(argv[i + 1]) != "0";
        else if (k == "--spread") timingSpread = std::stod(argv[i + 1]);
        else if (k == "--hold-min") holdMin = std::stod(argv[i + 1]);
        else if (k == "--layout") layoutDiff = std::stod(argv[i + 1]);
        else if (k == "--holds") {
            std::string v = argv[i + 1];
            holdStyle = v == "slider" ? mc::HoldStyle::Slider : v == "tap" ? mc::HoldStyle::Tap
                      : v == "hold" ? mc::HoldStyle::HoldCircle : mc::HoldStyle::Auto;
        }
    }
    std::filesystem::create_directories(outDir);

    // ---- song
    auto bytes = readFile(pcmPath);
    std::vector<float> pcm(bytes.size() / 4);
    std::memcpy(pcm.data(), bytes.data(), pcm.size() * 4);
    mc::SongAnalysis song = mc::analyzeSong(pcm, rate);
    std::printf("song: %.1fs  %.2f BPM  offset %.3f  confidence %.2f  %zu onsets\n", song.duration, song.bpm, song.beatOffset, song.beatConfidence, song.onsets.size());
    if (!song.hasTempo()) {
        std::fprintf(stderr, "no usable tempo\n");
        return 1;
    }

    // ---- level + macro
    Generator gen(song, seed);
    std::optional<mc::Macro> recorded;
    if (!macroPath.empty()) {
        auto data = readFile(macroPath);
        auto res = mc::parseMacro(data, macroPath);
        if (!res.ok) {
            std::fprintf(stderr, "macro: %s\n", res.error.c_str());
            return 1;
        }
        recorded = res.macro;
        // physics input: the player that actually presses (Eclipse 1p levels can record as player 2)
        size_t p1 = 0, p2 = 0;
        for (auto const& in : recorded->inputs) if (in.down) (in.player2 ? p2 : p1)++;
        bool usePlayer2 = p2 > p1;
        std::vector<Input> given;
        bool down = false;
        for (auto const& in : recorded->inputs) {
            if (in.player2 != usePlayer2 || in.button != 1 || in.down == down) continue;
            given.push_back({static_cast<int64_t>(std::llround(static_cast<double>(in.frame) / recorded->fps * TPS)), in.down});
            down = in.down;
        }
        std::printf("macro: %s by %s (%s), %.0f fps, %zu presses, %.2fs, physics from player %d\n", recorded->levelName.c_str(), recorded->author.c_str(), recorded->botName.c_str(), recorded->fps, recorded->pressCount(), recorded->duration(), usePlayer2 ? 2 : 1);
        gen.planFromInputs(given, recorded->duration() + cutAfter);
        if (noLevel) {
            gen.sections.clear();
            gen.inputs = given;
        } else {
            for (auto const& s : gen.sections) std::printf("  %6.2f - %6.2f  %-4s held %.2f\n", s.t0, s.t1, modeName(s.mode), s.intensity);
            gen.fitToInputs(given);
        }
    } else {
        gen.plan();
        for (auto const& s : gen.sections) std::printf("  %6.2f - %6.2f  %-4s density %d  intensity %.2f\n", s.t0, s.t1, modeName(s.mode), s.density, s.intensity);
        gen.build();
    }
    for (auto const& l : gen.log) std::printf("  %s\n", l.c_str());

    // full run, every tick
    int64_t endFrame = frameOf(gen.endTime + 0.5);
    std::vector<PState> trace;
    PState s0;
    s0.y = 15;
    bool alive = noLevel || simulate(s0, gen.inputs, endFrame, gen.level, &trace);
    if (!noLevel) trace.push_back(s0);
    size_t presses = 0;
    for (auto const& in : gen.inputs) presses += in.down;
    size_t objCount = 0;
    for (size_t i = 0; i < gen.level.objs.size(); ++i) objCount += gen.level.alive(static_cast<int>(i));
    if (!noLevel) std::printf("level: %zu objects, %zu clicks, macro %s (%.2fs)\n", objCount, presses, alive ? "completes the level" : "DIES", timeOf(s0.frame));
    if (!alive) return 1;

    // ---- frame windows (measured on the level; without one the mod estimates them)
    std::vector<WindowResult> windows;
    if (!noLevel) windows = measureWindows(gen.inputs, gen.level, trace);
    mc::FrameWindowSet fws;
    fws.format = "FWC2";
    fws.fps = TPS;
    std::map<int, int> hist;
    for (auto const& w : windows) {
        fws.entries.push_back({static_cast<double>(w.frame), w.window, false, w.down, true});
        if (w.down) hist[std::min(40, static_cast<int>(w.window))]++;
    }
    std::printf("frame windows (presses):");
    for (auto [k, v] : hist) std::printf(" %d%s:%d", k, k == 40 ? "+" : "f", v);
    std::printf("\n");

    mc::Macro macro;
    macro.format = "GDR2";
    macro.botName = "Macro Circles levelgen";
    macro.levelName = title;
    macro.fps = TPS;
    for (auto const& in : gen.inputs) macro.inputs.push_back({in.frame, 1, false, in.down});
    mc::normalizeInputs(macro);

    if (recorded) {
        macro = *recorded;  // the osu! map uses the recorded macro itself (original frames / fps)
    } else {
        writeFile(outDir / (slug + ".gdr2"), mc::writeGdr2(macro, "Generated together with the level from \"" + title + "\"", 22074));
    }
    if (!noLevel) writeFile(outDir / (slug + ".fwc"), mc::writeFwc2(fws));

    // ---- the osu! map, exactly as the mod builds it
    mc::GeneratorSettings gs;
    gs.seed = seed;
    gs.holdMinDuration = holdMin;
    gs.layoutDifficulty = layoutDiff;
    gs.holdStyle = holdStyle;
    gs.approachRate = 8.5;
    mc::Beatmap map = mc::generateBeatmap(macro, noLevel ? nullptr : &fws, &song, gs);
    std::printf("map: %s\n", map.summary().c_str());

    // ---- a simulated osu! player (good, not perfect: ~10 ms timing spread)
    Rng prng(seed * 31 + 5);
    struct Ev { double t; int type; size_t obj; int key; mc::Vec2 pos; };  // type 0 press, 1 release
    std::vector<Ev> evs;
    double lastPress = -10;
    int key = 1;
    for (size_t i = 0; i < map.objects.size(); ++i) {
        auto const& o = map.objects[i];
        double off = -0.003 + prng.normal() * timingSpread;
        double t = o.time + off;
        key = (t - lastPress < 0.22) ? (key == 1 ? 2 : 1) : 1;
        lastPress = t;
        double ang = prng.uniform() * 6.2831853;
        float r = static_cast<float>(map.radius * 0.3 * prng.uniform());
        mc::Vec2 p{o.pos.x + r * static_cast<float>(std::cos(ang)), o.pos.y + r * static_cast<float>(std::sin(ang))};
        evs.push_back({t, 0, i, key, p});
        double rel = o.isLong() ? o.endTime + prng.normal() * 0.01 + 0.004 : t + 0.045;
        rel = std::max(rel, t + 0.03);
        evs.push_back({rel, 1, i, key, p});
    }
    std::stable_sort(evs.begin(), evs.end(), [](Ev const& a, Ev const& b) { return a.t < b.t; });

    mc::Session session;
    mc::JudgeSettings js;
    session.load(&map, js);
    Json play;
    play.raw("{\"inputs\":[");
    bool first = true;
    for (auto const& e : evs) {
        if (!first) play.raw(",");
        first = false;
        play.raw("[");
        play.num(e.t); play.raw(","); play.num(e.type); play.raw(","); play.num(e.key); play.raw(",");
        play.num(static_cast<double>(e.obj)); play.raw(","); play.num(e.pos.x); play.raw(","); play.num(e.pos.y);
        play.raw("]");
    }
    play.raw("],\"events\":[");
    first = true;
    auto flush = [&]() {
        for (auto const& je : session.takeEvents()) {
            auto const& st = session.stats();
            if (!first) play.raw(",");
            first = false;
            play.raw("{\"t\":"); play.num(je.time);
            play.raw(",\"obj\":"); play.num(static_cast<double>(je.object));
            play.raw(",\"j\":"); play.num(static_cast<int>(je.judgement));
            play.raw(",\"off\":"); play.num(je.offset);
            play.raw(",\"x\":"); play.num(je.pos.x);
            play.raw(",\"y\":"); play.num(je.pos.y);
            play.raw(",\"head\":"); play.raw(je.sliderHead ? "true" : "false");
            play.raw(",\"score\":"); play.num(static_cast<double>(st.score));
            play.raw(",\"combo\":"); play.num(st.combo);
            play.raw(",\"acc\":"); play.num(st.accuracy());
            play.raw(",\"hp\":"); play.num(st.hp);
            play.raw("}");
        }
    };
    for (auto const& e : evs) {
        session.update(e.t, e.pos);
        flush();
        if (e.type == 0) session.press(e.key, e.t, e.pos);
        else session.release(e.key, e.t);
        flush();
    }
    session.update(map.endTime() + 2.0, {});
    flush();
    auto const& st = session.stats();
    play.raw("],\"final\":{\"score\":"); play.num(static_cast<double>(st.score));
    play.raw(",\"acc\":"); play.num(st.accuracy());
    play.raw(",\"maxCombo\":"); play.num(st.maxCombo);
    play.raw(",\"n300\":"); play.num(st.n300);
    play.raw(",\"n100\":"); play.num(st.n100);
    play.raw(",\"n50\":"); play.num(st.n50);
    play.raw(",\"miss\":"); play.num(st.nMiss);
    play.raw(",\"ur\":"); play.num(st.unstableRate());
    play.raw(",\"rank\":"); play.str(st.rank());
    play.raw("}}");
    std::printf("simulated play: %s  %.2f%%  %d/%d/%d/%d  max combo %d  UR %.0f\n", st.rank().c_str(), st.accuracy() * 100, st.n300, st.n100, st.n50, st.nMiss, st.maxCombo, st.unstableRate());

    // ---- preview JSON
    Json j;
    j.raw("{\"meta\":{\"title\":"); j.str(title);
    j.raw(",\"artist\":"); j.str(artist);
    j.raw(",\"license\":"); j.str(license);
    j.raw(",\"bpm\":"); j.num(song.bpm);
    j.raw(",\"beatOffset\":"); j.num(song.beatOffset);
    j.raw(",\"downbeatIndex\":"); j.num(song.downbeatIndex);
    j.raw(",\"duration\":"); j.num(song.duration);
    j.raw(",\"endTime\":"); j.num(gen.endTime);
    j.raw(",\"tps\":"); j.num(TPS);
    j.raw(",\"vx\":"); j.num(VX);
    j.raw(",\"clicks\":"); j.num(static_cast<double>(presses));
    j.raw(",\"macro\":{\"level\":"); j.str(macro.levelName);
    j.raw(",\"author\":"); j.str(macro.author);
    j.raw(",\"bot\":"); j.str(macro.botName);
    j.raw(",\"fps\":"); j.num(macro.fps);
    j.raw(",\"format\":"); j.str(macro.format);
    j.raw(",\"recorded\":"); j.raw(recorded ? "true" : "false");
    j.raw("}");
    j.raw("},\"sections\":[");
    for (size_t i = 0; i < gen.sections.size(); ++i) {
        auto const& s = gen.sections[i];
        if (i) j.raw(",");
        j.raw("{\"t0\":"); j.num(s.t0); j.raw(",\"t1\":"); j.num(s.t1);
        j.raw(",\"mode\":"); j.str(modeName(s.mode)); j.raw(",\"density\":"); j.num(s.density);
        j.raw(",\"intensity\":"); j.num(s.intensity); j.raw("}");
    }
    j.raw("],\"objects\":[");
    first = true;
    for (size_t i = 0; i < gen.level.objs.size(); ++i) {
        if (!gen.level.alive(static_cast<int>(i))) continue;
        auto const& o = gen.level.objs[i];
        if (!first) j.raw(",");
        first = false;
        j.raw("["); j.str(kindName(o.kind)); j.raw(","); j.num(std::round(o.x * 100) / 100); j.raw(","); j.num(std::round(o.y * 100) / 100); j.raw("]");
    }
    j.raw("],\"trace\":{\"x\":[");
    for (size_t i = 0; i < trace.size(); ++i) { if (i) j.raw(","); j.num(std::round(trace[i].x * 100) / 100); }
    j.raw("],\"y\":[");
    for (size_t i = 0; i < trace.size(); ++i) { if (i) j.raw(","); j.num(std::round(trace[i].y * 100) / 100); }
    j.raw("],\"rot\":[");
    for (size_t i = 0; i < trace.size(); ++i) { if (i) j.raw(","); j.num(std::round(trace[i].rot * 10) / 10); }
    j.raw("],\"mode\":[");
    for (size_t i = 0; i < trace.size(); ++i) { if (i) j.raw(","); j.num(static_cast<int>(trace[i].mode)); }
    j.raw("],\"held\":[");
    for (size_t i = 0; i < trace.size(); ++i) { if (i) j.raw(","); j.num(trace[i].held ? 1 : 0); }
    j.raw("]},\"inputs\":[");
    for (size_t i = 0; i < gen.inputs.size(); ++i) {
        if (i) j.raw(",");
        j.raw("["); j.num(static_cast<double>(gen.inputs[i].frame)); j.raw(","); j.num(gen.inputs[i].down); j.raw("]");
    }
    j.raw("],\"windows\":[");
    for (size_t i = 0; i < windows.size(); ++i) {
        if (i) j.raw(",");
        j.raw("["); j.num(static_cast<double>(windows[i].frame)); j.raw(","); j.num(windows[i].down); j.raw(","); j.num(windows[i].window); j.raw("]");
    }
    j.raw("],\"map\":{\"approachTime\":"); j.num(map.approachTime);
    j.raw(",\"fadeInTime\":"); j.num(map.fadeInTime);
    j.raw(",\"radius\":"); j.num(map.radius);
    j.raw(",\"bpm\":"); j.num(map.bpm);
    j.raw(",\"beatOffset\":"); j.num(map.beatOffset);
    j.raw(",\"summary\":"); j.str(map.summary());
    j.raw(",\"settings\":{\"ar\":"); j.num(gs.approachRate); j.raw(",\"cs\":"); j.num(gs.circleSize);
    j.raw(",\"min300\":"); j.num(gs.min300); j.raw(",\"max300\":"); j.num(gs.max300); j.raw(",\"refFrames\":"); j.num(gs.windowRefFrames); j.raw("}");
    j.raw(",\"objects\":[");
    for (size_t i = 0; i < map.objects.size(); ++i) {
        auto const& o = map.objects[i];
        if (i) j.raw(",");
        j.raw("{\"t\":"); j.num(o.time); j.raw(",\"et\":"); j.num(o.endTime);
        j.raw(",\"slider\":"); j.raw(o.isSlider() ? "true" : "false");
        j.raw(",\"hold\":"); j.raw(o.isHold() ? "true" : "false");
        j.raw(",\"repeats\":"); j.num(o.repeats);
        j.raw(",\"x\":"); j.num(o.pos.x); j.raw(",\"y\":"); j.num(o.pos.y);
        j.raw(",\"w300\":"); j.num(o.w300); j.raw(",\"w100\":"); j.num(o.w100); j.raw(",\"w50\":"); j.num(o.w50);
        j.raw(",\"w300l\":"); j.num(o.w300Late); j.raw(",\"w100l\":"); j.num(o.w100Late); j.raw(",\"w50l\":"); j.num(o.w50Late);
        j.raw(",\"ef\":"); j.num(o.earlyFrames); j.raw(",\"lf\":"); j.num(o.lateFrames); j.raw(",\"wfps\":"); j.num(o.windowFps);
        j.raw(",\"fw\":"); j.num(o.frameWindow);
        j.raw(",\"src\":"); j.num(static_cast<int>(o.windowSource));
        j.raw(",\"nc\":"); j.raw(o.newCombo ? "true" : "false");
        j.raw(",\"combo\":"); j.num(o.comboNumber); j.raw(",\"color\":"); j.num(o.comboColor);
        j.raw(",\"pattern\":"); j.num(static_cast<int>(o.pattern));
        j.raw(",\"accent\":"); j.num(o.accent);
        j.raw(",\"path\":[");
        for (size_t k = 0; k < o.path.size(); ++k) {
            if (k) j.raw(",");
            j.raw("["); j.num(std::round(o.path[k].x * 10) / 10); j.raw(","); j.num(std::round(o.path[k].y * 10) / 10); j.raw("]");
        }
        j.raw("]}");
    }
    j.raw("]},\"play\":");
    j.raw(play.o.str());
    j.raw("}");
    writeText(outDir / "preview.json", j.o.str());
    std::printf("wrote %s\n", (outDir / "preview.json").string().c_str());
    return 0;
}
