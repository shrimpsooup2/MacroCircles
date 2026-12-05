#include "WindowProbe.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <exception>
#include <map>
#include <optional>

namespace mc {

namespace {

int keyOf(ProbeInput const& in) {
    return in.button * 2 + (in.player2 ? 1 : 0);
}

} // namespace

// ------------------------------------------------------------------ fingerprints

bool fingerprintsMatch(Fingerprint const& a, Fingerprint const& b, double tolerance) {
    if (a.hash != b.hash) return false;
    for (size_t k = 0; k < a.values.size(); ++k) {
        double const x = a.values[k], y = b.values[k];
        if (x == y) continue;
        double const scale = std::max({1.0, std::abs(x), std::abs(y)});
        if (!(std::abs(x - y) <= tolerance * scale)) return false;  // NaN never matches
    }
    return true;
}

double fingerprintDistance(Fingerprint const& a, Fingerprint const& b) {
    double d = a.hash == b.hash ? 0.0 : 1000.0;
    for (size_t k = 0; k < a.values.size(); ++k) {
        double const diff = std::abs(a.values[k] - b.values[k]);
        d += std::isfinite(diff) ? diff : 1e6;
    }
    return d;
}

void WindowProbe::Reference::put(int64_t f, Fingerprint const& fp) {
    if (f < start) return;
    auto const i = static_cast<size_t>(f - start);
    if (i >= frames.size()) frames.resize(i + 1);
    frames[i] = fp;
}

// ------------------------------------------------------------------ the planner coroutine

struct WindowProbe::Plan {
    struct promise_type {
        Plan get_return_object() { return Plan{std::coroutine_handle<promise_type>::from_promise(*this)}; }
        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { std::terminate(); }
    };
    std::coroutine_handle<promise_type> handle;
};

// ------------------------------------------------------------------ realign search
//
// The click is moved by d frames and the run either died or drifted out of line. Move the same
// player's next inputs ("follows") one at a time. For follow j, try shifts around a guess (the
// shift before it: a late click usually wants a late release), walking towards whichever side
// brings the player closer to the macro's run on the frame the next follow could come. Take the
// closest, go on to the next follow (from a save made just before it, when that skips enough
// frames); if a later follow finds nothing that survives, come back and take the next closest.
// The last follow's best shifts are replayed to the end of the click's horizon to check they
// survive. Any replay that comes back exactly in line ends the search at once.

class RealignSearch {
public:
    using Replay = WindowProbe::Replay;
    using Move = WindowProbe::Move;
    using Outcome = WindowProbe::Outcome;
    using ReplayResult = WindowProbe::ReplayResult;

    struct Follow {
        size_t input = 0;
        int64_t frame = 0;                  // its own frame
        int64_t minFrame = 0;               // after its unmoved same-key predecessor
        int64_t maxFrame = WindowProbe::kNever;  // before its same-key successor
        int prevMoved = -1;                 // same-key predecessor that moves: -2 the click, k follow k
        bool down = true;
        size_t carry = SIZE_MAX;            // a tap's release, moved by the same shift
        int64_t carryFrame = 0;
        bool afterCarry = false;            // its predecessor is follow prevMoved's carried release
    };
    struct Params {
        Move click;
        int64_t clickFrame = 0;
        std::vector<Move> carried;          // moved with the click (a tap's release)
        int64_t carriedUntil = 0;           // the latest frame those touch, moved or not
        std::vector<Follow> follows;
        int baseSlot = 0;
        int64_t baseFrame = 0;
        int firstSlot = 1;
        int maxSlots = 4;
        bool slots = true;
        WindowProbe::Reference const* ref = nullptr;
        int64_t end = 0;
        int range = 3;
        int maxReplays = 20;
        int minSlotGap = 24;
        int settle = 30;
        int alternatives = 2;
        std::vector<int> prior;
        bool needChange = false;            // shifts of all zero don't count
        double goodError = 1.0;             // a guess this close is taken without trying around it
    };

    explicit RealignSearch(Params p) : m_p(std::move(p)) {
        size_t const k = m_p.follows.size();
        m_stages.resize(k);
        m_chosen.assign(k, 0);
        if (k == 0 || !m_p.ref) {
            m_done = true;
            return;
        }
        m_stages[0].slot = m_p.baseSlot;
        m_stages[0].slotFrame = m_p.baseFrame;
        enter(0);
        decide();
    }

    bool done() const { return m_done; }
    bool found() const { return m_found; }
    bool exact() const { return m_exact; }
    std::vector<int> const& shifts() const { return m_result; }
    /// The found timings as moves.
    std::vector<Move> foundMoves() const {
        std::vector<Move> out;
        out.push_back(m_p.click);
        out.insert(out.end(), m_p.carried.begin(), m_p.carried.end());
        for (size_t k = 0; k < m_result.size() && k < m_p.follows.size(); ++k) {
            if (m_result[k] == 0) continue;
            auto const& f = m_p.follows[k];
            out.push_back({f.input, f.frame + m_result[k]});
            if (f.carry != SIZE_MAX) out.push_back({f.carry, f.carryFrame + m_result[k]});
        }
        return out;
    }
    /// Where a replay of them can count as back in line.
    int64_t foundFrom() const { return affected(foundMoves()) + 1; }
    int replays() const { return m_replays; }

    Replay next() {
        ++m_replays;
        Replay r;
        switch (m_mode) {
            case Mode::Explore: {
                auto& st = m_stages[static_cast<size_t>(m_depth)];
                r.load = st.slot;
                r.loadFrame = st.slotFrame;
                r.moves = moves(m_depth, m_pending);
                r.ref = m_p.ref;
                r.convergeFrom = affected(r.moves) + 1;
                r.errorAt = r.stopAt = evalFrame(m_depth, m_pending, r.moves);
                break;
            }
            case Mode::BuildSlot: {
                auto& st = m_stages[static_cast<size_t>(m_depth)];
                r.load = st.slot;
                r.loadFrame = st.slotFrame;
                r.moves = moves(m_depth, m_chosen[static_cast<size_t>(m_depth)]);
                r.stopAt = r.saveAt = m_buildFrame;
                r.saveSlot = m_buildSlot;
                break;
            }
            case Mode::Final: {
                auto& st = m_stages[static_cast<size_t>(m_depth)];
                r.load = st.slot;
                r.loadFrame = st.slotFrame;
                r.moves = moves(m_depth, m_pending);
                r.ref = m_p.ref;
                r.convergeFrom = affected(r.moves) + 1;
                r.stopAt = m_p.end;
                break;
            }
        }
        return r;
    }

