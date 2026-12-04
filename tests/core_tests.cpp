// Unit tests for the portable core (no Geode needed).
//   ./tests/run_tests.sh
// Optional: define MC_HAVE_GDR and add maxnut/GDReplayFormat's include dir to cross-check
// the GDR2 reader against the reference writer.

#include "../src/core/Beatmap.hpp"
#include "../src/core/FrameWindows.hpp"
#include "../src/core/Judge.hpp"
#include "../src/core/InputMap.hpp"
#include "../src/core/Json.hpp"
#include "../src/core/Macro.hpp"
#include "../src/core/SongAnalysis.hpp"
#include "../src/core/WindowProbe.hpp"

#ifdef MC_HAVE_GDR
#include <gdr/gdr.hpp>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <vector>

using namespace mc;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_failures; std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_NEAR(a, b, tol) do { ++g_checks; double _a = (a), _b = (b); if (std::abs(_a - _b) > (tol)) { ++g_failures; std::printf("  FAIL %s:%d: %s = %g, expected %g +- %g\n", __FILE__, __LINE__, #a, _a, _b, (double)(tol)); } } while (0)

static void test(char const* name, std::function<void()> fn) {
    int before = g_failures;
    fn();
    std::printf("%s %s\n", g_failures == before ? "[ok]  " : "[FAIL]", name);
}

static std::span<uint8_t const> bytes(std::string const& s) {
    return {reinterpret_cast<uint8_t const*>(s.data()), s.size()};
}

// ---------------------------------------------------------------- window measuring: a fake game
// Each press / release (in order) survives only inside its own range of frames; outside it the
// player dies a few frames later. A missed input kills too. Saves drop held buttons on load, like
// GD's checkpoints, so measuring from a save taken mid-hold would give wrong answers.
struct FakeGame : ProbeGame {
    struct State {
        int64_t frame = 0;
        size_t presses = 0, releases = 0;
        bool held = false;
        int64_t deathAt = -1;
        bool dead = false;
    };
    std::vector<std::pair<int64_t, int64_t>> pressOk, releaseOk;
    int64_t endFrame = 1 << 30;
    State s, saved;
    bool hasSave = false;
    int savesWhileHeld = 0, saves = 0, loads = 0;

    int64_t frame() const override { return s.frame; }
    void judge(std::vector<std::pair<int64_t, int64_t>> const& ok, size_t index) {
        if (index < ok.size() && (s.frame < ok[index].first || s.frame > ok[index].second) && s.deathAt < 0) s.deathAt = s.frame + 3;
    }
    bool step(std::span<ProbeInput const> inputs) override {
        for (auto const& in : inputs) {
            if (in.down && !s.held) { s.held = true; judge(pressOk, s.presses++); }
            else if (!in.down && s.held) { s.held = false; judge(releaseOk, s.releases++); }
        }
        // an input that never came
        if (s.presses < pressOk.size() && s.frame > pressOk[s.presses].second + 3) s.dead = true;
        if (s.releases < releaseOk.size() && s.frame > releaseOk[s.releases].second + 3) s.dead = true;
        ++s.frame;
        if (s.deathAt >= 0 && s.frame >= s.deathAt) s.dead = true;
        return true;
    }
    bool dead() const override { return s.dead; }
    bool finished() const override { return s.frame >= endFrame; }
    bool save() override { if (s.held) ++savesWhileHeld; saved = s; hasSave = true; ++saves; return true; }
    bool load() override {
        if (!hasSave) return false;
        s = saved;
        s.held = false;   // like GD: held buttons are not restored
        ++loads;
        return true;
    }
};

static double windowAt(FrameWindowSet const& set, int64_t frame, bool down) {
    for (auto const& e : set.entries) if (static_cast<int64_t>(e.frame) == frame && e.down == down) return e.window;
    return -1;
}

// ---------------------------------------------------------------- GDR2 writer (spec-based)

struct Gdr2Writer {
    std::vector<uint8_t> out;
    void varint(uint64_t v) {
        do {
            uint8_t b = v & 0x7F;
            v >>= 7;
            if (v) b |= 0x80;
            out.push_back(b);
        } while (v);
    }
    void str(std::string const& s) { varint(s.size()); out.insert(out.end(), s.begin(), s.end()); }
    template <class T> void be(T v) {
        uint8_t b[sizeof(T)];
        std::memcpy(b, &v, sizeof(T));
        for (int i = sizeof(T) - 1; i >= 0; --i) out.push_back(b[i]);
    }
};

static std::vector<uint8_t> writeGdr2(std::vector<MacroInput> const& inputs, double fps, bool platformer, std::string const& tag = "") {
    Gdr2Writer w;
    w.out = {'G', 'D', 'R'};
    w.varint(2);
    w.str(tag);
    w.str("author");
    w.str("desc");
    w.be<float>(12.5f);
    w.varint(22091);
    w.be<double>(fps);
    w.varint(1234); w.varint(3); w.varint(0); w.varint(platformer);
    w.str("TestBot"); w.varint(1); w.varint(98765); w.str("Test Level");
    w.varint(2); w.out.push_back(0xAA); w.out.push_back(0xBB);  // replay extension
    w.varint(2); w.varint(100); w.varint(50);                   // deaths
    w.varint(inputs.size());
    size_t p1 = 0;
    for (auto const& i : inputs) p1 += !i.player2;
    w.varint(p1);
    for (int pass = 0; pass < 2; ++pass) {
        uint64_t prev = 0;
        for (auto const& i : inputs) {
            if (i.player2 != (pass == 1)) continue;
            uint64_t delta = static_cast<uint64_t>(i.frame) - prev;
            uint64_t packed = platformer ? (delta << 3) | (uint64_t(i.button) << 1) | i.down : (delta << 1) | i.down;
            w.varint(packed);
            if (!tag.empty()) { w.varint(3); w.out.push_back(1); w.out.push_back(2); w.out.push_back(3); }
            prev = static_cast<uint64_t>(i.frame);
        }
    }
    return w.out;
}

// ---------------------------------------------------------------- tests

int main() {
    test("json basics", [] {
        auto v = parseJson(R"({"a": [1, 2.5, -3e2], "b": {"c": "xé\n"}, "t": true, "n": null})");
        CHECK(v.has_value());
        CHECK(v->get("a")->array.size() == 3);
        CHECK_NEAR(v->get("a")->array[2].number, -300, 1e-9);
        CHECK(v->get("b")->get("c")->string == "x\xC3\xA9\n");
        CHECK(v->get("t")->asBool().value());
        CHECK(v->get("n")->isNull());
        CHECK(!parseJson("{\"a\": }").has_value());
        CHECK(!parseJson("[1,2").has_value());
    });

    test("msgpack basics", [] {
        // {"frame": 300, "down": true, "neg": -5, "f": 1.5}
        std::vector<uint8_t> d = {0x84, 0xa5, 'f', 'r', 'a', 'm', 'e', 0xcd, 0x01, 0x2c, 0xa4, 'd', 'o', 'w', 'n', 0xc3,
                                  0xa3, 'n', 'e', 'g', 0xfb, 0xa1, 'f', 0xcb, 0x3f, 0xf8, 0, 0, 0, 0, 0, 0};
        auto v = parseMsgpack(d);
        CHECK(v.has_value());
        CHECK_NEAR(v->get("frame")->number, 300, 0);
        CHECK(v->get("down")->boolean);
        CHECK_NEAR(v->get("neg")->number, -5, 0);
        CHECK_NEAR(v->get("f")->number, 1.5, 0);
    });

    test("gdr2: classic, p1+p2, input extensions", [] {
        std::vector<MacroInput> in = {
            {10, 1, false, true}, {14, 1, false, false}, {500, 1, false, true}, {700, 1, false, false},
            {12, 1, true, true}, {20, 1, true, false},
        };
        for (std::string tag : {"", "Phys"}) {
            auto data = writeGdr2(in, 240.0, false, tag);
            auto res = parseMacro(data, "x.gdr2");
            CHECK(res.ok);
            CHECK(res.macro.format == "GDR2");
            CHECK(res.macro.inputs.size() == 6);
            CHECK_NEAR(res.macro.fps, 240.0, 0);
            CHECK(res.macro.levelId == 98765);
            CHECK(res.macro.levelName == "Test Level");
            CHECK(res.macro.botName == "TestBot");
            // sorted: 10 p1 down, 12 p2 down, 14 p1 up, 20 p2 up, 500, 700
            CHECK(res.macro.inputs[1].frame == 12 && res.macro.inputs[1].player2 && res.macro.inputs[1].down);
            CHECK(res.macro.inputs[3].frame == 20 && res.macro.inputs[3].player2 && !res.macro.inputs[3].down);
            CHECK(res.macro.inputs[5].frame == 700 && !res.macro.inputs[5].player2);
        }
    });

    test("gdr2: core writer round-trips", [] {
        Macro m;
        m.fps = 240; m.botName = "Gen"; m.author = "me"; m.levelName = "Lvl"; m.levelId = 42;
        m.inputs = {{10, 1, false, true}, {13, 1, false, false}, {300, 1, true, true}, {900, 1, false, true}, {960, 1, false, false}, {1000, 1, true, false}};
        auto res = parseMacro(mc::writeGdr2(m, "desc"), "out.gdr2");
        CHECK(res.ok);
        CHECK(res.macro.inputs.size() == m.inputs.size());
        CHECK(res.macro.levelName == "Lvl" && res.macro.levelId == 42 && res.macro.botName == "Gen");
        bool same = true;
        for (size_t i = 0; i < m.inputs.size() && same; ++i) {
            auto const& a = res.macro.inputs[i];
            auto const& b = m.inputs[i];
            same = a.frame == b.frame && a.down == b.down && a.player2 == b.player2;
        }
        CHECK(same);
    });

    test("gdr2: platformer buttons", [] {
        std::vector<MacroInput> in = {{5, 2, false, true}, {90, 2, false, false}, {100, 1, false, true}, {104, 1, false, false}};
        auto res = parseMacro(writeGdr2(in, 480.0, true), "p.gdr2");
        CHECK(res.ok);
        CHECK(res.macro.platformer);
        CHECK(res.macro.inputs[0].button == 2);
        CHECK(res.macro.inputs[2].button == 1);
        CHECK_NEAR(res.macro.fps, 480.0, 0);
    });

#ifdef MC_HAVE_GDR
    test("gdr2: matches reference library writer", [] {
        struct R : gdr::Replay<R, gdr::Input<>> { R() : Replay("Ref", 3) {} };
        R r;
        r.framerate = 240.0;
        r.levelInfo = gdr::Level("Ref Level", 4242);
        std::mt19937 rng(7);
        uint64_t f = 0;
        for (int i = 0; i < 400; ++i) {
            f += 1 + rng() % 300;
            r.inputs.emplace_back(f, 1, (i % 7) == 3, (i % 2) == 0);
        }
        r.sortInputs();
        auto data = r.exportData().unwrap();
        auto res = parseMacro(data, "ref.gdr2");
        CHECK(res.ok);
        CHECK(res.macro.inputs.size() == r.inputs.size());
        auto back = R::importData(std::span<uint8_t>(data.data(), data.size())).unwrap();
        bool same = back.inputs.size() == res.macro.inputs.size();
        for (size_t i = 0; same && i < back.inputs.size(); ++i) {
            same = back.inputs[i].frame == static_cast<uint64_t>(res.macro.inputs[i].frame)
                && back.inputs[i].down == res.macro.inputs[i].down
                && back.inputs[i].player2 == res.macro.inputs[i].player2;
        }
        CHECK(same);
        CHECK(res.macro.levelId == 4242);
    });
#endif

    test("gdr v1 json / xdBot / mega hack / tasbot / text", [] {
        auto gdr = parseMacro(bytes(R"({"framerate":240,"bot":{"name":"xdBot","version":"2"},"level":{"id":5,"name":"L"},
            "inputs":[{"frame":100,"btn":1,"2p":false,"down":true},{"frame":110,"btn":1,"2p":false,"down":false}]})"), "a.gdr.json");
        CHECK(gdr.ok && gdr.macro.inputs.size() == 2 && gdr.macro.levelId == 5);

        auto mh = parseMacro(bytes(R"({"meta":{"fps":360},"events":[{"frame":3,"down":true},{"frame":9,"down":false,"p2":true}]})"), "b.mhr.json");
        CHECK(mh.ok && mh.macro.format == "Mega Hack JSON");
        CHECK_NEAR(mh.macro.fps, 360, 0);
        CHECK(mh.macro.inputs[1].player2);

        auto tas = parseMacro(bytes(R"({"fps":60,"macro":[{"frame":10,"player_1":{"click":1},"player_2":{"click":0}},
            {"frame":20,"player_1":{"click":2},"player_2":{"click":1}}]})"), "c.json");
        CHECK(tas.ok && tas.macro.format == "TASBot" && tas.macro.inputs.size() == 3);

        auto txt = parseMacro(bytes("fps 240\n# comment\n100 press\n104 release\n200 1 p2\n"), "d.txt");
        CHECK(txt.ok && txt.macro.inputs.size() == 3 && txt.macro.inputs[2].player2);

        CHECK(!parseMacro(bytes(""), "e.gdr2").ok);
        CHECK(!parseMacro(bytes("hello world"), "f.bin").ok);
    });

    test("gdr v1 msgpack", [] {
        // {"framerate": 240.0, "inputs": [{"frame": 50, "btn": 1, "2p": false, "down": true}]}
        std::vector<uint8_t> d = {0x82, 0xa9, 'f', 'r', 'a', 'm', 'e', 'r', 'a', 't', 'e', 0xcb, 0x40, 0x6e, 0, 0, 0, 0, 0, 0,
                                  0xa6, 'i', 'n', 'p', 'u', 't', 's', 0x91, 0x84,
                                  0xa5, 'f', 'r', 'a', 'm', 'e', 0x32, 0xa3, 'b', 't', 'n', 0x01,
                                  0xa2, '2', 'p', 0xc2, 0xa4, 'd', 'o', 'w', 'n', 0xc3};
        auto res = parseMacro(d, "old.gdr");
        CHECK(res.ok);
        CHECK(res.macro.inputs.size() == 1 && res.macro.inputs[0].frame == 50);
    });

    test("merge players: split press/release streams pair up", [] {
        Macro m;
        auto in = [](int64_t f, bool p2, bool down) { MacroInput i; i.frame = f; i.player2 = p2; i.down = down; return i; };
        // presses recorded on p2, releases on p1 (seen in real Eclipse replays)
        m.inputs = {in(10, true, true), in(20, true, true), in(15, false, false), in(30, false, false),
                    // overlapping holds on both streams stay one hold
                    in(40, false, true), in(45, true, true), in(50, false, false), in(55, true, false),
                    in(60, false, false)};  // stray release
        mergePlayers(m);
        CHECK(m.inputs.size() == 6);
        bool alternates = true, anyP2 = false;
        for (size_t i = 0; i < m.inputs.size(); ++i) {
            alternates &= m.inputs[i].down == (i % 2 == 0);
            anyP2 |= m.inputs[i].player2;
        }
        CHECK(alternates);
        CHECK(!anyP2);
        CHECK(m.inputs[0].frame == 10 && m.inputs[1].frame == 15);
        CHECK(m.inputs[2].frame == 20 && m.inputs[3].frame == 30);
        CHECK(m.inputs[4].frame == 40 && m.inputs[5].frame == 55);
    });

    test("frame windows: fwc2 round trip + nandl json", [] {
        FrameWindowSet set;
        set.fps = 240;
        set.entries = {{100, 1.0, false, true, true}, {300, 6.5, false, true, true}, {305, 2.0, false, false, true}, {400, 3, false, true, false}};
        auto data = writeFwc2(set);
        auto res = parseFrameWindows(data, "w.fwc");
        CHECK(res.ok);
        CHECK(res.set.entries.size() == 4);
        CHECK_NEAR(*res.set.lookup(100.0 / 240, true, false, 1.5 / 240), 1.0, 1e-9);
        CHECK_NEAR(*res.set.lookup(301.0 / 240, true, false, 1.5 / 240), 6.5, 1e-9);
        CHECK(!res.set.lookup(400.0 / 240, true, false, 1.5 / 240).has_value());  // unknown window
        CHECK(!res.set.lookup(200.0 / 240, true, false, 1.5 / 240).has_value());

        auto nandl = parseFrameWindows(bytes(R"({"format":"nandl-calculator","settings":{"gameFps":240,"windowFps":240},
            "frameWindows":[{"input":1,"timePosition":50,"frameWindow":3,"isPlayer2":false,"isHold":true},
                            {"input":2,"timePosition":80.5,"frameWindow":0.5,"isPlayer2":false,"isHold":true}]})"), "n.json");
        CHECK(nandl.ok && nandl.set.entries.size() == 2);
        CHECK_NEAR(*nandl.set.lookup(50.0 / 240, true, false, 1.5 / 240), 3.0, 1e-9);

        // the same NaNDL file also works as a macro
        auto asMacro = parseMacro(bytes(R"({"settings":{"gameFps":240},"frameWindows":[{"timePosition":50,"frameWindow":3,"isHold":true},{"timePosition":60,"frameWindow":3,"isHold":false}]})"), "n.json");
        CHECK(asMacro.ok && asMacro.macro.inputs.size() == 2);
    });

    // ---- synthetic song: 128 BPM, accented downbeats
    double const sr = 44100;
    double const bpm = 128;
    double const firstBeat = 0.5;
    std::vector<float> audio(static_cast<size_t>(sr * 30), 0.f);
    {
        std::mt19937 rng(42);
        std::normal_distribution<float> noise(0.f, 0.01f);
        for (auto& s : audio) s = noise(rng);
        double period = 60.0 / bpm;
        int k = 0;
        for (double t = firstBeat; t < 29.5; t += period, ++k) {
            float amp = (k % 4 == 0) ? 0.9f : 0.45f;
            size_t start = static_cast<size_t>(t * sr);
            for (size_t i = 0; i < static_cast<size_t>(0.12 * sr) && start + i < audio.size(); ++i) {
                double tt = static_cast<double>(i) / sr;
                float env = static_cast<float>(std::exp(-tt * 35.0));
                audio[start + i] += amp * env * static_cast<float>(std::sin(2 * 3.14159265 * 70 * tt) + 0.5 * noise(rng) * 20);
            }
        }
    }
    SongAnalysis song = analyzeSong(audio, sr);

    test("song analysis: tempo, phase, onsets", [&] {
        CHECK(song.valid);
        CHECK_NEAR(song.bpm, bpm, 1.5);
        double period = 60.0 / bpm;
        double phaseErr = std::fmod(std::abs(song.beatOffset - firstBeat), period);
        phaseErr = std::min(phaseErr, period - phaseErr);
        CHECK(phaseErr < 0.025);
        // onsets near every beat
        int matched = 0, total = 0;
        std::vector<double> errs;
        for (double t = firstBeat; t < 29.0; t += period, ++total) {
            double best = 1;
            for (auto const& o : song.onsets) best = std::min(best, std::abs(o.time - t));
            if (best < 0.03) { ++matched; errs.push_back(best); }
        }
        CHECK(matched >= total * 0.95);
        std::sort(errs.begin(), errs.end());
        if (!errs.empty()) CHECK(errs[errs.size() / 2] < 0.015);
        // downbeats are the loud ones
        CHECK(song.measureIndex(firstBeat + 0.01) != song.measureIndex(firstBeat + 4 * period + 0.01));
        CHECK(song.onsetStrengthNear(firstBeat, 0.03) > song.onsetStrengthNear(firstBeat + period, 0.03));
        std::printf("        bpm=%.2f offset=%.3f conf=%.2f onsets=%zu downbeat=%d\n", song.bpm, song.beatOffset, song.beatConfidence, song.onsets.size(), song.downbeatIndex);
    });

    // ---- macro on the beat grid: taps, a stream, holds
    Macro macro;
    macro.fps = 240;
    {
        double period = 60.0 / bpm;
        auto tap = [&](double t, double hold = 0.03) {
            int64_t f = static_cast<int64_t>(std::llround(t * 240));
            macro.inputs.push_back({f, 1, false, true});
            macro.inputs.push_back({f + std::max<int64_t>(1, std::llround(hold * 240)), 1, false, false});
        };
        for (int b = 0; b < 16; ++b) tap(firstBeat + b * period);
        for (int b = 0; b < 16; ++b) tap(firstBeat + 16 * period + b * period / 4, 0.02);  // stream
        tap(firstBeat + 21 * period, period * 2);                                      // slider
        tap(firstBeat + 24 * period, period * 6);                                      // long slider with repeats
        for (int b = 31; b < 40; ++b) tap(firstBeat + b * period);
        normalizeInputs(macro);
    }

    test("map generator: bounds, combos, sliders, determinism", [&] {
        GeneratorSettings gs;
        gs.seed = 99;
        gs.holdStyle = HoldStyle::Slider;
        gs.holdMinDuration = 0.20;
        auto map = generateBeatmap(macro, nullptr, &song, gs);
        CHECK(map.objects.size() == 16 + 16 + 2 + 9);
        CHECK(map.songUsed);
        CHECK_NEAR(map.bpm, bpm, 1.5);
        bool inside = true;
        for (auto const& o : map.objects) {
            auto ok = [&](Vec2 p) { return p.x >= map.radius - 1 && p.x <= 512 - map.radius + 1 && p.y >= map.radius - 1 && p.y <= 384 - map.radius + 1; };
            inside = inside && ok(o.pos);
            for (auto const& p : o.path) inside = inside && ok(p);
        }
        CHECK(inside);
        CHECK(map.sliders == 2);
        auto const& longSlider = map.objects[33];
        CHECK(longSlider.isSlider() && longSlider.repeats >= 1);
        CHECK(map.objects.front().newCombo);
        int combos = 0;
        for (auto const& o : map.objects) combos += o.newCombo;
        CHECK(combos >= 5 && combos <= 20);
        // streams are tight, jumps are wide
        float streamDist = distance(map.objects[20].pos, map.objects[21].pos);
        float jumpDist = distance(map.objects[5].pos, map.objects[6].pos);
        CHECK(streamDist < jumpDist);
        CHECK(map.objects[20].pattern == Pattern::Stream);
        // approach time snapped to the beat
        double beats = map.approachTime / (60.0 / map.bpm);
        CHECK_NEAR(beats, std::round(beats), 1e-6);
        // determinism
        auto again = generateBeatmap(macro, nullptr, &song, gs);
        bool same = again.objects.size() == map.objects.size();
        for (size_t i = 0; same && i < map.objects.size(); ++i) same = again.objects[i].pos.x == map.objects[i].pos.x && again.objects[i].pos.y == map.objects[i].pos.y;
        CHECK(same);
        // windows: estimated for all clicks; stream notes tighter than isolated ones
        CHECK(map.estimatedWindows == map.objects.size());
        CHECK(map.objects[20].w300 < map.objects[5].w300);
        std::printf("        %s\n", map.summary().c_str());
    });

    test("map generator: imported frame windows drive hit windows", [&] {
        FrameWindowSet fw;
        fw.fps = 240;
        for (auto const& in : macro.inputs) {
            if (!in.down) continue;
            fw.entries.push_back({static_cast<double>(in.frame), in.frame % 2 ? 1.0 : 8.0, false, true, true});
        }
        GeneratorSettings gs;
        gs.windowMapping = WindowMapping::Linear;
        gs.windowScale = 6.0;
        gs.min300 = 0.0;
        gs.max300 = 1.0;
        auto map = generateBeatmap(macro, &fw, nullptr, gs);
        CHECK(map.importedWindows == map.objects.size());
        for (auto const& o : map.objects) {
            double expected = (o.frame % 2 ? 1.0 : 8.0) / 240.0 * 0.5 * 6.0;
            CHECK_NEAR(o.w300, expected, 1e-9);
            CHECK_NEAR(o.w50, expected * 2.5, 1e-9);
        }
        // default (log) mapping: 1 frame -> min300, ref frames -> max300, monotonic in between
        GeneratorSettings lg;
        auto lmap = generateBeatmap(macro, &fw, nullptr, lg);
        for (auto const& o : lmap.objects) {
            if (o.frame % 2) CHECK_NEAR(o.w300, lg.min300, 1e-9);
            else CHECK(o.w300 > lg.min300 + 0.01 && o.w300 < lg.max300);
        }
        CHECK_NEAR(mapWindow300(24.0 / 240, lg), lg.max300, 1e-9);
        CHECK_NEAR(mapWindow300(1000.0 / 240, lg), lg.max300, 1e-9);
        CHECK(mapWindow300(2.0 / 240, lg) < mapWindow300(4.0 / 240, lg));
        // a 4-frame window at 60 fps is the same real time as 16 frames at 240
        CHECK_NEAR(mapWindow300(4.0 / 60, lg), mapWindow300(16.0 / 240, lg), 1e-12);
    });

    test("map generator: song notes", [&] {
        Macro sparse;
        sparse.fps = 240;
        double period = 60.0 / bpm;
        for (int b = 0; b < 40; b += 4) {
            int64_t f = std::llround((firstBeat + b * period) * 240);
            sparse.inputs.push_back({f, 1, false, true});
            sparse.inputs.push_back({f + 5, 1, false, false});
        }
        GeneratorSettings gs;
        gs.songNotes = true;
        gs.songNoteMinStrength = 0.3;
        auto map = generateBeatmap(sparse, nullptr, &song, gs);
        CHECK(map.songNotes > 10);
        for (size_t i = 1; i < map.objects.size(); ++i) CHECK(map.objects[i].time - map.objects[i - 1].time >= gs.songNoteMinGap - 1e-6 || !map.objects[i].fromSong);
    });

    test("judge: perfect play, offsets, misses, notelock, sliders", [&] {
        GeneratorSettings gs;
        gs.holdStyle = HoldStyle::Slider;
        gs.holdMinDuration = 0.20;
        auto map = generateBeatmap(macro, nullptr, &song, gs);
        Session s;
        s.load(&map, {});
        // autoplay: hit every object exactly, hold sliders to the end
        for (size_t i = 0; i < map.objects.size(); ++i) {
            auto const& o = map.objects[i];
            s.update(o.time - 0.0005, o.pos);
            CHECK(s.press(1, o.time, o.pos));
            if (o.isLong()) {
                s.update(o.endTime + 0.001, o.endPosition());
                s.release(1, o.endTime + 0.002);
            } else {
                s.release(1, o.time + 0.02);
            }
        }
        s.update(map.endTime() + 1, {});
        CHECK(s.finished());
        CHECK(s.stats().n300 == static_cast<int>(map.objects.size()));
        CHECK(s.stats().maxCombo == static_cast<int>(map.objects.size()));
        CHECK(s.stats().rank() == "SS");
        CHECK_NEAR(s.stats().accuracy(), 1.0, 1e-12);

        // aim, early-miss, late miss, notelock
        s.restart(-1);
        auto const& o0 = map.objects[0];
        CHECK(!s.press(1, o0.time, {o0.pos.x + map.radius * 3, o0.pos.y}));   // off the circle
        CHECK(!s.press(1, o0.time - 1.0, o0.pos));                            // far too early: ignored
        CHECK(s.press(1, o0.time - o0.w50 - 0.01, o0.pos));                   // early miss
        CHECK(s.stats().nMiss == 1);
        auto const& o1 = map.objects[1];
        CHECK(s.press(1, o1.time + o1.w300 + 0.001, o1.pos));                 // 100
        CHECK(s.stats().n100 == 1);
        auto const& o2 = map.objects[2];
        s.update(o2.time + o2.w50 + 0.001, {});                               // late miss
        CHECK(s.stats().nMiss == 2);
        CHECK(s.stats().combo == 0);

        // early slider release breaks it
        s.restart(-1);
        size_t si = 32;
        auto const& sl = map.objects[si];
        CHECK(sl.isSlider());
        s.restart(sl.time - 0.05);   // everything before the slider is already gone
        CHECK(s.press(2, sl.time, sl.pos));
        s.update(sl.time + 0.05, sl.pos);
        s.release(2, sl.time + 0.06);
        CHECK(s.stats().sliderBreaks == 1);
        CHECK(s.runtime(si).result == Judgement::Ok);
    });

    test("hold circles: generated for holds, judged like sliders, stay in place", [&] {
        GeneratorSettings gs;
        gs.holdStyle = HoldStyle::HoldCircle;
        auto map = generateBeatmap(macro, nullptr, &song, gs);
        CHECK(map.holds == 2 && map.sliders == 0);
        size_t hi = 0;
        for (size_t i = 0; i < map.objects.size(); ++i) if (map.objects[i].isHold()) { hi = i; break; }
        auto const& h = map.objects[hi];
        CHECK(h.isLong() && h.endTime > h.time + 0.5 && h.path.empty());
        CHECK_NEAR(h.holdProgress(h.time), 0.0, 1e-12);
        CHECK_NEAR(h.holdProgress((h.time + h.endTime) / 2), 0.5, 1e-9);
        CHECK(h.positionAt(h.endTime).x == h.pos.x && h.endPosition().y == h.pos.y);
        Session s;
        s.load(&map, {});
        s.restart(h.time - 0.05);
        CHECK(s.press(1, h.time + 0.003, h.pos));
        CHECK(s.runtime(hi).state == ObjectState::Holding);
        s.update(h.endTime - 0.01, {0, 0});            // cursor can wander while holding
        CHECK(s.runtime(hi).state == ObjectState::Holding);
        s.release(1, h.endTime + 0.004);
        CHECK(s.runtime(hi).result == Judgement::Great);
        // letting go early breaks it
        s.restart(h.time - 0.05);
        s.press(1, h.time, h.pos);
        s.release(1, (h.time + h.endTime) / 2);
        CHECK(s.runtime(hi).result == Judgement::Ok && s.stats().combo == 0);
        // tap style turns holds into circles
        gs.holdStyle = HoldStyle::Tap;
        auto taps = generateBeatmap(macro, nullptr, &song, gs);
        CHECK(taps.holds == 0 && taps.sliders == 0);
    });

    test("auto holds: slider or hold circle from length and song", [&] {
        double period = 60.0 / bpm;
        Macro m;
        m.fps = 240;
        auto hold = [&](double t, double len) {
            int64_t f = static_cast<int64_t>(std::llround(t * 240));
            m.inputs.push_back({f, 1, false, true});
            m.inputs.push_back({f + std::max<int64_t>(1, std::llround(len * 240)), 1, false, false});
        };
        hold(firstBeat + 2 * period, 0.16);                                    // short: hold circle
        hold(firstBeat + 6 * period, 3 * period);                              // long: slider
        for (int k = 0; k < 6; ++k) hold(firstBeat + (12 + k) * period, 0.6 * period);  // a run of holds
        normalizeInputs(m);
        for (SongAnalysis const* sp : {static_cast<SongAnalysis const*>(&song), static_cast<SongAnalysis const*>(nullptr)}) {
            GeneratorSettings gs;   // default: auto
            gs.seed = 3;
            auto map = generateBeatmap(m, nullptr, sp, gs);
            CHECK(map.objects.size() == 8);
            CHECK(map.objects[0].isHold());
            CHECK(map.objects[1].isSlider() && !map.objects[1].path.empty());
            bool same = true;
            for (size_t i = 3; i < 8; ++i) same = same && map.objects[i].kind == map.objects[2].kind;
            CHECK(same && map.objects[2].isLong());
            CHECK(map.holds + map.sliders == 8);
            auto again = generateBeatmap(m, nullptr, sp, gs);
            bool equal = true;
            for (size_t i = 0; i < 8; ++i) equal = equal && again.objects[i].kind == map.objects[i].kind;
            CHECK(equal);
        }
        // the song decides the ones in between: a held sound and a busy one can go different ways
        CHECK(song.envelopeMean(firstBeat + 0.05, firstBeat + period - 0.05) < song.envelopeMean(firstBeat - 0.02, firstBeat + 0.03));
    });

    test("layout difficulty: spacing and angles grow with it", [&] {
        auto avgJump = [&](double d, double* sharpTurns) {
            GeneratorSettings gs;
            gs.layoutDifficulty = d;
            gs.seed = 5;
            auto m = generateBeatmap(macro, nullptr, &song, gs);
            CHECK_NEAR(m.layoutDifficulty, std::clamp(d, 0.0, 10.0), 1e-12);
            double sum = 0; int n = 0, sharpN = 0, turns = 0;
            for (size_t i = 1; i < m.objects.size(); ++i) {
                if (m.objects[i].pattern == Pattern::Stream) continue;
                sum += distance(m.objects[i - 1].endPosition(), m.objects[i].pos);
                ++n;
                if (i >= 2) {
                    Vec2 a = m.objects[i - 1].pos - m.objects[i - 2].endPosition(), b = m.objects[i].pos - m.objects[i - 1].endPosition();
                    float la = a.length(), lb = b.length();
                    if (la > 1 && lb > 1) {
                        ++turns;
                        if ((a.x * b.x + a.y * b.y) / (la * lb) < -0.2f) ++sharpN;
                    }
                }
            }
            if (sharpTurns) *sharpTurns = turns ? static_cast<double>(sharpN) / turns : 0;
            return n ? sum / n : 0.0;
        };
        double s0 = 0, s10 = 0;
        double easy = avgJump(0, &s0), mid = avgJump(5, nullptr), hard = avgJump(10, &s10);
        CHECK(easy < mid && mid < hard);
        CHECK(hard > 1.8 * easy);
        CHECK(s10 > s0);
        CHECK_NEAR(avgJump(-3, nullptr), easy, 1e-9);   // clamped
        std::printf("        avg jump: d0 %.0f  d5 %.0f  d10 %.0f   sharp turns: d0 %.0f%%  d10 %.0f%%\n", easy, mid, hard, s0 * 100, s10 * 100);
    });

    test("input routing: presses drive the game, aim gate swallows misses", [&] {
        GeneratorSettings gs;
        auto map = generateBeatmap(macro, nullptr, &song, gs);
        Session s;
        s.load(&map, {});
        s.restart(-1);
        auto const& o0 = map.objects[0];
        auto on = s.route(o0.pos, true);
        CHECK(on.forward && on.onTarget && on.object == 0 && on.button == 1 && !on.player2);
        auto off = s.route({o0.pos.x + map.radius * 3, o0.pos.y}, true);
        CHECK(!off.forward && !off.onTarget);
        CHECK(s.route({0, 0}, false).forward);     // gate off: every press goes to the game
        s.press(1, o0.time, o0.pos);
        CHECK(s.nextPending() == 1);
        s.update(map.endTime() + 5, {});
        CHECK(s.nextPending() == -1 && !s.route({0, 0}, true).forward && s.route({0, 0}, false).forward);

        // song-only notes are judged but never reach the game
        GeneratorSettings withSong;
        withSong.songNotes = true;
        withSong.songNoteMinStrength = 0.2;
        auto songMap = generateBeatmap(macro, nullptr, &song, withSong);
        Session ss;
        ss.load(&songMap, {});
        ss.restart(-1);
        long long songIdx = -1;
        for (size_t i = 0; i < songMap.objects.size(); ++i) {
            if (songMap.objects[i].fromSong) { songIdx = static_cast<long long>(i); break; }
        }
        CHECK(songIdx >= 0);
        if (songIdx >= 0) {
            ss.update(songMap.objects[songIdx].time - 0.3, {});
            // skip everything before it
            for (long long i = 0; i < songIdx; ++i) ss.press(1, songMap.objects[i].time, songMap.objects[i].pos);
            auto r = ss.route(songMap.objects[songIdx].pos, false);
            CHECK(r.object == songIdx && !r.forward);
        }
    });

    test("input map: tablet area, rotation, relative mouse", [] {
        ScreenLayout l = ScreenLayout::forScreen(1920, 1080);
        CHECK_NEAR(l.fieldH, 864, 1e-9);
        Vec2 c = l.toPlayfield(960, 540);
        InputMapSettings s;
        s.tabletMode = true;
        s.area.lockAspect = false;
        s.area.width = 152; s.area.height = 95; s.area.centerX = 76; s.area.centerY = 47.5;
        Vec2 m = mapAbsolute(0.5, 0.5, s, l);
        CHECK_NEAR(m.x, c.x, 1e-3);
        CHECK_NEAR(m.y, c.y, 1e-3);
        // half-size area in the middle: its left edge is the screen's left edge
        s.area.width = 76; s.area.height = 47.5;
        Vec2 left = mapAbsolute(0.25, 0.5, s, l);
        CHECK_NEAR(left.x, l.toPlayfield(0, 0).x, 1e-3);
        // outside the area: clamped
        Vec2 out = mapAbsolute(0.0, 0.5, s, l);
        CHECK_NEAR(out.x, left.x, 1e-3);
        // playfield target: area edges are the playfield edges
        s.target = MapTarget::Playfield;
        CHECK_NEAR(mapAbsolute(0.25, 0.25, s, l).x, 0.0, 1e-3);
        CHECK_NEAR(mapAbsolute(0.75, 0.75, s, l).y, 384.0, 1e-3);
        // aspect lock follows the target aspect, and the area stays on the tablet
        s.area.lockAspect = true;
        TabletArea a = sanitizeArea(s.area, 512.0 / 384.0);
        CHECK_NEAR(a.width / a.height, 512.0 / 384.0, 1e-9);
        TabletArea big = s.area;
        big.width = 400; big.centerX = 0; big.rotation = 30;
        big = sanitizeArea(big, 16.0 / 9.0);
        CHECK(big.width <= big.tabletWidth && big.centerX > 0);
        // rotation: round trip through the preview inverse
        s.area.rotation = 37;
        bool ok = true;
        for (Vec2 p : {Vec2{10, 20}, Vec2{256, 192}, Vec2{500, 370}}) {
            Vec2 t = playfieldToTablet(p, s, l);
            Vec2 back = mapAbsolute(t.x / s.area.tabletWidth, t.y / s.area.tabletHeight, s, l);
            ok = ok && std::abs(back.x - p.x) < 1e-2 && std::abs(back.y - p.y) < 1e-2;
        }
        CHECK(ok);
        // 90 degrees clockwise: the area's x axis points down the tablet, so pen-down = cursor-right
        s.area.rotation = 90;
        s.area.clampToArea = false;
        Vec2 a0 = mapAbsolute(0.5, 0.5, s, l), a1 = mapAbsolute(0.5, 0.6, s, l);
        CHECK(a1.x > a0.x + 1 && std::abs(a1.y - a0.y) < 1e-2);
        // relative mode
        s.mouseSensitivity = 2.0;
        Vec2 r = mapRelative({256, 192}, 10, 0, s, l);
        CHECK_NEAR(r.x, 256 + 20 / l.fieldW * 512, 1e-3);
        Vec2 edge = mapRelative({256, 192}, -1e6, 0, s, l);
        CHECK_NEAR(edge.x, l.toPlayfield(0, 0).x, 1e-3);
    });

    test("window probe: measures press and release windows like a player would", [&] {
        auto in = [](int64_t f, bool down) { ProbeInput p; p.frame = f; p.down = down; return p; };
        std::vector<ProbeInput> inputs = {
            in(100, true), in(110, false),     // tap with a short hold
            in(200, true), in(260, false),     // frame-perfect press, a long hold
            in(300, true), in(305, false),
        };
        FakeGame g;
        g.pressOk = {{97, 103}, {200, 200}, {290, 330}};
        g.releaseOk = {{105, 140}, {259, 261}, {300, 309}};
        WindowProbe probe(inputs);
        CHECK(probe.targetCount() == 6);
        while (!probe.run(g, 1000000)) {}
        CHECK(probe.error().empty());
        auto set = probe.result();
        CHECK(set.fps == 240.0 && set.entries.size() == 6);
        CHECK_NEAR(windowAt(set, 100, true), 7, 0);    // 97..103
        CHECK_NEAR(windowAt(set, 200, true), 1, 0);    // frame-perfect
        CHECK_NEAR(windowAt(set, 300, true), 15, 0);   // 290..304: it can't go past its own release
        CHECK_NEAR(windowAt(set, 110, false), 22, 0);  // 105..126
        CHECK_NEAR(windowAt(set, 260, false), 3, 0);   // 259..261
        CHECK_NEAR(windowAt(set, 305, false), 9, 0);   // 301 (after its press)..309
        CHECK(g.savesWhileHeld == 0);
        CHECK(probe.measuredCount() == 6 && probe.done());

        // the same work in small slices gives the same answer
        FakeGame g2;
        g2.pressOk = g.pressOk;
        g2.releaseOk = g.releaseOk;
        WindowProbe sliced(inputs);
        int calls = 0;
        while (!sliced.run(g2, 7)) ++calls;
        CHECK(calls > 50);
        auto set2 = sliced.result();
        bool same = set2.entries.size() == set.entries.size();
        for (size_t i = 0; same && i < set.entries.size(); ++i) same = set.entries[i].window == set2.entries[i].window;
        CHECK(same);
        CHECK(sliced.stepsUsed() == probe.stepsUsed());
    });

    test("window probe: a macro that dies stops with an error, keeping what it measured", [&] {
        auto in = [](int64_t f, bool down) { ProbeInput p; p.frame = f; p.down = down; return p; };
        std::vector<ProbeInput> inputs = {in(100, true), in(104, false), in(200, true), in(204, false), in(300, true), in(304, false)};
        FakeGame g;
        g.pressOk = {{98, 102}, {205, 210}, {300, 300}};   // the second press is recorded too early
        g.releaseOk = {{100, 120}, {200, 260}, {300, 320}};
        ProbeSettings ps;
        ps.releases = false;
        WindowProbe probe(inputs, ps);
        while (!probe.run(g, 1000000)) {}
        CHECK(!probe.error().empty());
        auto set = probe.result();
        CHECK(set.entries.size() == 1);
        CHECK_NEAR(windowAt(set, 100, true), 5, 0);     // measured up to where the macro dies
        CHECK(probe.shortenedCount() == 1);
    });

    test("window probe: level end counts as surviving; macro frames map onto game steps", [&] {
        auto in = [](int64_t f, bool down) { ProbeInput p; p.frame = f; p.down = down; return p; };
        FakeGame g;
        g.pressOk = {{50, 52}};
        g.releaseOk = {{55, 1000}};
        g.endFrame = 70;
        WindowProbe probe({in(50, true), in(56, false)});
        while (!probe.run(g, 1000000)) {}
        CHECK(probe.error().empty());
        CHECK_NEAR(windowAt(probe.result(), 50, true), 3, 0);
        CHECK_NEAR(windowAt(probe.result(), 56, false), 18, 0);  // 55..72: tried up to +16, never dies

        // inputs in the first frames have no room for a save before them
        FakeGame g3;
        g3.pressOk = {{0, 5}, {38, 42}};
        g3.releaseOk = {{1, 10}, {45, 60}};
        WindowProbe early({in(1, true), in(3, false), in(40, true), in(50, false)});
        while (!early.run(g3, 1000000)) {}
        CHECK(early.error().empty());
        CHECK(windowAt(early.result(), 1, true) < 0);
        CHECK(windowAt(early.result(), 3, false) < 0);
        CHECK_NEAR(windowAt(early.result(), 40, true), 5, 0);

        Macro m;
        m.fps = 360;
        m.inputs = {{360, 1, false, true}, {361, 1, false, false}, {362, 1, true, true}};
        auto pi = probeInputs(m);
        CHECK(pi.size() == 3 && pi[0].frame == 240 && pi[1].frame == 241 && pi[2].frame == 242 && pi[2].player2);

        // measured windows are cached per macro
        Macro m2 = m;
        CHECK(macroHash(m) == macroHash(m2));
        m2.inputs[1].frame += 1;
        CHECK(macroHash(m) != macroHash(m2));
        m2 = m;
        m2.fps = 240;
        CHECK(macroHash(m) != macroHash(m2));
    });

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
