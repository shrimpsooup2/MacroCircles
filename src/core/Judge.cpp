#include "Judge.hpp"

#include <algorithm>
#include <cmath>

namespace mc {

int judgementValue(Judgement j) {
    switch (j) {
        case Judgement::Great: return 300;
        case Judgement::Ok: return 100;
        case Judgement::Meh: return 50;
        default: return 0;
    }
}

double JudgeStats::accuracy() const {
    int total = judged();
    if (total == 0) return 1.0;
    return (300.0 * n300 + 100.0 * n100 + 50.0 * n50) / (300.0 * total);
}

std::string JudgeStats::rank() const {
    int total = judged();
    if (total == 0) return "SS";
    double acc = accuracy();
    double ratio300 = static_cast<double>(n300) / total;
    double ratio50 = static_cast<double>(n50) / total;
    if (n300 == total) return "SS";
    if (ratio300 > 0.9 && ratio50 <= 0.01 && nMiss == 0) return "S";
    if ((ratio300 > 0.8 && nMiss == 0) || ratio300 > 0.9) return "A";
    if ((ratio300 > 0.7 && nMiss == 0) || ratio300 > 0.8) return "B";
    if (ratio300 > 0.6 || acc > 0.75) return "C";
    return "D";
}

double JudgeStats::meanOffsetMs() const {
    return offsetCount ? offsetSum / offsetCount * 1000.0 : 0.0;
}

double JudgeStats::unstableRate() const {
    if (offsetCount < 2) return 0.0;
    double mean = offsetSum / offsetCount;
    double var = std::max(0.0, offsetSqSum / offsetCount - mean * mean);
    return std::sqrt(var) * 1000.0 * 10.0;
}

void Session::load(Beatmap const* map, JudgeSettings settings) {
    m_map = map;
    m_settings = settings;
    restart(-1e9);
}

void Session::restart(double fromTime) {
    m_stats = {};
    m_events.clear();
    m_first = 0;
    if (!m_map) {
        m_rt.clear();
        return;
    }
    m_rt.assign(m_map->objects.size(), {});
    for (size_t i = 0; i < m_map->objects.size(); ++i) {
        auto const& o = m_map->objects[i];
        // already past (or mid-slider) when the attempt starts: not playable
        if (o.time + o.w50 < fromTime || (o.isLong() && o.time < fromTime)) {
            m_rt[i].state = ObjectState::Skipped;
        }
    }
    advanceFirst();
}

void Session::advanceFirst() {
    while (m_first < m_rt.size() && (m_rt[m_first].state == ObjectState::Done || m_rt[m_first].state == ObjectState::Skipped)) {
        ++m_first;
    }
}

bool Session::finished() const {
    return m_map && m_first >= m_rt.size();
}

void Session::finalize(size_t i, Judgement j, double time, double offset, bool breakCombo) {
    auto& rt = m_rt[i];
    auto const& o = m_map->objects[i];
    rt.state = ObjectState::Done;
    rt.result = j;
    rt.doneTime = time;

    auto& st = m_stats;
    switch (j) {
        case Judgement::Great: ++st.n300; break;
        case Judgement::Ok: ++st.n100; break;
        case Judgement::Meh: ++st.n50; break;
        default: ++st.nMiss; break;
    }
    if (j == Judgement::Miss || breakCombo) {
        if (breakCombo && j != Judgement::Miss) ++st.sliderBreaks;
        st.combo = 0;
    }
    if (j != Judgement::Miss) {
        if (!breakCombo) ++st.combo;
        st.maxCombo = std::max(st.maxCombo, st.combo);
        int value = judgementValue(j);
        st.score += static_cast<uint64_t>(std::llround(value * (1.0 + std::max(0, st.combo - 1) / 25.0)));
        if (!o.isLong() || rt.head != Judgement::None) {
            double off = o.isLong() ? rt.hitOffset : offset;
            st.offsetSum += off;
            st.offsetSqSum += off * off;
            ++st.offsetCount;
        }
    }
    double hpDelta = 0.0;
    switch (j) {
        case Judgement::Great: hpDelta = 0.02; break;
        case Judgement::Ok: hpDelta = 0.005; break;
        case Judgement::Meh: hpDelta = -0.02; break;
        default: hpDelta = -0.12; break;
    }
    if (hpDelta < 0) hpDelta *= m_settings.hpDrain;
    st.hp = std::clamp(st.hp + hpDelta, 0.0, 1.0);

    m_events.push_back({i, j, time, offset, o.isSlider() ? o.endPosition() : o.pos, false});
    advanceFirst();
}

static Judgement downgrade(Judgement j) {
    switch (j) {
        case Judgement::Great: return Judgement::Ok;
        case Judgement::Ok: return Judgement::Meh;
        case Judgement::Meh: return Judgement::Meh;
        default: return Judgement::Miss;
    }
}

static Judgement grade(double offset, HitObject const& o) {
    double a = std::abs(offset);
    if (a <= o.w300) return Judgement::Great;
    if (a <= o.w100) return Judgement::Ok;
    return Judgement::Meh;
}

bool Session::press(int key, double time, Vec2 pos) {
    if (!m_map) return false;
    // notelock: only the earliest pending object can be hit
    size_t i = m_first;
    while (i < m_rt.size() && m_rt[i].state != ObjectState::Pending) ++i;
    if (i >= m_rt.size()) return false;

    auto const& o = m_map->objects[i];
    double offset = time - o.time;
    if (offset > o.w50) return false;  // update() will turn it into a miss

    if (m_settings.requireAim) {
        float reach = m_map->radius * m_settings.aimLeniency;
        if (distance(pos, o.pos) > reach) return false;
    }

    if (offset < -o.w50) {
        if (offset >= -(o.w50 + m_settings.earlyMissWindow)) {
            finalize(i, Judgement::Miss, time, offset, true);
            return true;
        }
        return false;  // way too early: ignored, like osu!
    }

    Judgement j = grade(offset, o);
    auto& rt = m_rt[i];
    rt.hitOffset = offset;
    if (o.isLong()) {
        rt.state = ObjectState::Holding;
        rt.head = j;
        rt.key = key;
        m_events.push_back({i, j, time, offset, o.pos, true});
    } else {
        finalize(i, j, time, offset, false);
    }
    return true;
}

void Session::release(int key, double time) {
    if (!m_map) return;
    for (size_t i = m_first; i < m_rt.size(); ++i) {
        auto& rt = m_rt[i];
        auto const& o = m_map->objects[i];
        if (o.time - 5.0 > time) break;
        if (rt.state != ObjectState::Holding || rt.key != key) continue;

        double tailOffset = time - o.endTime;
        if (tailOffset < -o.releaseWindow) {
            // let go too early: slider break
            rt.sliderBroken = true;
            finalize(i, downgrade(rt.head), time, rt.hitOffset, true);
        } else if (o.judgeRelease) {
            // real release window known: grade the release too, keep the worse of the two
            Judgement tail = std::abs(tailOffset) <= o.releaseWindow / 2.5 ? Judgement::Great
                           : std::abs(tailOffset) <= o.releaseWindow / 2.5 * 1.75 ? Judgement::Ok
                           : Judgement::Meh;
            Judgement final = static_cast<uint8_t>(tail) > static_cast<uint8_t>(rt.head) ? tail : rt.head;
            finalize(i, final, time, rt.hitOffset, false);
        } else {
            finalize(i, rt.head, time, rt.hitOffset, false);
        }
    }
}

void Session::update(double now, Vec2 cursor) {
    if (!m_map) return;
    for (size_t i = m_first; i < m_rt.size(); ++i) {
        auto& rt = m_rt[i];
        auto const& o = m_map->objects[i];
        if (o.time - o.w50 > now && rt.state == ObjectState::Pending) break;

        if (rt.state == ObjectState::Pending && now > o.time + o.w50) {
            finalize(i, Judgement::Miss, now, now - o.time, true);
            continue;
        }
        if (rt.state != ObjectState::Holding) continue;

        if (o.isSlider() && m_settings.sliderFollow && m_settings.requireAim && now < o.endTime) {
            if (distance(cursor, o.positionAt(now)) > m_map->radius * 2.4f) {
                rt.sliderBroken = true;
                finalize(i, downgrade(rt.head), now, rt.hitOffset, true);
                continue;
            }
        }
        double holdUntil = o.endTime + (o.judgeRelease ? o.releaseWindow : 0.0);
        if (now >= holdUntil) {
            // held all the way; holding past a real release window counts as late
            finalize(i, o.judgeRelease ? downgrade(rt.head) : rt.head, now, rt.hitOffset, false);
        }
    }
}

long long Session::nextPending() const {
    for (size_t i = m_first; i < m_rt.size(); ++i) {
        if (m_rt[i].state == ObjectState::Pending) return static_cast<long long>(i);
    }
    return -1;
}

InputRoute Session::route(Vec2 pos, bool aimGate) const {
    InputRoute r;
    long long i = m_map ? nextPending() : -1;
    if (i < 0) {
        r.forward = !aimGate;
        return r;
    }
    auto const& o = m_map->objects[static_cast<size_t>(i)];
    r.object = i;
    r.button = o.button;
    r.player2 = o.player2;
    r.onTarget = !m_settings.requireAim || distance(pos, o.pos) <= m_map->radius * m_settings.aimLeniency;
    // a note placed on the song with no click behind it must never make the game jump
    r.forward = !o.fromSong && (!aimGate || r.onTarget);
    return r;
}

std::vector<JudgeEvent> Session::takeEvents() {
    std::vector<JudgeEvent> out;
    out.swap(m_events);
    return out;
}

} // namespace mc