    void feed(ReplayResult const& res) {
        if (res.outcome == Outcome::Fault || res.outcome == Outcome::Mismatch) {
            m_done = true;
            return;
        }
        auto const j = static_cast<size_t>(m_depth);
        switch (m_mode) {
            case Mode::Explore: {
                if (res.outcome == Outcome::Converged || res.outcome == Outcome::Ended) {
                    succeed(m_pending, res.outcome == Outcome::Converged);
                    return;
                }
                Eval e;
                e.c = m_pending;
                e.reached = res.outcome == Outcome::Survived;
                e.error = res.error >= 0 ? res.error : 0.0;
                e.deathFrame = res.frame;
                m_stages[j].evals.push_back(e);
                break;
            }
            case Mode::BuildSlot: {
                if (res.outcome == Outcome::Survived) {
                    auto& nx = m_stages[j + 1];
                    nx.slot = m_buildSlot;
                    nx.slotFrame = m_buildFrame;
                    m_depth = static_cast<int>(j + 1);
                    enter(j + 1);
                } else {
                    // can't happen when the game replays the same way; treat it as that shift failing
                    m_buildFailed = true;
                }
                break;
            }
            case Mode::Final: {
                if (res.outcome != Outcome::Died) {
                    succeed(m_pending, res.outcome == Outcome::Converged);
                    return;
                }
                break;
            }
        }
        decide();
    }

private:
    struct Eval {
        int c = 0;
        bool reached = false;
        double error = 0.0;
        int64_t deathFrame = 0;
    };
    struct Stage {
        int slot = 0;
        int64_t slotFrame = 0;
        int lo = 0, hi = 0;
        bool empty = false;
        std::vector<Eval> evals;
        int phase = 0;
        int center = 0, dir = 0, cursor = 0;
        std::vector<int> order;     // survivors, closest first
        size_t tried = 0;
        bool explored = false;
    };
    enum class Mode { Explore, BuildSlot, Final };

    Params m_p;
    std::vector<Stage> m_stages;
    std::vector<int> m_chosen;
    int m_depth = 0;
    Mode m_mode = Mode::Explore;
    int m_pending = 0;
    int m_buildSlot = 0;
    int64_t m_buildFrame = 0;
    bool m_buildFailed = false;
    size_t m_finalTried = 0;
    int m_replays = 0;
    bool m_done = false, m_found = false, m_exact = false;
    std::vector<int> m_result;

    int clickShift() const { return static_cast<int>(m_p.click.frame - m_p.clickFrame); }

    int prior(size_t j) const {
        if (j < m_p.prior.size()) return m_p.prior[j];
        return j == 0 ? clickShift() : m_chosen[j - 1];
    }

    std::vector<Move> moves(int depth, int c) const {
        std::vector<Move> out;
        out.push_back(m_p.click);
        out.insert(out.end(), m_p.carried.begin(), m_p.carried.end());
        for (int k = 0; k <= depth; ++k) {
            int const shift = k == depth ? c : m_chosen[static_cast<size_t>(k)];
            if (shift == 0) continue;
            auto const& f = m_p.follows[static_cast<size_t>(k)];
            out.push_back({f.input, f.frame + shift});
            if (f.carry != SIZE_MAX) out.push_back({f.carry, f.carryFrame + shift});
        }
        return out;
    }

    int64_t affected(std::vector<Move> const& mv) const {
        int64_t last = std::max({m_p.clickFrame, m_p.click.frame, m_p.carriedUntil});
        for (auto const& m : mv) {
            last = std::max(last, m.frame);
            for (auto const& f : m_p.follows) {
                if (f.input == m.input) last = std::max(last, f.frame);
                if (f.carry == m.input) last = std::max(last, f.carryFrame);
            }
        }
        return last;
    }

    int64_t evalFrame(int depth, int c, std::vector<Move> const& mv) const {
        auto const j = static_cast<size_t>(depth);
        int64_t e;
        if (j + 1 < m_p.follows.size()) {
            // where the next follow could come first: the state it has to work with
            e = std::max(m_p.follows[j].frame + c + 1, m_p.follows[j + 1].frame - m_p.range);
        } else {
            e = affected(mv) + m_p.settle;
        }
        return std::min(e, m_p.end);
    }

    void enter(size_t j) {
        auto& st = m_stages[j];
        auto const& f = m_p.follows[j];
        st.evals.clear();
        st.order.clear();
        st.tried = 0;
        st.phase = 0;
        st.explored = false;
        int64_t minF = std::max(f.minFrame, st.slotFrame);
        if (f.prevMoved == -2) minF = std::max(minF, m_p.click.frame + 1);
        else if (f.prevMoved >= 0) {
            auto const p = static_cast<size_t>(f.prevMoved);
            auto const& pf = m_p.follows[p];
            minF = std::max(minF, (f.afterCarry ? pf.carryFrame : pf.frame) + m_chosen[p] + 1);
        }
        int64_t const lo = std::max<int64_t>(-m_p.range, minF - f.frame);
        int64_t const hi = std::min<int64_t>(m_p.range, f.maxFrame - f.frame);
        st.empty = lo > hi;
        st.lo = static_cast<int>(std::clamp<int64_t>(lo, -m_p.range, m_p.range));
        st.hi = static_cast<int>(std::clamp<int64_t>(hi, -m_p.range, m_p.range));
        st.center = st.empty ? 0 : std::clamp(prior(j), st.lo, st.hi);
        m_mode = Mode::Explore;
    }

    Eval const* evalOf(Stage const& st, int c) const {
        for (auto const& e : st.evals) {
            if (e.c == c) return &e;
        }
        return nullptr;
    }

    static bool better(Eval const& a, Eval const& b) {
        if (a.reached != b.reached) return a.reached;
        if (a.reached) return a.error < b.error - 1e-12;
        return a.deathFrame > b.deathFrame;
    }

    /// The next shift to try for the current stage (nullopt: explored).
    std::optional<int> nextCandidate(Stage& st) const {
        if (st.empty) return std::nullopt;
        auto inRange = [&](int c) { return c >= st.lo && c <= st.hi; };
        auto fresh = [&](int c) { return inRange(c) && !evalOf(st, c); };
        while (true) {
            switch (st.phase) {
                case 0:
                    if (fresh(st.center)) return st.center;
                    st.phase = 1;
                    if (auto const* mid = evalOf(st, st.center); mid && mid->reached && mid->error <= m_p.goodError) {
                        st.phase = 4;   // the guess is already close enough
                    }
                    break;
                case 1:
                    if (fresh(st.center - 1)) return st.center - 1;
                    if (fresh(st.center + 1)) return st.center + 1;
                    {
                        auto const* mid = evalOf(st, st.center);
                        auto const* left = evalOf(st, st.center - 1);
                        auto const* right = evalOf(st, st.center + 1);
                        Eval const* best = mid;
                        st.dir = 0;
                        if (left && (!best || better(*left, *best))) { best = left; st.dir = -1; }
                        if (right && (!best || better(*right, *best))) { best = right; st.dir = 1; }
                        st.cursor = st.center + st.dir;
                    }
                    st.phase = st.dir == 0 ? 3 : 2;
                    break;
                case 2: {
                    // keep walking while it gets closer
                    int const nextC = st.cursor + st.dir;
                    auto const* here = evalOf(st, st.cursor);
                    auto const* there = evalOf(st, nextC);
                    if (there) {
                        if (here && better(*there, *here)) {
                            st.cursor = nextC;
                            break;
                        }
                        st.phase = 3;
                        break;
                    }
                    if (fresh(nextC)) return nextC;
                    st.phase = 3;
                    break;
                }
                case 3:
                    st.phase = 4;
                    if (fresh(0)) return 0;   // the input on its own frame
                    break;
                default:
                    return std::nullopt;
            }
        }
    }

