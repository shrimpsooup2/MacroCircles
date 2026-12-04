// Build the osu! map for a web-dashers macro the way the mod does (song + measured windows), then play it
// with a simulated player whose clicks are the level's inputs ("your clicks play the level"): each press
// lands a few frames off, and where the measured tables say so, the next notes move with it.
// record.js replays those inputs in the game to check the run and records it; tools/preview/render.py
// draws the overlay on top.
//
// usage: mapplay <macro.txt> <result.json> <song.f32> <rate> <out.json>
//                [seed=N] [spread=frames] [layout=0..10] [title=T] [artist=A] [still=f1,f2,...]
//   macro.txt:  "frame down" lines (what probe.js writes), result.json: wdprobe's output
//   still:      inputs (by their frame in the macro) the player hits dead on; for runs that died there
#include "Beatmap.hpp"
#include "FrameWindows.hpp"
#include "Json.hpp"
#include "Judge.hpp"
#include "Macro.hpp"
#include "SongAnalysis.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string readText(char const* path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

struct Out {
    std::ostringstream o;
    Out() { o.precision(10); }
    Out& raw(std::string const& s) { o << s; return *this; }
    Out& num(double v) { if (std::isfinite(v)) o << v; else o << 0; return *this; }
    Out& str(std::string const& s) {
        o << '"';
        for (char c : s) {
            if (c == '"' || c == '\\') o << '\\' << c;
            else if (static_cast<unsigned char>(c) < 0x20) o << ' ';
            else o << c;
        }
        o << '"';
        return *this;
    }
};

