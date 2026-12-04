#include "Beatmap.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <sstream>

namespace mc {

float Vec2::length() const { return std::sqrt(x * x + y * y); }
float distance(Vec2 a, Vec2 b) { return (a - b).length(); }

double HitObject::holdProgress(double t) const {
    if (!isLong() || endTime <= time) return t >= time ? 1.0 : 0.0;
    return std::clamp((t - time) / (endTime - time), 0.0, 1.0);
}

Vec2 HitObject::positionAt(double t) const {
    if (!isSlider() || path.size() < 2 || endTime <= time || pathLength <= 0.f) return pos;
    double progress = std::clamp((t - time) / (endTime - time), 0.0, 1.0) * static_cast<double>(repeats + 1);
    int span = std::min(static_cast<int>(progress), repeats);
    double local = progress - static_cast<double>(span);
    if (span % 2 == 1) local = 1.0 - local;
    float target = static_cast<float>(local) * pathLength;
    auto it = std::lower_bound(pathLengths.begin(), pathLengths.end(), target);
    if (it == pathLengths.begin()) return path.front();
    if (it == pathLengths.end()) return path.back();
    size_t i = static_cast<size_t>(it - pathLengths.begin());
    float seg = pathLengths[i] - pathLengths[i - 1];
    float f = seg > 1e-6f ? (target - pathLengths[i - 1]) / seg : 0.f;
    return path[i - 1] + (path[i] - path[i - 1]) * f;
}

Retime const* HitObject::retimeFor(int frames, bool release) const {
    for (auto const& r : release ? releaseRetime : retime) {
        if (r.offset == frames) return &r;
    }
    return nullptr;
}

Vec2 HitObject::endPosition() const {
    if (!isSlider() || path.empty()) return pos;
    return repeats % 2 == 0 ? path.back() : path.front();
}

double Beatmap::endTime() const {
    double end = 0.0;
    for (auto const& o : objects) end = std::max(end, o.endTime);
    return end;
}

std::string Beatmap::summary() const {
    std::ostringstream ss;
    ss << objects.size() << " notes";
    if (holds || sliders) {
        ss << " (";
        if (holds) ss << holds << " holds";
        if (holds && sliders) ss << ", ";
        if (sliders) ss << sliders << " sliders";
        ss << ")";
    }
    ss << ", layout " << layoutDifficulty;
    if (songNotes) ss << ", " << songNotes << " song notes";
    ss << ". Windows: " << importedWindows << " from frame data, " << estimatedWindows << " estimated";
    if (realignNotes) ss << ", " << realignNotes << " move the next notes when hit off";
    ss << ".";
    if (thinnedInputs) ss << " Left out " << thinnedInputs << " spam inputs the run doesn't need.";
    if (songUsed && bpm > 0) ss << " Song: ~" << static_cast<int>(std::lround(bpm)) << " BPM.";
    return ss.str();
}

double approachTimeForAR(double ar) {
    ar = std::clamp(ar, 0.0, 11.0);
    return ar < 5.0 ? 1.2 + 0.6 * (5.0 - ar) / 5.0 : 1.2 - 0.75 * (ar - 5.0) / 5.0;
}

float radiusForCS(double cs) {
    return static_cast<float>(54.4 - 4.48 * std::clamp(cs, 0.0, 10.0));
}

void windowsForOD(double od, double& w300, double& w100, double& w50) {
    od = std::clamp(od, 0.0, 11.0);
    w300 = (80.0 - 6.0 * od) / 1000.0;
    w100 = (140.0 - 8.0 * od) / 1000.0;
    w50 = (200.0 - 10.0 * od) / 1000.0;
}

namespace {

constexpr float kFieldW = 512.f;
constexpr float kFieldH = 384.f;
constexpr double kPi = 3.14159265358979323846;
constexpr double kTau = 2.0 * kPi;

/// splitmix64: deterministic on every platform (std distributions are not).
struct Rng {
    uint64_t state;
    uint64_t next() {
        uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    double uniform() { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }
    double range(double a, double b) { return a + (b - a) * uniform(); }
    bool chance(double p) { return uniform() < p; }
    int sign() { return chance(0.5) ? 1 : -1; }
};

struct Click {
    int64_t frame = 0;
    double time = 0.0;
    double endTime = 0.0;
    bool hasRelease = false;
    uint8_t button = 1;
    bool player2 = false;
    bool fromSong = false;
    float songStrength = 0.f;
};

Vec2 dirVec(double angle) {
    return {static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle))};
}

double median(std::vector<double> v, double fallback) {
    if (v.empty()) return fallback;
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
    return v[v.size() / 2];
}

/// Distance for a jump, given the time since the previous object ended (distance snapping:
/// more time = further apart), scaled up by loudness and by a strong onset on the note.
double jumpDistance(double gap, float intensity, float accent) {
    double base;
    if (gap < 0.08) base = 30.0 + 40.0 * (gap / 0.08);
    else if (gap > 1.2) base = 150.0;
    else base = 70.0 + 190.0 * (1.0 - std::exp(-(gap - 0.08) / 0.22));
    double f = (0.75 + 0.5 * intensity) * (1.0 + 0.25 * accent);
    return std::min(base * f, 320.0);
}

std::vector<Click> extractClicks(Macro const& macro, GeneratorSettings const& s) {
    double fps = macro.fps > 0 ? macro.fps : 240.0;
    std::vector<Click> clicks;
    std::map<int, size_t> open;  // (button, player) -> index of the held click
    for (auto const& in : macro.inputs) {
        if (in.player2 && !s.includePlayer2) continue;
        if (in.button != 1 && !s.includeMoveButtons) continue;
        int key = in.button * 2 + (in.player2 ? 1 : 0);
        double t = static_cast<double>(in.frame) / fps;
        if (in.down) {
            if (open.contains(key)) continue;  // already held
            Click c;
            c.frame = in.frame;
            c.time = c.endTime = t;
            c.button = in.button;
            c.player2 = in.player2;
            clicks.push_back(c);
            open[key] = clicks.size() - 1;
        } else if (auto it = open.find(key); it != open.end()) {
            clicks[it->second].endTime = t;
            clicks[it->second].hasRelease = true;
            open.erase(it);
        }
    }
    std::stable_sort(clicks.begin(), clicks.end(), [](Click const& a, Click const& b) { return a.time < b.time; });

    // same-frame presses (dual mode, 2-player, left+jump) become one note
    double mergeWindow = std::max(s.mergeSeconds, 0.5 / fps);
    std::vector<Click> merged;
    for (auto const& c : clicks) {
        if (!merged.empty() && c.time - merged.back().time <= mergeWindow) {
            auto& m = merged.back();
            if (c.endTime > m.endTime) {
                m.endTime = c.endTime;
                m.hasRelease = c.hasRelease;
            }
            continue;
        }
        merged.push_back(c);
    }
    return merged;
}

void addSongNotes(std::vector<Click>& clicks, SongAnalysis const& song, GeneratorSettings const& s, double fps) {
    if (clicks.empty()) return;
    double last = 0.0;
    for (auto const& c : clicks) last = std::max(last, c.endTime);

    std::vector<Click> extra;
    for (auto const& onset : song.onsets) {
        if (onset.strength < s.songNoteMinStrength) continue;
        double t = onset.time - s.songOffset;
        if (t < 0.5 || t > last + 1.0) continue;
        bool blocked = false;
        auto it = std::lower_bound(clicks.begin(), clicks.end(), t - 5.0, [](Click const& c, double v) { return c.time < v; });
        for (; it != clicks.end() && it->time <= t + s.songNoteMinGap; ++it) {
            bool hold = it->hasRelease && it->endTime - it->time >= s.holdMinDuration;
            double end = hold ? it->endTime : it->time;
            if (t >= it->time - s.songNoteMinGap && t <= end + s.songNoteMinGap) { blocked = true; break; }
        }
        if (!blocked && !extra.empty() && t - extra.back().time < s.songNoteMinGap) blocked = true;
        if (blocked) continue;
        Click c;
        c.time = c.endTime = t;
        c.frame = static_cast<int64_t>(std::llround(t * fps));
        c.fromSong = true;
        c.songStrength = onset.strength;
        extra.push_back(c);
    }
    clicks.insert(clicks.end(), extra.begin(), extra.end());
    std::stable_sort(clicks.begin(), clicks.end(), [](Click const& a, Click const& b) { return a.time < b.time; });
}

/// Rough frame window for a click with no frame data: inputs that are crammed between
/// other inputs are usually tight (spam, wave), isolated ones usually forgiving.
double estimateWindowSeconds(std::vector<Click> const& clicks, size_t i, double fps) {
    auto const& c = clicks[i];
    double gapPrev = 1.0, gapNext = 1.0;
    if (i > 0) {
        auto const& p = clicks[i - 1];
        double prevAction = p.hasRelease && p.endTime < c.time ? p.endTime : p.time;
        gapPrev = c.time - prevAction;
    }
    if (i + 1 < clicks.size()) gapNext = clicks[i + 1].time - c.time;
    double gap = std::min(gapPrev, gapNext);
    return std::clamp(0.33 * gap, 1.0 / fps, 0.1);
}

} // namespace