    void succeed(int c, bool exact) {
        auto const j = static_cast<size_t>(m_depth);
        m_result = m_chosen;
        m_result[j] = c;
        for (size_t k = j + 1; k < m_result.size(); ++k) m_result[k] = 0;
        bool const any = std::any_of(m_result.begin(), m_result.end(), [](int v) { return v != 0; });
        m_found = !m_p.needChange || any;
        if (m_found && m_p.needChange && !exact) {
            // it survived anyway: new timings are only worth it if they bring the player clearly closer
            // (some offsets no timing can undo, a position that snapped differently on landing...)
            auto const& st = m_stages[j];
            auto const* mine = evalOf(st, c);
            auto const* zero = evalOf(st, 0);
            if (mine && mine->error > m_p.goodError &&
                (!zero || !zero->reached || mine->error > 0.5 * zero->error)) {
                m_found = false;
            }
        }
        m_exact = exact;
        m_done = true;
    }

    /// Stage j had nothing that works: try the next closest shift one stage back.
    void backtrack() {
        while (true) {
            if (m_depth == 0) {
                m_done = true;
                return;
            }
            --m_depth;
            if (choose(static_cast<size_t>(m_depth))) return;
        }
    }

    /// Take the next alternative of stage j and set up stage j + 1. false = none left.
    bool choose(size_t j) {
        auto& st = m_stages[j];
        size_t const limit = std::min(st.order.size(), static_cast<size_t>(std::max(1, m_p.alternatives)));
        if (st.tried >= limit) return false;
        m_chosen[j] = st.order[st.tried++];
        auto& nx = m_stages[j + 1];
        int64_t const want = std::max(st.slotFrame, m_p.follows[j + 1].frame - m_p.range);
        int const slot = m_p.firstSlot + static_cast<int>(j);
        if (m_p.slots && want - st.slotFrame >= m_p.minSlotGap && slot < m_p.maxSlots) {
            m_mode = Mode::BuildSlot;
            m_buildSlot = slot;
            m_buildFrame = want;
            m_buildFailed = false;
        } else {
            nx.slot = st.slot;
            nx.slotFrame = st.slotFrame;
            m_depth = static_cast<int>(j + 1);
            enter(j + 1);
        }
        return true;
    }

    void decide() {
        while (!m_done) {
            if (m_replays >= m_p.maxReplays) {
                m_done = true;
                return;
            }
            auto const j = static_cast<size_t>(m_depth);
            auto& st = m_stages[j];
            if (m_mode == Mode::BuildSlot) {
                if (!m_buildFailed) return;   // the slot replay runs next
                // the chosen shift died on the way: next alternative
                m_buildFailed = false;
                if (!choose(j)) backtrack();
                continue;
            }
            if (m_mode == Mode::Final) {
                if (m_finalTried < std::min(st.order.size(), static_cast<size_t>(std::max(1, m_p.alternatives)))) {
                    m_pending = st.order[m_finalTried++];
                    return;
                }
                backtrack();
                continue;
            }
            // exploring stage j
            if (auto c = nextCandidate(st)) {
                m_pending = *c;
                return;
            }
            // explored: survivors, closest first
            std::vector<Eval const*> ok;
            for (auto const& e : st.evals) {
                if (e.reached) ok.push_back(&e);
            }
            std::stable_sort(ok.begin(), ok.end(), [](Eval const* a, Eval const* b) { return a->error < b->error; });
            st.order.clear();
            for (auto const* e : ok) st.order.push_back(e->c);
            st.tried = 0;
            if (j + 1 < m_stages.size()) {
                if (!choose(j)) backtrack();
                continue;
            }
            m_mode = Mode::Final;
            m_finalTried = 0;
        }
    }
};

// ------------------------------------------------------------------ setup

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
    if (m_targets.empty()) m_finished = true;
}

WindowProbe::~WindowProbe() {
    if (m_plan) m_plan.destroy();
}

void WindowProbe::buildTargets() {
    auto const& in = m_inputs;
    size_t const n = in.size();
    auto const& s = m_settings;

    // cleanAfter[j]: every button is up after all inputs on m_frames[j] are applied
    {
        std::map<int, bool> held;
        int heldCount = 0;
        for (size_t i = 0; i < n; ++i) {
            bool& h = held[keyOf(in[i])];
            if (in[i].down && !h) { h = true; ++heldCount; }
            else if (!in[i].down && h) { h = false; --heldCount; }
            if (i + 1 == n || in[i + 1].frame != in[i].frame) {
                m_frames.push_back(in[i].frame);
                m_cleanAfter.push_back(heldCount == 0);
            }
        }
    }

    for (size_t i = 0; i < n; ++i) {
        auto const& c = in[i];
        if (!c.down && !s.releases) continue;
        int const key = keyOf(c);

        // the click can't cross the neighbouring inputs of the same button
        int64_t earliest = 0, latest = kNever;
        for (size_t k = i; k-- > 0;) {
            if (keyOf(in[k]) == key) { earliest = std::min(in[k].frame + 1, c.frame); break; }
        }
        Target t;
        for (size_t k = i + 1; k < n; ++k) {
            if (keyOf(in[k]) != key) continue;
            if (c.down && !in[k].down && in[k].frame - c.frame < s.tapFrames) {
                // a tap: its release comes along, and that one can't cross the next press
                t.carry = k;
                t.carryFrame = in[k].frame;
                int64_t const hold = in[k].frame - c.frame;
                for (size_t q = k + 1; q < n; ++q) {
                    if (keyOf(in[q]) == key) { latest = std::max(in[q].frame - 1 - hold, c.frame); break; }
                }
            } else {
                latest = std::max(in[k].frame - 1, c.frame);
            }
            break;
        }

        t.input = i;
        t.frame = c.frame;
        t.lo = std::max({c.frame - s.maxShift, earliest, int64_t{0}});
        t.hi = std::min(c.frame + s.maxShift, latest);
        t.end = t.hi + s.horizon;
        int follow = 0;
        for (size_t k = i + 1; k < n && follow < s.followInputs; ++k) {
            if (in[k].frame <= c.frame || k == t.carry) continue;
            t.end = std::max(t.end, in[k].frame + 30);
            ++follow;
        }
        t.end = std::min(t.end, t.hi + s.maxHorizon);
        t.driftEnd = t.end + std::max(0, s.driftHorizon);
        t.skip = c.frame < s.onlyFrom || c.frame >= s.onlyTo;
        m_targets.push_back(std::move(t));
        m_baselineLimit = std::max(m_baselineLimit, m_targets.back().driftEnd + 1);
    }
}

std::vector<std::pair<size_t, size_t>> WindowProbe::spamCandidates() const {
    auto const& in = m_inputs;
    int const gap = m_settings.spamGap;
    std::map<int, std::vector<size_t>> byKey;
    for (size_t i = 0; i < in.size(); ++i) if (in[i].button == 1) byKey[keyOf(in[i])].push_back(i);
    std::vector<std::pair<size_t, size_t>> out;
    for (auto const& [key, idx] : byKey) {
        for (size_t k = 0; k + 1 < idx.size(); ++k) {
            auto const &a = in[idx[k]], &b = in[idx[k + 1]];
            if (a.down == b.down || b.frame - a.frame >= gap) continue;
            int64_t const before = k > 0 ? a.frame - in[idx[k - 1]].frame : kNever;
            int64_t const after = k + 2 < idx.size() ? in[idx[k + 2]].frame - b.frame : kNever;
            if (std::min(before, after) >= gap) continue;   // a lone quick tap is a click, not spam
            out.emplace_back(idx[k], idx[k + 1]);
        }
    }
    std::sort(out.begin(), out.end(), [&](auto const& x, auto const& y) { return in[x.first].frame < in[y.first].frame; });
    return out;
}