int num(mc::JValue const& v, char const* key, int fallback = 0) {
    auto const* m = v.get(key);
    auto n = m ? m->asNumber() : std::nullopt;
    return n ? static_cast<int>(*n) : fallback;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 6) {
        std::fprintf(stderr, "usage: mapplay <macro.txt> <result.json> <song.f32> <rate> <out.json> [seed=N] [spread=F] [layout=F] [title=T] [artist=A] [still=f,...]\n");
        return 1;
    }
    uint64_t seed = 7;
    double spread = 1.4, layout = 5.0;
    std::string title = "Stereo Madness", artist = "ForeverBound";
    std::set<int64_t> still;
    for (int i = 6; i < argc; ++i) {
        std::string a = argv[i];
        auto val = [&](char const* k) { return a.rfind(k, 0) == 0 ? a.substr(std::strlen(k)) : std::string(); };
        if (!val("seed=").empty()) seed = std::stoull(val("seed="));
        else if (!val("spread=").empty()) spread = std::stod(val("spread="));
        else if (!val("layout=").empty()) layout = std::stod(val("layout="));
        else if (!val("title=").empty()) title = val("title=");
        else if (!val("artist=").empty()) artist = val("artist=");
        else if (!val("still=").empty()) {
            std::stringstream ss(val("still="));
            std::string tok;
            while (std::getline(ss, tok, ',')) if (!tok.empty()) still.insert(std::stoll(tok));
        }
    }

    // ---- macro (one player, the jump button, 240 fps)
    mc::Macro macro;
    macro.format = "text";
    macro.botName = "web-dashers beam bot";
    macro.levelName = title;
    macro.fps = 240.0;
    {
        std::istringstream in(readText(argv[1]));
        long long f;
        int d;
        while (in >> f >> d) macro.inputs.push_back({f, 1, false, d != 0});
    }
    auto const& ins = macro.inputs;

    // ---- measured windows, as the mod keeps them
    mc::FrameWindowSet fws;
    fws.format = "MCW1";
    fws.fps = 240.0;
    {
        std::string err;
        auto res = mc::parseJson(readText(argv[2]), &err);
        if (!res) { std::fprintf(stderr, "result.json: %s\n", err.c_str()); return 1; }
        auto const* entries = res->get("entries");
        if (!entries || !entries->isArray()) { std::fprintf(stderr, "result.json: no entries\n"); return 1; }
        for (auto const& e : entries->array) {
            mc::FrameWindowEntry fe;
            fe.frame = num(e, "frame");
            fe.down = num(e, "down") != 0;
            fe.window = e.get("window") && e.get("window")->asNumber() ? *e.get("window")->asNumber() : 1.0;
            fe.early = num(e, "early", -1);
            fe.late = num(e, "late", -1);
            fe.earlyRealign = num(e, "earlyR", -1);
            fe.lateRealign = num(e, "lateR", -1);
            fe.dropped = num(e, "dropped") != 0;
            if (fe.dropped) fe.known = false;
            if (auto const* rs = e.get("realign"); rs && rs->isArray()) {
                for (auto const& r : rs->array) {
                    mc::RealignEntry re;
                    re.offset = num(r, "offset");
                    re.exact = num(r, "exact") != 0;
                    if (auto const* sh = r.get("shifts"); sh && sh->isArray())
                        for (auto const& s : sh->array)
                            if (s.isArray() && s.array.size() == 3)
                                re.shifts.push_back({static_cast<int32_t>(*s.array[0].asNumber()), *s.array[1].asNumber() != 0,
                                                     static_cast<int32_t>(*s.array[2].asNumber())});
                    fe.realign.push_back(std::move(re));
                }
            }
            fws.entries.push_back(std::move(fe));
        }
        std::sort(fws.entries.begin(), fws.entries.end(), [](auto const& a, auto const& b) { return a.frame < b.frame; });
    }
    // spam the measuring left out: the player doesn't press it either
    {
        size_t before = macro.inputs.size();
        std::erase_if(macro.inputs, [&](mc::MacroInput const& in) {
            for (auto const& e : fws.entries)
                if (e.dropped && static_cast<int64_t>(e.frame) == in.frame && e.down == in.down) return true;
            return false;
        });
        if (before != macro.inputs.size()) std::printf("left out %zu spam inputs\n", before - macro.inputs.size());
    }
    auto entryFor = [&](int64_t frame, bool down) -> mc::FrameWindowEntry const* {
        for (auto const& e : fws.entries)
            if (static_cast<int64_t>(e.frame) == frame && e.down == down) return &e;
        return nullptr;
    };

    // ---- song
    double rate = std::stod(argv[4]);
    std::string bytes = readText(argv[3]);
    std::vector<float> pcm(bytes.size() / 4);
    std::memcpy(pcm.data(), bytes.data(), pcm.size() * 4);
    mc::SongAnalysis song = mc::analyzeSong(pcm, rate);
    std::printf("song: %.1fs  %.2f BPM  offset %.3f  %zu onsets\n", song.duration, song.bpm, song.beatOffset, song.onsets.size());

    // ---- the map, as the mod builds it (default settings)
    mc::GeneratorSettings gs;
    gs.seed = seed;
    gs.layoutDifficulty = layout;
    mc::Beatmap map = mc::generateBeatmap(macro, &fws, &song, gs);
    std::printf("map: %s\n", map.summary().c_str());

    // each note's press and release in the macro
    std::vector<size_t> pressOf(map.objects.size(), SIZE_MAX);
    for (size_t i = 0; i < map.objects.size(); ++i) {
        int64_t f = std::llround(map.objects[i].time * 240.0);
        for (size_t j = 0; j < ins.size(); ++j)
            if (ins[j].down && ins[j].frame == f) { pressOf[i] = j; break; }
        if (pressOf[i] == SIZE_MAX) { std::fprintf(stderr, "note %zu at frame %lld has no press\n", i, (long long)f); return 1; }
    }

    // ---- the player: hits each note a little off (normal, `spread` frames), inside what the level allows
    std::mt19937_64 rng(seed * 977 + 3);
    std::normal_distribution<double> nd(-0.3, spread);
    std::uniform_real_distribution<double> ud(0.0, 1.0);
    auto pick = [&](int64_t macroFrame, bool down) {
        int d = static_cast<int>(std::lround(nd(rng)));   // drawn either way: the rest stays the same
        if (still.count(macroFrame)) return 0;
        auto const* e = entryFor(macroFrame, down);
        if (!e || !e->hasSides()) return 0;
        int lo = std::max(e->early, e->earlyRealign), hi = std::max(e->late, e->lateRealign);
        return std::clamp(d, -lo, hi);
    };

    mc::Session session;
    mc::JudgeSettings js;
    session.load(&map, js);
    struct Ev { double t; int type; size_t obj; int key; mc::Vec2 pos; };
    std::vector<Ev> evs;
    std::vector<std::pair<int64_t, int>> game;  // the level's inputs: [frame, down]
    std::vector<std::pair<int64_t, int>> offsets;  // [macro frame, frames off]
    Out events;
    events.raw("[");
    bool firstEv = true;
    auto flush = [&]() {
        for (auto const& je : session.takeEvents()) {
            auto const& st = session.stats();
            if (!firstEv) events.raw(",");
            firstEv = false;
            events.raw("{\"t\":").num(je.time).raw(",\"obj\":").num(static_cast<double>(je.object));
            events.raw(",\"j\":").num(static_cast<int>(je.judgement)).raw(",\"off\":").num(je.offset);
            events.raw(",\"x\":").num(je.pos.x).raw(",\"y\":").num(je.pos.y);
            events.raw(",\"head\":").raw(je.sliderHead ? "true" : "false");
            events.raw(",\"score\":").num(static_cast<double>(st.score)).raw(",\"combo\":").num(st.combo);
            events.raw(",\"acc\":").num(st.accuracy()).raw(",\"hp\":").num(st.hp).raw("}");
        }
    };
    std::vector<double> drawT(map.objects.size()), drawEt(map.objects.size());
    int64_t last = -1;
    double lastPress = -10;
    int key = 1;
    for (size_t i = 0; i < map.objects.size(); ++i) {
        auto const& o = map.objects[i];
        size_t j = pressOf[i];
        int64_t base = std::llround(session.timeOf(i) * 240.0);
        int d = pick(ins[j].frame, true);
        int64_t pf = std::max(base + d, last + 1);
        double tp = pf / 240.0;
        key = (tp - lastPress < 0.22) ? (key == 1 ? 2 : 1) : 1;
        lastPress = tp;
        double ang = ud(rng) * 6.2831853;
        float r = static_cast<float>(map.radius * 0.3 * ud(rng));
        mc::Vec2 pos{o.pos.x + r * static_cast<float>(std::cos(ang)), o.pos.y + r * static_cast<float>(std::sin(ang))};
        session.update(tp, pos);
        flush();
        drawT[i] = session.timeOf(i);
        session.press(key, tp, pos);
        flush();
        evs.push_back({tp, 0, i, key, pos});
        game.push_back({pf, 1});
        offsets.push_back({ins[j].frame, static_cast<int>(pf - base)});
        last = pf;

        // the release: holds and sliders are judged on it; a tap's moves with its press
        int64_t rf;
        size_t rj = j + 1 < ins.size() && !ins[j + 1].down ? j + 1 : SIZE_MAX;
        if (o.isLong()) {
            int64_t rbase = std::llround(session.endTimeOf(i) * 240.0);
            int dr = rj != SIZE_MAX ? pick(ins[rj].frame, false) : 0;
            rf = std::max(rbase + dr, pf + 1);
        } else {
            int64_t tap = rj != SIZE_MAX ? ins[rj].frame - ins[j].frame : 10;
            rf = pf + tap;
        }
        if (i + 1 < map.objects.size()) {
            // never past the next press (which can itself have moved)
            int64_t np = std::llround(session.timeOf(i + 1) * 240.0);
            rf = std::min(rf, std::max(pf + 1, np - 1));
        }
        double tr = rf / 240.0;
        session.update(tr, pos);
        flush();
        drawEt[i] = o.isLong() ? session.endTimeOf(i) : drawT[i];
        session.release(key, tr);
        flush();
        evs.push_back({tr, 1, i, key, pos});
        game.push_back({rf, 0});
        if (rj != SIZE_MAX && o.isLong()) offsets.push_back({ins[rj].frame, static_cast<int>(rf - std::llround(drawEt[i] * 240.0))});
        last = rf;
    }
    session.update(map.endTime() + 2.0, {});
    flush();
    events.raw("]");
    auto const& st = session.stats();
    std::printf("play: %s  %.2f%%  %d/%d/%d/%d  max combo %d  UR %.0f, %d notes moved by realigns\n", st.rank().c_str(),
        st.accuracy() * 100, st.n300, st.n100, st.n50, st.nMiss, st.maxCombo, st.unstableRate(), session.realigns());
    int off0 = 0;
    for (auto const& [f, d] : offsets) off0 += d != 0;
    std::printf("inputs: %zu, %d of them off the macro's timing\n", game.size(), off0);

    // ---- JSON for record.js and render.py
    Out j;
    double endTime = map.endTime() + 2.6;
    j.raw("{\"meta\":{\"title\":").str(title).raw(",\"artist\":").str(artist);
    j.raw(",\"bpm\":").num(song.bpm).raw(",\"duration\":").num(song.duration).raw(",\"endTime\":").num(endTime);
    j.raw(",\"realigns\":").num(session.realigns()).raw("}");
    j.raw(",\"game\":[");
    for (size_t k = 0; k < game.size(); ++k) {
        if (k) j.raw(",");
        j.raw("[").num(static_cast<double>(game[k].first)).raw(",").num(game[k].second).raw("]");
    }
    j.raw("],\"offsets\":[");
    for (size_t k = 0; k < offsets.size(); ++k) {
        if (k) j.raw(",");
        j.raw("[").num(static_cast<double>(offsets[k].first)).raw(",").num(offsets[k].second).raw("]");
    }
    j.raw("],\"map\":{\"approachTime\":").num(map.approachTime).raw(",\"fadeInTime\":").num(map.fadeInTime);
    j.raw(",\"radius\":").num(map.radius).raw(",\"summary\":").str(map.summary()).raw(",\"objects\":[");
    for (size_t i = 0; i < map.objects.size(); ++i) {
        auto const& o = map.objects[i];
        if (i) j.raw(",");
        // drawn where the player met them (moved by realigns: a few frames at most)
        j.raw("{\"t\":").num(drawT[i]).raw(",\"et\":").num(o.isLong() ? drawEt[i] : drawT[i] + (o.endTime - o.time));
        j.raw(",\"slider\":").raw(o.isSlider() ? "true" : "false").raw(",\"hold\":").raw(o.isHold() ? "true" : "false");
        j.raw(",\"repeats\":").num(o.repeats).raw(",\"x\":").num(o.pos.x).raw(",\"y\":").num(o.pos.y);
        j.raw(",\"w300\":").num(o.w300).raw(",\"w100\":").num(o.w100).raw(",\"w50\":").num(o.w50);
        j.raw(",\"w300l\":").num(o.w300Late).raw(",\"w100l\":").num(o.w100Late).raw(",\"w50l\":").num(o.w50Late);
        j.raw(",\"ef\":").num(o.earlyFrames).raw(",\"lf\":").num(o.lateFrames).raw(",\"wfps\":").num(o.windowFps);
        j.raw(",\"fw\":").num(o.frameWindow).raw(",\"src\":").num(static_cast<int>(o.windowSource));
        j.raw(",\"nc\":").raw(o.newCombo ? "true" : "false").raw(",\"combo\":").num(o.comboNumber).raw(",\"color\":").num(o.comboColor);
        j.raw(",\"path\":[");
        for (size_t k = 0; k < o.path.size(); ++k) {
            if (k) j.raw(",");
            j.raw("[").num(std::round(o.path[k].x * 10) / 10).raw(",").num(std::round(o.path[k].y * 10) / 10).raw("]");
        }
        j.raw("]}");
    }
    j.raw("]},\"play\":{\"inputs\":[");
    for (size_t k = 0; k < evs.size(); ++k) {
        auto const& e = evs[k];
        if (k) j.raw(",");
        j.raw("[").num(e.t).raw(",").num(e.type).raw(",").num(e.key).raw(",").num(static_cast<double>(e.obj));
        j.raw(",").num(e.pos.x).raw(",").num(e.pos.y).raw("]");
    }
    j.raw("],\"events\":").raw(events.o.str());
    j.raw(",\"final\":{\"score\":").num(static_cast<double>(st.score)).raw(",\"acc\":").num(st.accuracy());
    j.raw(",\"maxCombo\":").num(st.maxCombo).raw(",\"n300\":").num(st.n300).raw(",\"n100\":").num(st.n100);
    j.raw(",\"n50\":").num(st.n50).raw(",\"miss\":").num(st.nMiss).raw(",\"ur\":").num(st.unstableRate());
    j.raw(",\"rank\":").str(st.rank()).raw("}}}");
    std::ofstream(argv[5]) << j.o.str();
    std::printf("wrote %s\n", argv[5]);
    return 0;
}