double mapWindow300(double windowSeconds, GeneratorSettings const& s) {
    double lo = std::min(s.min300, s.max300), hi = std::max(s.min300, s.max300);
    if (s.windowMapping == WindowMapping::Linear) return std::clamp(windowSeconds * 0.5 * s.windowScale, lo, hi);
    double frames240 = std::max(1.0, windowSeconds * 240.0);
    double ref = std::max(2.0, s.windowRefFrames);
    double t = std::clamp(std::log2(frames240) / std::log2(ref), 0.0, 1.0);
    return lo + (hi - lo) * t;
}

Beatmap generateBeatmap(Macro const& macro, FrameWindowSet const* windows, SongAnalysis const* song, GeneratorSettings const& s) {
    Beatmap map;
    double fps = macro.fps > 0 ? macro.fps : 240.0;
    bool useSong = s.useSong && song && song->valid;
    bool tempo = useSong && song->hasTempo();
    map.songUsed = useSong;
    map.radius = radiusForCS(s.circleSize);
    if (tempo) {
        map.bpm = song->bpm;
        map.beatOffset = song->beatOffset - s.songOffset;
        map.downbeatIndex = song->downbeatIndex;
    }

    // ---------------------------------------------------------------- notes
    // inputs the measuring found the run doesn't need (bot spam on wave / ship): left out
    Macro thinned;
    Macro const* src = &macro;
    if (windows && s.useFrameWindows && windows->fps > 0) {
        std::vector<FrameWindowEntry const*> drops;
        for (auto const& e : windows->entries) if (e.dropped) drops.push_back(&e);
        if (!drops.empty()) {
            thinned = macro;
            double const half = 0.5 / windows->fps;
            std::erase_if(thinned.inputs, [&](MacroInput const& in) {
                if (in.button != 1) return false;
                double const t = static_cast<double>(in.frame) / fps;
                for (auto const* e : drops) {
                    if (e->down == in.down && e->player2 == in.player2 && std::abs(e->frame / windows->fps - t) < half) return true;
                }
                return false;
            });
            map.thinnedInputs = macro.inputs.size() - thinned.inputs.size();
            src = &thinned;
        }
    }
    auto clicks = extractClicks(*src, s);
    if (useSong && s.songNotes) addSongNotes(clicks, *song, s, fps);
    if (clicks.empty()) return map;

    std::vector<double> deltas;
    for (size_t i = 1; i < clicks.size(); ++i) deltas.push_back(clicks[i].time - clicks[i - 1].time);
    double medianDelta = std::clamp(median(deltas, 0.4), 0.08, 2.0);
    double beatLen = tempo ? song->beatLength() : std::clamp(medianDelta * 2.0, 0.3, 0.8);

    map.approachTime = approachTimeForAR(s.approachRate);
    if (tempo && s.beatSnapApproach) {
        double beats = std::max(1.0, std::round(map.approachTime / beatLen));
        map.approachTime = std::clamp(beats * beatLen, 0.35, 1.8);
    }
    map.fadeInTime = std::min(0.4, map.approachTime * 0.66);

    double windowFps = windows && windows->fps > 0 ? windows->fps : fps;
    double tolerance = 1.5 / std::min(fps, windowFps);
    double od300, od100, od50;
    windowsForOD(s.overallDifficulty, od300, od100, od50);
    auto scaled300 = [&](double windowSeconds) { return mapWindow300(windowSeconds, s); };

    // Auto holds: slider or hold circle, chosen per hold like a mapper would. A slider needs
    // time to travel and suits a sound that is held; a hold circle suits short holds, releases
    // off the beat and busy parts. Runs of holds (ship, wave) keep the same kind.
    double prevHoldEnd = -1e9;
    bool prevHoldSlider = false;
    auto autoSlider = [&](Click const& c) {
        double dur = c.endTime - c.time;
        double beats = dur / beatLen;
        if (dur < 0.2 || beats < 0.5) return false;          // a slider this short is a stub
        if (beats >= 2.0) return true;                       // long holds always travel
        double score = std::clamp((beats - 0.75) * 1.6, -1.5, 1.5);
        if (useSong) {
            double st = c.time + s.songOffset, en = c.endTime + s.songOffset;
            if (tempo) {
                // released on the half-beat grid: reads as a slider length
                double half = song->beatPosition(en) * 2.0;
                double off = std::abs(half - std::round(half)) * beatLen / 2.0;
                score += off <= 0.035 ? 0.4 : -0.2;
            }
            // a held sound (few new attacks during the hold) wants a slider
            score += std::clamp((0.2 - song->envelopeMean(st + 0.06, en - 0.02)) * 3.0, -0.6, 0.6);
            // louder parts get more movement
            score += (song->intensityAt(st) - 0.5) * 0.8;
        }
        if (c.time - prevHoldEnd < 2.0 * beatLen) score += prevHoldSlider ? 0.5 : -0.5;
        return score > 0.0;
    };

    auto& objs = map.objects;
    objs.reserve(clicks.size());
    std::vector<FrameWindowEntry const*> headEntries(clicks.size(), nullptr), endEntries(clicks.size(), nullptr);
    for (size_t i = 0; i < clicks.size(); ++i) {
        auto const& c = clicks[i];
        HitObject o;
        o.time = c.time;
        o.frame = c.frame;
        o.button = c.button;
        o.player2 = c.player2;
        o.fromSong = c.fromSong;
        bool held = !c.fromSong && c.hasRelease && (c.endTime - c.time) >= s.holdMinDuration;
        if (held) {
            bool slider = s.holdStyle == HoldStyle::Slider || (s.holdStyle == HoldStyle::Auto && autoSlider(c));
            if (slider) o.kind = ObjectKind::Slider;
            else if (s.holdStyle != HoldStyle::Tap) o.kind = ObjectKind::Hold;
            if (o.isLong()) {
                prevHoldEnd = c.endTime;
                prevHoldSlider = slider;
            }
        }
        o.endTime = o.isLong() ? c.endTime : c.time;

        // ---- hit windows from the click's frame window
        std::optional<double> frames;
        if (c.fromSong) {
            o.windowSource = WindowSource::Song;
        } else if (s.useFrameWindows && windows) {
            if (auto const* e = windows->lookupEntry(c.time, true, c.player2, tolerance)) {
                frames = e->window;
                headEntries[i] = e;
                o.windowSource = WindowSource::Imported;
                o.windowFps = windowFps;
                ++map.importedWindows;
            }
        }
        if (!frames && !c.fromSong && s.estimateMissingWindows) {
            frames = estimateWindowSeconds(clicks, i, fps) * fps;
            o.windowSource = WindowSource::Estimated;
            o.windowFps = fps;
            ++map.estimatedWindows;
        }
        if (frames) {
            o.frameWindow = *frames;
            auto const* e = headEntries[i];
            if (e && e->hasSides()) {
                // measured: each side gets its own windows (a click that can be 6 frames late but
                // 0 early is judged that way), as if it were a window that wide both ways
                o.earlyFrames = static_cast<int>(std::lround(e->early * 240.0 / o.windowFps));
                o.lateFrames = static_cast<int>(std::lround(e->late * 240.0 / o.windowFps));
                o.w300 = scaled300((2.0 * e->early + 1.0) / o.windowFps);
                o.w300Late = scaled300((2.0 * e->late + 1.0) / o.windowFps);
                o.w100Late = o.w300Late * 1.75;
                o.w50Late = o.w300Late * 2.5;
            } else {
                o.w300 = scaled300(*frames / o.windowFps);
            }
            o.w100 = o.w300 * 1.75;
            o.w50 = o.w300 * 2.5;
        } else {
            if (!c.fromSong) o.windowSource = WindowSource::Fixed;
            o.w300 = od300;
            o.w100 = od100;
            o.w50 = od50;
        }

        if (o.isLong()) {
            ++(o.isSlider() ? map.sliders : map.holds);
            FrameWindowEntry const* rel = nullptr;
            if (s.useFrameWindows && windows) rel = windows->lookupEntry(c.endTime, false, c.player2, tolerance);
            if (rel) {
                endEntries[i] = rel;
                o.judgeRelease = true;
                if (rel->hasSides()) {
                    o.releaseWindow = scaled300((2.0 * rel->early + 1.0) / windowFps) * 2.5;
                    o.releaseWindowLate = scaled300((2.0 * rel->late + 1.0) / windowFps) * 2.5;
                } else {
                    o.releaseWindow = scaled300(rel->window / windowFps) * 2.5;
                }
            } else {
                o.releaseWindow = std::max(o.w50, 0.12);
            }
        }
        if (c.fromSong) ++map.songNotes;

        if (useSong) {
            double st = c.time + s.songOffset;
            o.accent = c.fromSong ? c.songStrength : song->onsetStrengthNear(st, 0.06);
            o.intensity = song->intensityAt(st);
            if (tempo) o.beat = song->beatPosition(st);
        }
        objs.push_back(std::move(o));
    }

    // ---------------------------------------------------------------- realign tables
    // A measured click that lands off moves the same player's next inputs; find the notes those
    // inputs became (by time), so the judge can move them while playing.
    if (s.realignNotes && windows) {
        struct Mark {
            double time;
            uint32_t object;
            bool end;
        };
        std::vector<Mark> marks[2];   // per player, sorted by time
        for (size_t i = 0; i < objs.size(); ++i) {
            auto const& o = objs[i];
            if (o.fromSong) continue;
            marks[o.player2 ? 1 : 0].push_back({o.time, static_cast<uint32_t>(i), false});
            if (o.isLong()) marks[o.player2 ? 1 : 0].push_back({o.endTime, static_cast<uint32_t>(i), true});
        }
        for (auto& m : marks) {
            std::stable_sort(m.begin(), m.end(), [](Mark const& a, Mark const& b) { return a.time < b.time; });
        }
        auto find = [&](bool player2, double time, bool end) -> std::optional<uint32_t> {
            auto const& m = marks[player2 ? 1 : 0];
            auto it = std::lower_bound(m.begin(), m.end(), time - tolerance, [](Mark const& a, double t) { return a.time < t; });
            std::optional<uint32_t> best;
            double bestDist = 1e300;
            for (; it != m.end() && it->time <= time + tolerance; ++it) {
                if (it->end != end) continue;
                double dist = std::abs(it->time - time);
                if (dist < bestDist) { bestDist = dist; best = it->object; }
            }
            return best;
        };
        auto build = [&](FrameWindowEntry const* e, size_t self, bool release) {
            std::vector<Retime> out;
            if (!e) return out;
            double const clickTime = release ? objs[self].endTime : objs[self].time;
            for (auto const& r : e->realign) {
                Retime rt;
                rt.offset = static_cast<int>(std::lround(r.offset * 240.0 / windowFps));
                rt.exact = r.exact;
                for (auto const& sh : r.shifts) {
                    double const t = static_cast<double>(sh.frame) / windowFps;
                    if (t <= clickTime - tolerance) continue;
                    auto target = find(objs[self].player2, t, !sh.down);
                    if (!target) continue;
                    rt.shifts.push_back({*target, !sh.down, static_cast<double>(sh.shift) / windowFps});
                }
                if (!rt.shifts.empty()) out.push_back(std::move(rt));
            }
            return out;
        };
        for (size_t i = 0; i < objs.size(); ++i) {
            objs[i].retime = build(headEntries[i], i, false);
            if (objs[i].isLong()) objs[i].releaseRetime = build(endEntries[i], i, true);
            if (!objs[i].retime.empty() || !objs[i].releaseRetime.empty()) ++map.realignNotes;
        }
    }

    // ---------------------------------------------------------------- combos
    {
        int comboLen = 0;
        int color = -1;
        int64_t prevMeasure = 0;
        for (size_t i = 0; i < objs.size(); ++i) {
            auto& o = objs[i];
            bool nc = i == 0;
            double gap = i ? o.time - objs[i - 1].endTime : 0.0;
            if (tempo) {
                // new combo on each measure, like a mapper would
                int64_t m = song->measureIndex(o.time + s.songOffset);
                if (i > 0 && m != prevMeasure && comboLen >= 2) nc = true;
                prevMeasure = m;
                if (gap > 2.5 * beatLen) nc = true;
            } else {
                if (gap > std::max(0.9, 2.5 * medianDelta)) nc = true;
                if (comboLen >= 8) nc = true;
            }
            if (comboLen >= s.maxComboLength) nc = true;
            if (nc) {
                color = (color + 1) % 4;
                comboLen = 0;
            }
            ++comboLen;
            o.newCombo = nc;
            o.comboNumber = comboLen;
            o.comboColor = color;
        }
    }

    // ---------------------------------------------------------------- layout
    // One knob for how hard the aim is: 0 = notes close together on smooth curves,
    // 5 = the default, 10 = wide jumps with sharp angles and fast direction changes.
    double const diff = std::clamp(s.layoutDifficulty, 0.0, 10.0);
    double const sharp = diff / 10.0;
    double const spacingK = std::max(0.05, s.spacing) * (0.35 + 0.13 * diff);
    map.layoutDifficulty = diff;
    Rng rng{s.seed ^ (static_cast<uint64_t>(macro.inputs.size()) * 0x9E3779B97F4A7C15ull) ^ static_cast<uint64_t>(macro.inputs.front().frame)};
    float r = map.radius;
    float margin = r + 6.f;
    auto inBounds = [&](Vec2 p, float m) {
        return p.x >= m && p.x <= kFieldW - m && p.y >= m && p.y <= kFieldH - m;
    };
    auto clampField = [&](Vec2 p) {
        return Vec2{std::clamp(p.x, margin, kFieldW - margin), std::clamp(p.y, margin, kFieldH - margin)};
    };
    // keep jumps from landing on circles that are still on screen
    auto overlapsVisible = [&](Vec2 p, size_t i) {
        double visibleFrom = objs[i].time - map.approachTime - 0.05;
        for (size_t j = i >= 7 ? i - 7 : 0; j + 1 < i; ++j) {
            auto const& o = objs[j];
            if (o.endTime < visibleFrom) continue;
            if (distance(p, o.pos) < 1.8f * r * static_cast<float>(std::min(1.0, spacingK))) return true;
            if (o.isSlider() && distance(p, o.endPosition()) < 1.8f * r) return true;
        }
        // nor back on the head of the slider it follows (the jump is measured from its end)
        if (i > 0 && objs[i - 1].isSlider() && distance(p, objs[i - 1].pos) < 1.8f * r) return true;
        return false;
    };

    double heading = rng.range(0.0, kTau);
    Pattern pattern = Pattern::Flow;
    int patternDir = 1;
    double polygonTurn = kTau / 3.0;
    double streamCurve = 0.2;
    int streamCount = 0;
    double prevDelta = -1.0;

    auto pickPattern = [&](float intensity) {
        double weights[4] = {
            1.6 - 1.2 * sharp,                                  // Flow
            (0.35 + 0.9 * intensity) * (0.3 + 1.4 * sharp),     // Zigzag
            (0.25 + 0.8 * intensity) * (0.3 + 1.2 * sharp),     // Polygon
            (0.2 + 0.2 * intensity) * (0.2 + 1.6 * sharp),      // BackForth
        };
        double total = weights[0] + weights[1] + weights[2] + weights[3];
        double roll = rng.range(0.0, total);
        int k = 0;
        while (k < 3 && roll > weights[k]) roll -= weights[k++];
        pattern = static_cast<Pattern>(k);
        patternDir = rng.sign();
        polygonTurn = kTau / static_cast<double>(3 + static_cast<int>(rng.range(0.0, 3.0)));
    };

    auto buildSlider = [&](HitObject& o) {
        double hold = o.endTime - o.time;
        double velocity = (170.0 + 110.0 * o.intensity) * s.sliderVelocity;
        double total = hold * velocity;
        double maxLen = 210.0 * std::clamp(spacingK, 0.4, 1.6);
        double minLen = std::max(50.0, 1.4 * r);
        int repeats = 0;
        if (total > maxLen) repeats = std::min(12, static_cast<int>(std::ceil(total / maxLen)) - 1);
        double len = std::clamp(total / static_cast<double>(repeats + 1), minLen, maxLen);
        double bend = rng.chance(0.25) ? 0.0 : rng.range(0.15, 0.5) * rng.sign() * (repeats ? 0.6 : 1.0);

        Vec2 p0 = o.pos;
        for (int shrink = 0; shrink < 5; ++shrink) {
            double l = len * std::pow(0.8, shrink);
            double base = heading + rng.range(-0.5, 0.5);
            for (int k = 0; k < 16; ++k) {
                int m = (k + 1) / 2 * (k % 2 ? 1 : -1);
                double h = base + m * 0.4;
                Vec2 d = dirVec(h);
                Vec2 perp{-d.y, d.x};
                Vec2 p2 = p0 + d * static_cast<float>(l);
                Vec2 p1 = (p0 + p2) * 0.5f + perp * static_cast<float>(bend * l);
                int segments = std::max(12, static_cast<int>(l / 5.0));
                std::vector<Vec2> pts;
                pts.reserve(static_cast<size_t>(segments) + 1);
                bool ok = true;
                for (int sIdx = 0; sIdx <= segments && ok; ++sIdx) {
                    float t = static_cast<float>(sIdx) / static_cast<float>(segments);
                    float u = 1.f - t;
                    Vec2 p = p0 * (u * u) + p1 * (2 * u * t) + p2 * (t * t);
                    ok = inBounds(p, r + 2.f);
                    pts.push_back(p);
                }
                if (!ok) continue;
                o.path = std::move(pts);
                o.pathLengths.assign(o.path.size(), 0.f);
                for (size_t q = 1; q < o.path.size(); ++q) {
                    o.pathLengths[q] = o.pathLengths[q - 1] + distance(o.path[q - 1], o.path[q]);
                }
                o.pathLength = o.pathLengths.back();
                o.repeats = repeats;
                // leave the slider in the direction the ball is travelling
                Vec2 tangent = repeats % 2 == 0 ? p2 - p1 : p0 - p1;
                heading = std::atan2(tangent.y, tangent.x);
                return;
            }
        }
        // no room for a path: a hold circle does the same job in place
        o.kind = ObjectKind::Hold;
        --map.sliders;
        ++map.holds;
    };

    for (size_t i = 0; i < objs.size(); ++i) {
        auto& o = objs[i];
        double delta = i ? o.time - objs[i - 1].time : 1.0;
        double gap = i ? std::max(0.0, o.time - objs[i - 1].endTime) : 1.0;
        bool stream = i > 0 && !objs[i - 1].isLong() && delta <= std::max(0.105, beatLen * 0.3);

        if (o.newCombo || (pattern == Pattern::Stream && !stream)) pickPattern(o.intensity);

        if (i == 0) {
            o.pos = {256.f + static_cast<float>(rng.range(-60, 60)), 192.f + static_cast<float>(rng.range(-40, 40))};
        } else {
            Vec2 from = objs[i - 1].endPosition();
            double dist;
            double turn;
            if (stream) {
                // streams: evenly spaced, gently curving
                if (streamCount == 0) streamCurve = rng.range(0.12, 0.35) * rng.sign();
                ++streamCount;
                if (streamCount % 8 == 0 && rng.chance(0.5)) streamCurve = -streamCurve;
                streamCurve = std::clamp(streamCurve + rng.range(-0.05, 0.05), -0.45, 0.45);
                dist = r * (0.7 + 0.5 * o.intensity) * (0.5 + 0.5 * spacingK);
                turn = streamCurve;
            } else {
                streamCount = 0;
                dist = jumpDistance(gap, o.intensity, o.accent) * spacingK;
                switch (pattern) {
                    case Pattern::Zigzag:
                        turn = patternDir * rng.range(1.75, 2.45);
                        patternDir = -patternDir;
                        break;
                    case Pattern::Polygon:
                        turn = patternDir * polygonTurn + rng.range(-0.08, 0.08);
                        break;
                    case Pattern::BackForth:
                        turn = kPi + rng.range(-0.3, 0.3);
                        break;
                    default:
                        turn = rng.range(0.35, 1.2) * (0.55 + 0.9 * sharp) * rng.sign();
                        break;
                }
                // a hard hit in the music gets a sharper, bigger jump (more often on harder layouts)
                if (o.accent >= 0.7f && rng.chance(0.3 + 0.7 * sharp)) {
                    turn += rng.sign() * rng.range(0.5, 1.0) * (0.4 + 1.2 * sharp);
                    dist *= 1.0 + 0.3 * sharp;
                }
                // a rhythm change breaks the flow a little
                if (prevDelta > 0 && std::abs(delta - prevDelta) > 0.25 * prevDelta) turn += rng.range(-0.5, 0.5);
            }

            bool placed = false;
            for (int shrink = 0; shrink < 6 && !placed; ++shrink) {
                double d = dist * std::pow(0.82, shrink);
                for (int k = 0; k < 15 && !placed; ++k) {
                    int m = (k + 1) / 2 * (k % 2 ? 1 : -1);
                    double h = heading + turn + m * 0.42;
                    Vec2 p = from + dirVec(h) * static_cast<float>(d);
                    if (!inBounds(p, margin)) continue;
                    if (!stream && overlapsVisible(p, i)) continue;
                    o.pos = p;
                    heading = h;
                    placed = true;
                }
            }
            if (!placed) {
                o.pos = clampField(from + dirVec(heading + turn) * static_cast<float>(dist));
                Vec2 d = o.pos - from;
                if (d.length() > 1e-3f) heading = std::atan2(d.y, d.x);
            }
        }
        o.pattern = stream ? Pattern::Stream : pattern;
        if (o.isSlider()) buildSlider(o);
        prevDelta = delta;
    }
    return map;
}

} // namespace mc