int64_t WindowProbe::thinCleanBefore(int64_t limit) const {
    auto const& in = m_inputs;
    size_t const n = in.size();
    std::map<int, bool> held;
    int count = 0;
    int64_t clean = n == 0 || in[0].frame >= limit ? limit : in[0].frame;
    size_t i = 0;
    while (i < n && in[i].frame < limit) {
        int64_t const g = in[i].frame;
        for (; i < n && in[i].frame == g; ++i) {
            if (i < m_dropMask.size() && m_dropMask[i]) continue;
            bool& h = held[keyOf(in[i])];
            if (in[i].down && !h) { h = true; ++count; }
            else if (!in[i].down && h) { h = false; --count; }
        }
        if (count == 0) clean = i < n && in[i].frame < limit ? in[i].frame : limit;
    }
    return clean;
}

bool WindowProbe::heldAt(int64_t frame) const {
    // held at the start of `frame` = not clean after the last input frame before it
    auto it = std::lower_bound(m_frames.begin(), m_frames.end(), frame);
    if (it == m_frames.begin()) return false;
    return !m_cleanAfter[static_cast<size_t>(it - m_frames.begin()) - 1];
}

int64_t WindowProbe::cleanSaveAtOrBefore(int64_t limit) const {
    // the latest frame <= limit at whose start nothing is held
    if (limit <= 0) return 0;
    auto it = std::lower_bound(m_frames.begin(), m_frames.end(), limit);  // first distinct frame >= limit
    if (it == m_frames.begin()) return limit;                            // no input before it
    auto j = static_cast<size_t>(it - m_frames.begin()) - 1;             // last distinct frame < limit
    if (m_cleanAfter[j]) return limit;
    while (j > 0) {
        --j;
        if (m_cleanAfter[j]) return m_frames[j + 1];   // clean from m_frames[j] + 1 up to m_frames[j + 1]
    }
    return std::min(limit, m_frames.front());          // before the first input
}

void WindowProbe::planSaves(size_t from) {
    auto const& s = m_settings;
    for (size_t k = from; k < m_targets.size(); ++k) {
        auto& t = m_targets[k];
        if (t.skip || t.measured) continue;
        int64_t const want = std::max<int64_t>(0, t.lo - s.verifyFrames);
        int64_t save = m_heldSaves ? want : cleanSaveAtOrBefore(want);
        if (save < s.minSave) save = 0;   // from a restart
        if (!m_heldSaves && save > 0 && t.lo - save > s.maxLookback) {
            // a button is held for too long before it: replaying that much for each try is too slow
            t.skip = true;
            continue;
        }
        if (!m_heldSaves && save == 0 && t.lo > s.maxLookback) {
            t.skip = true;
            continue;
        }
        t.save = save;
    }
    std::stable_sort(m_targets.begin() + static_cast<std::ptrdiff_t>(from), m_targets.end(),
        [](Target const& a, Target const& b) { return a.save < b.save; });
}

void WindowProbe::fitTargets(int64_t baseEnd, bool died) {
    auto const& s = m_settings;
    for (auto& t : m_targets) {
        if (t.skip) continue;
        if (died) {
            // the player is dead at the start of baseEnd: the run lasts until baseEnd - 1
            int64_t const last = baseEnd - 1;
            // a run out of line that lasts about as long as the macro's own (but for the last
            // minSurvive frames) dies to the same thing: that isn't the click's doing
            t.driftEnd = std::min(t.driftEnd, std::max(t.end, last - s.minSurvive));
            if (t.end > last) {
                if (last >= t.hi + s.minSurvive) {
                    t.end = last;
                    t.shortened = true;
                } else {
                    t.skip = true;
                }
            }
        } else if (t.frame >= baseEnd) {
            t.skip = true;   // the level ended before it
        }
    }
}

// ------------------------------------------------------------------ executor

WindowProbe::ReplayAwaiter WindowProbe::replay(Replay r) {
    m_replay = std::move(r);
    m_replayActive = true;
    m_replayStarted = false;
    return ReplayAwaiter{this};
}

bool WindowProbe::fault(std::string message) {
    if (m_error.empty()) m_error = std::move(message);
    m_result.outcome = Outcome::Fault;
    return true;
}

bool WindowProbe::finishReplay(Outcome outcome, int64_t frame) {
    m_result.outcome = outcome;
    m_result.frame = frame;
    return true;
}

void WindowProbe::collect(int64_t frame, std::vector<Move> const& moves, std::vector<size_t> const& drop) {
    m_scratch.clear();
    // the first frame after a restart also takes anything meant for before it
    bool const first = frame == m_startFrame;
    auto it = first ? m_inputs.begin() : std::lower_bound(m_inputs.begin(), m_inputs.end(), frame,
        [](ProbeInput const& a, int64_t f) { return a.frame < f; });
    for (; it != m_inputs.end() && it->frame <= frame; ++it) {
        auto const idx = static_cast<size_t>(it - m_inputs.begin());
        if (idx < m_dropMask.size() && m_dropMask[idx]) continue;
        if (std::find(drop.begin(), drop.end(), idx) != drop.end()) continue;
        bool moved = false;
        for (auto const& m : moves) {
            if (m.input == idx) { moved = true; break; }
        }
        if (!moved) m_scratch.push_back(*it);
    }
    for (auto const& m : moves) {
        if (m.frame != frame && !(first && m.frame < frame)) continue;
        ProbeInput in = m_inputs[m.input];
        in.frame = frame;
        m_scratch.push_back(in);
    }
}

bool WindowProbe::stepReplay(ProbeGame& game) {
    auto const& r = m_replay;
    auto& res = m_result;
    if (!m_replayStarted) {
        m_replayStarted = true;
        res = {};
        m_convergeRun = 0;
        m_replaySaved = false;
        ++m_stats.replays;
        if (r.load == kRestart) {
            if (!game.restart()) return fault("the level could not restart");
            if (m_startFrame < 0) m_startFrame = game.frame();
            else if (game.frame() != m_startFrame) return fault("the level did not restart from the beginning");
        } else if (r.load >= 0) {
            if (!game.load(r.load)) return fault("the game could not go back to a save");
            if (r.loadFrame >= 0 && game.frame() != r.loadFrame) return fault("going back to a save landed on the wrong frame");
        }
    }
    double const tol = m_settings.tolerance;
    int const converge = std::max(1, m_settings.converge);
    while (true) {
        // out of budget before this frame's checks, so each frame is looked at exactly once
        if (m_budget <= 0) return false;
        int64_t const f = game.frame();
        m_progressFrame = f;
        bool const compare = r.ref && (f <= r.verifyUntil || f >= r.convergeFrom || f == r.errorAt);
        Fingerprint fp{};
        if (compare || r.record) fp = game.fingerprint();
        if (r.record) r.record->put(f, fp);
        if (game.dead()) return finishReplay(Outcome::Died, f);
        if (game.finished()) return finishReplay(Outcome::Ended, f);
        if (compare) {
            if (auto ref = r.ref->at(f)) {
                bool const same = fingerprintsMatch(fp, *ref, tol);
                if (f <= r.verifyUntil) {
                    if (!same) return finishReplay(Outcome::Mismatch, f);
                    res.verified = f;
                }
                if (f == r.errorAt) res.error = fingerprintDistance(fp, *ref);
                if (f >= r.convergeFrom) {
                    if (!same) m_convergeRun = 0;
                    else if (++m_convergeRun >= converge) return finishReplay(Outcome::Converged, f);
                }
            }
        }
        if (f == r.saveAt && !m_replaySaved) {
            if (!game.save(r.saveSlot)) return fault("the game could not be saved");
            m_replaySaved = true;
        }
        if (f >= r.stopAt) return finishReplay(Outcome::Survived, f);
        collect(f, r.moves, r.drop);
        if (!game.step(m_scratch)) return fault("the game did not step one frame at a time");
        --m_budget;
        ++m_steps;
    }
}

