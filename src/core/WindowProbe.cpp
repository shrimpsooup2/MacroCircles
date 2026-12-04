#include "WindowProbe.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

namespace mc {

namespace {

int keyOf(ProbeInput const& in) {
    return in.button * 2 + (in.player2 ? 1 : 0);
}

} // namespace

std::vector<ProbeInput> probeInputs(Macro const& macro) {
    double const fps = macro.fps > 0 ? macro.fps : 240.0;
    std::vector<ProbeInput> out;
    out.reserve(macro.inputs.size());
    for (auto const& in : macro.inputs) {
        ProbeInput p;
        p.frame = static_cast<int64_t>(std::ceil(static_cast<double>(in.frame) * 240.0 / fps - 1e-9));
        p.button = in.button;
        p.player2 = in.player2;
        p.down = in.down;
        out.push_back(p);
    }
    std::stable_sort(out.begin(), out.end(), [](ProbeInput const& a, ProbeInput const& b) { return a.frame < b.frame; });
    return out;
}

WindowProbe::WindowProbe(std::vector<ProbeInput> inputs, ProbeSettings settings)
    : m_inputs(std::move(inputs)), m_settings(settings) {
    std::stable_sort(m_inputs.begin(), m_inputs.end(), [](ProbeInput const& a, ProbeInput const& b) { return a.frame < b.frame; });
    buildTargets();
    if (m_targets.empty()) m_phase = Phase::Done;
}

void WindowProbe::buildTargets() {
    auto const& in = m_inputs;
    size_t const n = in.size();
    auto const& s = m_settings;

    // Is nothing held at the start of each distinct input frame's successor? cleanAfter[j] says
    // whether every button is up after all inputs on frames[j] are applied.
    std::vector<int64_t> frames;
    std::vector<bool> cleanAfter;
    {
        std::map<int, bool> held;
        int heldCount = 0;
        for (size_t i = 0; i < n; ++i) {
            bool& h = held[keyOf(in[i])];
            if (in[i].down && !h) { h = true; ++heldCount; }
            else if (!in[i].down && h) { h = false; --heldCount; }
            if (i + 1 == n || in[i + 1].frame != in[i].frame) {
                frames.push_back(in[i].frame);
                cleanAfter.push_back(heldCount == 0);
            }
        }
    }
    // the latest frame <= limit at whose start nothing is held (-1 if none)
    auto cleanSaveAtOrBefore = [&](int64_t limit) -> int64_t {
        auto it = std::lower_bound(frames.begin(), frames.end(), limit);  // first distinct frame >= limit
        if (it == frames.begin()) return std::max<int64_t>(0, limit);   // no input before it
        auto j = static_cast<size_t>(it - frames.begin()) - 1;          // last distinct frame < limit
        if (cleanAfter[j]) return limit;
        while (j > 0) {
            --j;
            if (cleanAfter[j]) return frames[j + 1];   // clean from frames[j] + 1 up to frames[j + 1]
        }
        return frames.front();                         // before the first input
    };

    for (size_t i = 0; i < n; ++i) {
        auto const& c = in[i];
        if (!c.down && !s.releases) continue;
        int key = keyOf(c);

        // the click can't cross the neighbouring inputs of the same button
        int64_t earliest = 0, latest = std::numeric_limits<int64_t>::max();
        for (size_t k = i; k-- > 0;) {
            if (keyOf(in[k]) == key) { earliest = std::min(in[k].frame + 1, c.frame); break; }
        }
        for (size_t k = i + 1; k < n; ++k) {
            if (keyOf(in[k]) == key) { latest = std::max(in[k].frame - 1, c.frame); break; }
        }

        Target t;
        t.input = i;
        t.frame = c.frame;
        t.lo = std::max({c.frame - s.maxShift, earliest, static_cast<int64_t>(s.minSave)});
        t.hi = std::min(c.frame + s.maxShift, latest);
        t.save = cleanSaveAtOrBefore(t.lo);
        if (c.frame < t.lo || t.save < s.minSave || t.save < c.frame - s.maxLookback || t.save > t.lo) t.skip = true;

        t.end = t.hi + s.horizon;
        int follow = 0;
        for (size_t k = i + 1; k < n && follow < s.followInputs; ++k) {
            if (in[k].frame <= c.frame) continue;
            t.end = std::max(t.end, in[k].frame + 30);
            ++follow;
        }
        t.end = std::min(t.end, t.hi + s.maxHorizon);
        m_targets.push_back(t);
    }
    std::stable_sort(m_targets.begin(), m_targets.end(), [](Target const& a, Target const& b) { return a.save < b.save; });
}

void WindowProbe::collect(int64_t frame, Target const* moved, int offset) {
    m_scratch.clear();
    auto it = std::lower_bound(m_inputs.begin(), m_inputs.end(), frame,
        [](ProbeInput const& a, int64_t f) { return a.frame < f; });
    for (; it != m_inputs.end() && it->frame == frame; ++it) {
        if (moved && static_cast<size_t>(it - m_inputs.begin()) == moved->input) continue;
        m_scratch.push_back(*it);
    }
    if (moved && moved->frame + offset == frame) m_scratch.push_back(m_inputs[moved->input]);
}

bool WindowProbe::pickNextOffset(Target const& t) {
    bool canEarly = m_earlyOpen && t.frame - m_nextEarly >= t.lo;
    bool canLate = m_lateOpen && t.frame + m_nextLate <= t.hi;
    if (!canEarly && !canLate) return false;
    bool late = canLate && (!canEarly || m_preferLate);
    m_offset = late ? m_nextLate++ : -(m_nextEarly++);
    m_preferLate = !late;  // alternate sides
    return true;
}

void WindowProbe::finishTarget(ProbeGame& game) {
    // back to the save, so the macro carries on from there
    if (!game.load()) {
        stop("the game could not go back to a save");
        return;
    }
    ++m_next;
    m_phase = Phase::Advance;
}

void WindowProbe::stop(std::string error) {
    m_error = std::move(error);
    m_phase = Phase::Done;
}

bool WindowProbe::run(ProbeGame& game, int64_t stepBudget) {
    int64_t used = 0;
    while (m_phase != Phase::Done) {
        if (m_next >= m_targets.size()) {
            m_phase = Phase::Done;
            break;
        }
        Target& t = m_targets[m_next];

        if (m_phase == Phase::Advance) {
            if (t.skip) {
                ++m_next;
                continue;
            }
            int64_t const f = game.frame();
            if (game.dead()) {
                stop("the macro dies by itself at frame " + std::to_string(f));
                break;
            }
            if (f > t.save) {
                // can only happen when the game started past this save
                t.skip = true;
                ++m_next;
                continue;
            }
            if (f < t.save) {
                if (game.finished()) {
                    m_phase = Phase::Done;  // the level ended: nothing after this is reachable
                    break;
                }
                if (used >= stepBudget) return false;
                collect(f, nullptr, 0);
                if (!game.step(m_scratch)) {
                    stop("the game did not step one frame at a time");
                    break;
                }
                ++used;
                ++m_steps;
                continue;
            }
            if (m_savedFrame != t.save) {
                if (!game.save()) {
                    stop("the game could not be saved");
                    break;
                }
                m_savedFrame = t.save;
            }
            m_offset = 0;
            m_earlyOpen = m_lateOpen = true;
            m_nextEarly = m_nextLate = 1;
            m_preferLate = false;
            m_loaded = false;
            m_phase = Phase::Test;
            continue;
        }

        // Phase::Test: replay from the save with the click moved by m_offset frames
        if (!m_loaded) {
            if (!game.load()) {
                stop("the game could not go back to a save");
                break;
            }
            if (game.frame() != t.save) {
                stop("going back to a save landed on the wrong frame");
                break;
            }
            m_loaded = true;
        }
        int64_t const f = game.frame();
        bool const died = game.dead();
        bool const survived = !died && (game.finished() || f >= t.end);
        if (!died && !survived) {
            if (used >= stepBudget) return false;
            collect(f, &t, m_offset);
            if (!game.step(m_scratch)) {
                stop("the game did not step one frame at a time");
                break;
            }
            ++used;
            ++m_steps;
            continue;
        }

        if (m_offset == 0) {
            if (died) {
                if (f - 1 >= t.hi + m_settings.minSurvive) {
                    // The macro dies by itself further on (a later click is off, or it was made for
                    // other physics). Up to there it's still a fair test: surviving as long as the
                    // recording does counts.
                    t.end = f - 1;
                    t.shortened = true;
                } else {
                    // the click as recorded doesn't survive: nothing to measure against
                    t.skip = true;
                    finishTarget(game);
                    continue;
                }
            }
        } else if (m_offset < 0) {
            if (died) m_earlyOpen = false;
            else t.early = -m_offset;
        } else {
            if (died) m_lateOpen = false;
            else t.late = m_offset;
        }
        if (!pickNextOffset(t)) {
            t.measured = true;
            finishTarget(game);
            continue;
        }
        m_loaded = false;
    }
    return true;
}

double WindowProbe::progress() const {
    if (m_targets.empty() || m_phase == Phase::Done) return 1.0;
    return static_cast<double>(m_next) / static_cast<double>(m_targets.size());
}

size_t WindowProbe::measuredCount() const {
    return static_cast<size_t>(std::count_if(m_targets.begin(), m_targets.end(), [](Target const& t) { return t.measured; }));
}

size_t WindowProbe::shortenedCount() const {
    return static_cast<size_t>(std::count_if(m_targets.begin(), m_targets.end(), [](Target const& t) { return t.measured && t.shortened; }));
}

FrameWindowSet WindowProbe::result() const {
    FrameWindowSet set;
    set.format = "measured";
    set.fps = 240.0;
    for (auto const& t : m_targets) {
        if (!t.measured) continue;
        auto const& in = m_inputs[t.input];
        FrameWindowEntry e;
        e.frame = static_cast<double>(t.frame);
        e.window = static_cast<double>(1 + t.early + t.late);
        e.player2 = in.player2;
        e.down = in.down;
        e.known = true;
        set.entries.push_back(e);
    }
    std::stable_sort(set.entries.begin(), set.entries.end(),
        [](FrameWindowEntry const& a, FrameWindowEntry const& b) { return a.frame < b.frame; });
    return set;
}

} // namespace mc