bool WindowProbe::run(ProbeGame& game, int64_t stepBudget) {
    if (m_finished) return true;
    m_game = &game;
    m_budget = stepBudget;
    if (!m_plan) m_plan = plan().handle;
    while (true) {
        if (m_replayActive) {
            if (!stepReplay(game)) break;   // out of budget: carry on next call
            m_replayActive = false;
        }
        if (m_plan.done()) {
            m_finished = true;
            break;
        }
        m_plan.resume();
        if (m_plan.done() && !m_replayActive) {
            m_finished = true;
            break;
        }
    }
    m_game = nullptr;
    return m_finished;
}

void WindowProbe::noteLoad(bool held, bool exact) {
    if (exact) {
        ++m_stats.exactLoads;
        if (held) ++m_heldExact;
        return;
    }
    ++m_stats.inexactLoads;
    if (!held) return;
    ++m_heldInexact;
    if (m_heldSaves && m_heldInexact >= 3 && m_heldInexact > 2 * m_heldExact) {
        // re-pressing held buttons doesn't put the game back: save only where nothing is held
        m_heldSaves = false;
        m_replan = true;
        m_stats.heldSavesDropped = true;
    }
}

// ------------------------------------------------------------------ the plan

WindowProbe::Plan WindowProbe::plan() {
    auto const& s = m_settings;
    ProbeGame& game = *m_game;   // the same game on every run() call
    m_heldSaves = game.keepsHeldButtons();
    int const maxSlots = std::max(1, game.maxSlots());

    // ---------------------------------------------------------------- 1. the macro's own run
    // (twice when spam is left out: the run of the macro without it is the one measured)
    for (int pass = 0;; ++pass) {
        m_inBaseline = true;
        {
            int64_t const baseFrom = m_steps;
            Replay r;
            r.load = kRestart;
            m_base.reset(0);
            r.record = s.compare ? &m_base : nullptr;
            r.stopAt = m_baselineLimit;
            auto res = co_await replay(std::move(r));
            if (res.outcome == Outcome::Fault) co_return;
            m_stats.baselineFrames = res.frame;
            m_stats.baselineSteps += m_steps - baseFrom;
            bool const died = res.outcome == Outcome::Died;
            // only worth saying when it cuts into a click's horizon (not just into the drift checks)
            int64_t lastEnd = 0;
            for (auto const& t : m_targets) if (!t.skip) lastEnd = std::max(lastEnd, t.end);
            if (died && res.frame - 1 < lastEnd) m_note = "the macro dies by itself at frame " + std::to_string(res.frame);
            fitTargets(res.frame, died);
        }
        m_inBaseline = false;
        if (pass > 0 || !s.thin || !s.compare || s.spamGap <= 0) break;

        // ------------------------------------------------------------ 1b. spam the run doesn't need
        // Each candidate is replayed without it from a save just before; if the run comes straight back
        // in line with the macro's (within the horizon), it did nothing and is left out.
        auto const cands = spamCandidates();
        if (cands.empty()) break;
        m_dropMask.assign(m_inputs.size(), 0);
        m_thinning = true;
        int64_t const thinFrom = m_steps;
        int64_t const baseLast = m_stats.baselineFrames;
        int64_t slotFrame = -1;   // slot 0 holds the run (spam so far left out) at this frame; -1: restart
        size_t dropped = 0;
        for (auto const& [i, j] : cands) {
            if (m_dropMask[i] || m_dropMask[j]) continue;
            int64_t const fi = m_inputs[i].frame, fj = m_inputs[j].frame;
            if (fj + s.converge + 1 >= baseLast) break;   // too near the end to tell
            int64_t const want = std::max<int64_t>(0, fi - 1);
            int64_t at = m_heldSaves ? want : thinCleanBefore(want);
            if (!m_heldSaves && want - at > s.maxLookback) continue;   // held too long before it
            if (at < s.minSave) at = -1;
            if (at > slotFrame) {
                Replay a;
                a.load = slotFrame < 0 ? kRestart : 0;
                a.loadFrame = slotFrame;
                a.stopAt = a.saveAt = at;
                a.saveSlot = 0;
                auto ar = co_await replay(std::move(a));
                if (ar.outcome == Outcome::Fault) co_return;
                if (ar.outcome != Outcome::Survived) break;
                slotFrame = at;
            }
            Replay p;
            p.load = slotFrame < 0 ? kRestart : 0;
            p.loadFrame = slotFrame;
            // compared with the macro's own run from just after it: a load that isn't exact can only
            // keep it from matching (then it stays), never make it match
            p.ref = &m_base;
            p.drop = {i, j};
            p.convergeFrom = fj + 1;
            p.stopAt = std::min(fj + s.horizon, baseLast - 1);
            ++m_stats.thinTries;
            auto pr = co_await replay(std::move(p));
            if (pr.outcome == Outcome::Fault) co_return;
            if (pr.outcome == Outcome::Converged) {
                m_dropMask[i] = m_dropMask[j] = 1;
                dropped += 2;
            }
        }
        m_stats.thinSteps += m_steps - thinFrom;
        m_thinning = false;
        if (dropped == 0) {
            m_dropMask.clear();
            break;
        }
        // the macro without it: its own clicks and its own run
        std::vector<ProbeInput> kept;
        for (size_t k = 0; k < m_inputs.size(); ++k) (m_dropMask[k] ? m_dropped : kept).push_back(m_inputs[k]);
        m_inputs = std::move(kept);
        m_dropMask.clear();
        m_stats.thinned = dropped;
        m_targets.clear();
        m_frames.clear();
        m_cleanAfter.clear();
        m_baselineLimit = 1;
        m_note.clear();
        buildTargets();
        if (m_targets.empty()) co_return;
    }
    planSaves(0);

    // ---------------------------------------------------------------- 2. each click
    m_lineageExact = false;   // at the end of the run: the first click restarts
    bool cleanSinceRestart = false;
    for (m_next = 0; m_next < m_targets.size(); ++m_next) {
        if (m_replan) {
            m_replan = false;
            planSaves(m_next);
        }
        Target& t = m_targets[m_next];
        if (t.skip) continue;
        bool const fromRestart = t.save == 0;
        int64_t const saveFrame = fromRestart ? m_startFrame : t.save;   // where the replays start
        bool const held = !fromRestart && heldAt(saveFrame);
        int const baseSlot = fromRestart ? kRestart : 0;

        // ---- get to the save, on the macro's own run when possible
        bool const resyncAllowed = s.compare && m_canResync && !(m_stats.inexactLoads >= 3 && m_stats.exactLoads == 0)
            && static_cast<double>(m_stats.resyncSteps + saveFrame) <= s.maxRestartFactor * static_cast<double>(std::max<int64_t>(1, m_stats.baselineFrames));
        bool const forced = game.frame() > saveFrame || game.dead() || game.finished();
        if (!fromRestart && (forced || (!m_lineageExact && resyncAllowed))) {
            if (!forced) m_stats.resyncSteps += saveFrame;
            if (!game.restart()) {
                fault("the level could not restart");
                co_return;
            }
            if (game.frame() != m_startFrame) {
                fault("the level did not restart from the beginning");
                co_return;
            }
            m_lineageExact = m_stats.deterministic;
            cleanSinceRestart = true;
        }
        int64_t const advanceFrom = m_steps;
        if (!fromRestart && game.frame() < saveFrame) {
            Replay r;
            r.stopAt = saveFrame;
            if (s.compare && m_lineageExact) {
                r.ref = &m_base;
                r.verifyUntil = saveFrame;
            }
            auto res = co_await replay(std::move(r));
            if (res.outcome == Outcome::Fault) co_return;
            if (res.outcome == Outcome::Mismatch) {
                // the game went another way than on the macro's own run
                if (cleanSinceRestart) {
                    m_stats.deterministic = false;   // even straight from a restart: stop trying to get back
                    m_canResync = false;
                }
                m_lineageExact = false;
                Replay rest;
                rest.stopAt = saveFrame;
                res = co_await replay(std::move(rest));
                if (res.outcome == Outcome::Fault) co_return;
            }
            if (res.outcome == Outcome::Died || res.outcome == Outcome::Ended) {
                // dies (or ends) before this click where the macro's own run did not
                t.skip = true;
                m_lineageExact = false;
                continue;
            }
        }
        m_stats.advanceSteps += m_steps - advanceFrom;
        if (!fromRestart) {
            if (!game.save(0)) {
                fault("the game could not be saved");
                co_return;
            }
        }
        if (fromRestart) ++m_stats.restartSaves;
        else if (held) ++m_stats.heldSaves;
        else ++m_stats.cleanSaves;
        bool const savedOnRun = fromRestart ? m_stats.deterministic : m_lineageExact;

        // ---- what the replays are compared with: 0 the macro's run, 1 a replay of this save, 2 nothing
        int mode = !s.compare ? 2 : (savedOnRun ? 0 : 1);
        bool loadsExact = true;
        while (true) {
            int64_t checkedUntil = saveFrame;   // mode 0: the save replays the macro's run up to here
            t.early = t.late = t.earlyRealign = t.lateRealign = 0;
            t.realign.clear();
            t.aligned = t.drifting = t.realigned = false;
            Reference const* ref = nullptr;
            if (mode == 0) ref = &m_base;
            if (mode >= 1) {
                // the macro from this save: does it survive, and (mode 1) what it looks like
                Replay r;
                r.load = baseSlot;
                r.loadFrame = saveFrame;
                if (mode == 1) {
                    m_local.reset(saveFrame);
                    r.record = &m_local;
                }
                r.stopAt = t.driftEnd;
                int64_t const localFrom = m_steps;
                auto res = co_await replay(std::move(r));
                m_stats.localSteps += m_steps - localFrom;
                if (res.outcome == Outcome::Fault) co_return;
                if (res.outcome == Outcome::Died) t.driftEnd = std::min(t.driftEnd, std::max(t.end, res.frame - 1 - s.minSurvive));
                if (res.outcome == Outcome::Died && res.frame - 1 < t.end) {
                    if (res.frame - 1 >= t.hi + s.minSurvive) {
                        t.end = res.frame - 1;
                        t.shortened = true;
                    } else {
                        t.skip = true;
                        break;
                    }
                }
                if (mode == 1) {
                    ref = &m_local;
                    ++m_stats.localReferences;
                }
            }

            bool mismatch = false;
            bool verifiedOnce = false;
            struct Side {
                bool open = true, plainOpen = true;
                bool inLine = true;   // every try so far came back in line
                bool refineFailed = false;   // a drift on this side couldn't be fixed: don't try further out
                int plain = 0, realign = 0;
                int lastOffset = 0;
                std::vector<int> lastShifts;
                // tries that survive out of line, narrowest first: with nothing else moved (the plain
                // window), and with the next inputs moved by a realign entry that isn't exact
                struct Drift { int a; std::vector<Move> moves; int64_t convergeFrom; };
                std::vector<Drift> plainDrifts, entryDrifts;
                std::vector<int> inLineAt;   // offsets whose plain try came back in line
            } early, late;
            int nextEarly = 1, nextLate = 1;
            bool lateTurn = true;
            auto const& click = m_inputs[t.input];

            while (true) {
                // ---- next offset: +1, -1, +2, -2, ... until each side dies
                // wide enough, and nothing after it changes: more frames wouldn't change the note
                auto enough = [&](Side const& sd, int next) { return s.enoughShift > 0 && sd.inLine && next > s.enoughShift; };
                bool const canEarly = early.open && t.frame - nextEarly >= t.lo && !enough(early, nextEarly);
                bool const canLate = late.open && t.frame + nextLate <= t.hi && !enough(late, nextLate);
                if (!canEarly && !canLate) break;
                bool const goLate = canLate && (!canEarly || lateTurn);
                lateTurn = !goLate;
                int const d = goLate ? nextLate++ : -(nextEarly++);
                Side& side = goLate ? late : early;
                int const a = std::abs(d);
                int64_t const moved = t.frame + d;
                bool const carries = t.carry != SIZE_MAX;
                // the last frame this move touches (the tap's release, moved or not)
                int64_t const touched = std::max({t.frame, moved, carries ? t.carryFrame + std::max(d, 0) : int64_t{0}});

                Replay p;
                p.load = baseSlot;
                p.loadFrame = saveFrame;
                p.moves = {{t.input, moved}};
                if (carries) p.moves.push_back({t.carry, t.carryFrame + d});
                p.ref = ref;
                if (ref) {
                    p.verifyUntil = std::min(t.frame, moved);
                    p.convergeFrom = touched + 1;
                }
                p.stopAt = t.end;
                auto const plainMoves = p.moves;
                // how far out of line it is where the next input of this player comes
                int64_t nextOwn = -1;
                for (size_t k = t.input + 1; k < m_inputs.size(); ++k) {
                    if (k == t.carry) continue;
                    if (m_inputs[k].player2 == click.player2 && m_inputs[k].frame > touched) {
                        nextOwn = m_inputs[k].frame;
                        break;
                    }
                }
                if (ref) p.errorAt = nextOwn > 0 && nextOwn < t.end ? nextOwn : t.end;
                int64_t const plainFrom = m_steps;
                auto res = co_await replay(std::move(p));
                m_stats.plainSteps += m_steps - plainFrom;
                if (res.outcome == Outcome::Fault) co_return;
                if (res.outcome == Outcome::Mismatch) {
                    if (mode == 0) noteLoad(held, false);
                    mismatch = true;
                    break;
                }
                if (ref && res.verified >= saveFrame && !verifiedOnce) {
                    verifiedOnce = true;
                    if (mode == 0) noteLoad(held, true);
                }
                // A death or a drift is only the click's doing if the save itself plays the macro's run
                // that far: a load can be off in a way that only shows later (the frames before the click
                // all matched). Check once, the first time it matters, by replaying the save unchanged.
                bool const settled = res.outcome == Outcome::Converged || res.outcome == Outcome::Ended;
                if (mode == 0 && !settled) {
                    int64_t const upTo = res.outcome == Outcome::Died ? res.frame : t.end;
                    if (upTo > checkedUntil) {
                        Replay c;
                        c.load = baseSlot;
                        c.loadFrame = saveFrame;
                        c.ref = ref;
                        c.verifyUntil = upTo;
                        c.stopAt = upTo;
                        int64_t const checkFrom = m_steps;
                        auto cr = co_await replay(std::move(c));
                        m_stats.checkSteps += m_steps - checkFrom;
                        if (cr.outcome == Outcome::Fault) co_return;
                        if (cr.outcome == Outcome::Mismatch || cr.outcome == Outcome::Died) {
                            ++m_stats.lateMismatches;
                            if (verifiedOnce) {   // it was counted as exact
                                --m_stats.exactLoads;
                                if (held) --m_heldExact;
                            }
                            noteLoad(held, false);
                            mismatch = true;
                            break;
                        }
                        checkedUntil = upTo;
                    }
                }

                bool const ok = res.outcome != Outcome::Died;
                bool const inLine = res.outcome == Outcome::Converged || res.outcome == Outcome::Ended;
                // out of line, but by so little where the next input comes that it needs no new timing
                bool const closeEnough = ok && !inLine && res.error >= 0 && res.error <= s.goodError;

                // the same player's next inputs, for realigning
                auto follows = [&](int count) {
                    std::vector<RealignSearch::Follow> out;
                    auto carried = [&](size_t k) {
                        if (k == t.carry) return true;
                        for (auto const& f : out) if (f.carry == k) return true;
                        return false;
                    };
                    for (size_t k = t.input + 1; k < m_inputs.size() && static_cast<int>(out.size()) < count; ++k) {
                        auto const& in = m_inputs[k];
                        if (carried(k) || in.player2 != click.player2 || in.frame <= click.frame) continue;
                        if (in.frame > click.frame + s.maxFollowGap || in.frame >= t.end) break;
                        RealignSearch::Follow f;
                        f.input = k;
                        f.frame = in.frame;
                        f.down = in.down;
                        int const key = keyOf(in);
                        for (size_t q = k; q-- > 0;) {
                            if (keyOf(m_inputs[q]) != key) continue;
                            if (q == t.carry) {   // after the tap's release, wherever that went
                                f.minFrame = t.carryFrame + d + 1;
                                break;
                            }
                            if (q == t.input) f.prevMoved = -2;
                            for (size_t m = 0; m < out.size(); ++m) {
                                if (out[m].input == q) f.prevMoved = static_cast<int>(m);
                                if (out[m].carry == q) {
                                    f.prevMoved = static_cast<int>(m);
                                    f.afterCarry = true;
                                }
                            }
                            if (f.prevMoved == -1) f.minFrame = m_inputs[q].frame + 1;
                            break;
                        }
                        for (size_t q = k + 1; q < m_inputs.size(); ++q) {
                            if (keyOf(m_inputs[q]) != key) continue;
                            if (in.down && !m_inputs[q].down && m_inputs[q].frame - in.frame < s.tapFrames) {
                                // a tap: its release moves with it, up to the next press
                                f.carry = q;
                                f.carryFrame = m_inputs[q].frame;
                                int64_t const hold = m_inputs[q].frame - in.frame;
                                for (size_t r = q + 1; r < m_inputs.size(); ++r) {
                                    if (keyOf(m_inputs[r]) == key) { f.maxFrame = m_inputs[r].frame - 1 - hold; break; }
                                }
                            } else {
                                f.maxFrame = m_inputs[q].frame - 1;
                            }
                            break;
                        }
                        out.push_back(f);
                    }
                    return out;
                };

                bool found = false;
                if (ref && ((!ok && s.realign) || (ok && !inLine && !closeEnough && s.refine && !side.refineFailed))) {
                    auto list = follows(ok ? s.refineInputs : s.realignInputs);
                    // a death before any of them could move can't be helped
                    bool useful = !list.empty();
                    if (!ok && useful) {
                        int const range = a + s.realignSlack;
                        useful = list.front().frame - range < res.frame;
                    }
                    if (useful) {
                        RealignSearch::Params sp;
                        sp.click = {t.input, moved};
                        sp.clickFrame = t.frame;
                        if (carries) {
                            sp.carried.push_back({t.carry, t.carryFrame + d});
                            sp.carriedUntil = touched;
                        }
                        sp.follows = list;
                        sp.baseSlot = baseSlot;
                        sp.baseFrame = saveFrame;
                        sp.firstSlot = 1;
                        sp.maxSlots = maxSlots;
                        sp.slots = mode == 0 || mode == 1;
                        sp.ref = ref;
                        sp.end = t.end;
                        sp.range = a + s.realignSlack;
                        sp.maxReplays = ok ? std::max(4, s.maxReplays / 2) : s.maxReplays;
                        sp.minSlotGap = s.minSlotGap;
                        sp.settle = s.settle;
                        sp.needChange = ok;
                        sp.goodError = s.goodError;
                        if (side.lastOffset != 0) {
                            for (int v : side.lastShifts) {
                                sp.prior.push_back(static_cast<int>(std::lround(static_cast<double>(v) * a / std::abs(side.lastOffset))));
                            }
                        }
                        RealignSearch search(std::move(sp));
                        ++m_stats.searches;
                        int64_t const searchFrom = m_steps;
                        while (!search.done()) {
                            auto sr = co_await replay(search.next());
                            if (sr.outcome == Outcome::Fault) co_return;
                            search.feed(sr);
                        }
                        (ok ? m_stats.refineSteps : m_stats.rescueSteps) += m_steps - searchFrom;
                        if (ok && !search.found()) side.refineFailed = true;
                        if (search.found() && !search.exact()) {
                            side.entryDrifts.push_back({a, search.foundMoves(), search.foundFrom()});
                        }
                        if (search.found()) {
                            found = true;
                            ++m_stats.searchesFound;
                            RealignEntry e;
                            e.offset = d;
                            e.exact = search.exact();
                            auto const& sh = search.shifts();
                            for (size_t k = 0; k < sh.size() && k < list.size(); ++k) {
                                if (sh[k] == 0) continue;
                                e.shifts.push_back({static_cast<int32_t>(list[k].frame), list[k].down, sh[k]});
                            }
                            side.lastOffset = d;
                            side.lastShifts = sh;
                            t.realign.push_back(std::move(e));
                        }
                    }
                }

                if (!ok || !inLine) side.inLine = false;
                if (ok && !inLine) side.plainDrifts.push_back({a, plainMoves, touched + 1});
                if (ok && inLine) side.inLineAt.push_back(a);
                if (ok) {
                    if (side.plainOpen) side.plain = a;
                    side.realign = a;
                    if (inLine) t.aligned = true;
                    else if (ref) t.drifting = true;
                } else {
                    side.plainOpen = false;
                    if (found) {
                        side.realign = a;
                        t.realigned = true;
                    } else {
                        side.open = false;
                    }
                }
            }

            // ---- runs that stay out of line can die later on, so each one is followed further, narrowest
            // first. Which ones die isn't in order (a ship 2 frames off can hit a spike that 1 and 3 miss),
            // so they are all checked up to the first that dies: the plain window ends before it. Realign
            // entries that die further on are dropped (the plain run is what's left at that offset).
            auto driftReplay = [&](Side::Drift const& dr) {
                Replay p;
                p.load = baseSlot;
                p.loadFrame = saveFrame;
                p.moves = dr.moves;
                p.ref = ref;
                if (ref) p.convergeFrom = dr.convergeFrom;
                p.stopAt = t.driftEnd;
                ++m_stats.driftChecks;
                return p;
            };
            // a death is the click's doing only if the save plays the macro's run that far
            auto loadCheck = [&](int64_t upTo) {
                Replay c;
                c.load = baseSlot;
                c.loadFrame = saveFrame;
                c.ref = ref;
                c.verifyUntil = upTo;
                c.stopAt = upTo;
                return c;
            };
            auto loadWasOff = [&]() {
                ++m_stats.lateMismatches;
                if (verifiedOnce) {
                    --m_stats.exactLoads;
                    if (held) --m_heldExact;
                }
                noteLoad(held, false);
                mismatch = true;
            };
            for (Side* sd : {&early, &late}) {
                if (mismatch || t.driftEnd <= t.end) break;
                int const sign = sd == &early ? -1 : 1;
                // plain: up to the first that dies
                for (auto const& dr : sd->plainDrifts) {
                    if (dr.a > sd->plain) break;
                    int64_t const from = m_steps;
                    auto res = co_await replay(driftReplay(dr));
                    m_stats.driftSteps += m_steps - from;
                    if (res.outcome == Outcome::Fault) co_return;
                    if (res.outcome != Outcome::Died) continue;
                    if (mode == 0 && res.frame > checkedUntil) {
                        int64_t const checkFrom = m_steps;
                        auto cr = co_await replay(loadCheck(res.frame));
                        m_stats.checkSteps += m_steps - checkFrom;
                        if (cr.outcome == Outcome::Fault) co_return;
                        if (cr.outcome == Outcome::Mismatch || cr.outcome == Outcome::Died) {
                            loadWasOff();
                            break;
                        }
                        checkedUntil = res.frame;
                    }
                    ++m_stats.driftDeaths;
                    sd->plain = dr.a - 1;
                    break;
                }
                if (mismatch) break;
                // with the next inputs moved: each offset survives as it is, comes back in line, or has a
                // realign entry that lives on
                int r = 0;
                for (int b = 1; b <= sd->realign && !mismatch; ++b) {
                    bool good = b <= sd->plain || std::find(sd->inLineAt.begin(), sd->inLineAt.end(), b) != sd->inLineAt.end();
                    auto const entryAt = [&]() {
                        return std::find_if(t.realign.begin(), t.realign.end(), [&](RealignEntry const& e) { return e.offset == sign * b; });
                    };
                    auto dr = std::find_if(sd->entryDrifts.begin(), sd->entryDrifts.end(), [&](Side::Drift const& x) { return x.a == b; });
                    if (entryAt() != t.realign.end() && dr != sd->entryDrifts.end()) {
                        int64_t const from = m_steps;
                        auto res = co_await replay(driftReplay(*dr));
                        m_stats.driftSteps += m_steps - from;
                        if (res.outcome == Outcome::Fault) co_return;
                        bool died = res.outcome == Outcome::Died;
                        if (died && mode == 0 && res.frame > checkedUntil) {
                            int64_t const checkFrom = m_steps;
                            auto cr = co_await replay(loadCheck(res.frame));
                            m_stats.checkSteps += m_steps - checkFrom;
                            if (cr.outcome == Outcome::Fault) co_return;
                            if (cr.outcome == Outcome::Mismatch || cr.outcome == Outcome::Died) {
                                loadWasOff();
                                break;
                            }
                            checkedUntil = res.frame;
                        }
                        if (died) {
                            ++m_stats.driftDeaths;
                            t.realign.erase(entryAt());
                        } else {
                            good = true;
                        }
                    } else if (entryAt() != t.realign.end()) {
                        good = true;   // exact: back in line
                    }
                    if (!good) break;
                    r = b;
                }
                if (mismatch) break;
                sd->realign = r;
                std::erase_if(t.realign, [&](RealignEntry const& e) { return e.offset * sign > r; });
            }

            if (mismatch) {
                // the save didn't put the game back exactly: compare with a replay of it instead
                loadsExact = false;
                if (mode == 0) mode = 1;
                else mode = 2;
                continue;
            }
            t.early = early.plain;
            t.late = late.plain;
            t.earlyRealign = early.realign;
            t.lateRealign = late.realign;
            t.measured = true;
            if (t.aligned && !t.drifting && !t.realigned) ++m_stats.aligned;
            if (t.drifting) ++m_stats.drifting;
            if (t.realigned) ++m_stats.realigned;
            break;
        }

        // ---- back to the save, so the macro carries on from there
        if (fromRestart) {
            if (!game.restart() || game.frame() != m_startFrame) {
                fault("the level could not restart");
                co_return;
            }
            m_lineageExact = m_stats.deterministic;
            cleanSinceRestart = true;
        } else {
            if (!game.load(0)) {
                fault("the game could not go back to a save");
                co_return;
            }
            if (game.frame() != saveFrame) {
                fault("going back to a save landed on the wrong frame");
                co_return;
            }
            m_lineageExact = savedOnRun && loadsExact;
            cleanSinceRestart = false;
        }
    }
    if (m_error.empty() && !m_note.empty()) m_error = m_note;
    co_return;
}

// ------------------------------------------------------------------ results

double WindowProbe::progress() const {
    if (m_finished || m_targets.empty()) return 1.0;
    double const base = 0.08;
    if (m_inBaseline) {
        return base * std::clamp(static_cast<double>(m_progressFrame) / static_cast<double>(std::max<int64_t>(1, m_baselineLimit)), 0.0, 1.0);
    }
    return base + (1.0 - base) * static_cast<double>(m_next) / static_cast<double>(m_targets.size());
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
        e.early = t.early;
        e.late = t.late;
        e.earlyRealign = std::max(t.early, t.earlyRealign);
        e.lateRealign = std::max(t.late, t.lateRealign);
        e.realign = t.realign;
        std::sort(e.realign.begin(), e.realign.end(), [](RealignEntry const& a, RealignEntry const& b) { return a.offset < b.offset; });
        set.entries.push_back(std::move(e));
    }
    for (auto const& in : m_dropped) {
        FrameWindowEntry e;
        e.frame = static_cast<double>(in.frame);
        e.player2 = in.player2;
        e.down = in.down;
        e.known = false;
        e.dropped = true;
        set.entries.push_back(std::move(e));
    }
    std::stable_sort(set.entries.begin(), set.entries.end(),
        [](FrameWindowEntry const& a, FrameWindowEntry const& b) { return a.frame < b.frame; });
    return set;
}

} // namespace mc
