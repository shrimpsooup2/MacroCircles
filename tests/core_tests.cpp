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
#include <map>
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

// ---------------------------------------------------------------- window measuring: fake games
// RangeGame: each press / release (in order) survives only inside its own range of frames;
// outside it the player dies a few frames later. A missed input kills too.
struct RangeGame : ProbeGame {
    struct State {
        int64_t frame = 0;
        size_t presses = 0, releases = 0;
        bool held = false;
        int64_t deathAt = -1;
        bool dead = false;
    };
    std::vector<std::pair<int64_t, int64_t>> pressOk, releaseOk;
    int64_t endFrame = 1 << 30;
    bool heldSaves = true;
    int64_t startAt = 0;      // GD can read inputs a frame after its counter: restarts land on 1
    State s;
    std::vector<State> slots;
    int savesWhileHeld = 0, saves = 0, loads = 0, restarts = 0;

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
    Fingerprint fingerprint() const override {
        Fingerprint fp;
        fp.hash = s.presses * 1000003ull ^ s.releases * 7919ull ^ (s.held ? 1ull : 0ull) ^ (static_cast<uint64_t>(s.deathAt + 1) << 40);
        return fp;
    }
    bool restart() override { s = {}; s.frame = startAt; slots.clear(); ++restarts; return true; }
    bool save(int slot) override {
        if (slot < 0) return false;
        if (s.held) ++savesWhileHeld;
        slots.resize(static_cast<size_t>(slot));
        slots.push_back(s);
        ++saves;
        return true;
    }
    bool load(int slot) override {
        if (slot < 0 || slot >= static_cast<int>(slots.size())) return false;
        slots.resize(static_cast<size_t>(slot) + 1);
        s = slots.back();
        ++loads;
        return true;
    }
    bool keepsHeldButtons() const override { return heldSaves; }
};

// CorridorGame: a little physics game. Player 1's jump button flies a wave, a ship or a cube
// (by frame); the level is a corridor around the macro's own path, `margin` units each side.
// Like GD, only the state decides what comes next: a moved cube jump comes back in line when it
// lands, a moved wave or ship click stays out of line until another input fixes it.
struct CorridorGame : ProbeGame {
    enum class Mode { Wave, Ship, Cube };
    struct State {
        int64_t frame = 0;
        double y = 100.0, vy = 0.0;
        std::map<int, bool> held;
        bool dead = false;
    };
    std::function<Mode(int64_t)> modeAt = [](int64_t) { return Mode::Wave; };
    std::function<double(int64_t)> margin = [](int64_t) { return 1e9; };
    double floor = -1e18;         // the player slides along it (like a wave on a block)
    std::function<bool(int64_t, double)> spike;   // (frame, y off the macro's path): dies there
    std::vector<double> path;     // the macro's own y on each frame
    int64_t endFrame = 1 << 30;
    bool heldSaves = true;
    bool dropHeldOnLoad = false;  // like GD's checkpoints without the re-press
    double loadNoise = 0.0;       // added to y on each load (inexact loads)
    bool randomNoise = false;     // ... a different amount each time
    double lateNoise = 0.0;       // added to y this many frames after a load: off in a way that
    int lateNoiseAfter = 30;      // only shows later (like a landing snap the checkpoint forgot)
    int64_t lateNoiseAt = -1;
    State s;
    std::vector<State> slots;
    int loads = 0, saves = 0, restarts = 0, heldSavesTaken = 0;
    uint32_t rng = 12345;

    int64_t frame() const override { return s.frame; }
    bool anyHeld() const { for (auto const& [k, v] : s.held) if (v) return true; return false; }
    void physics() {
        auto it = s.held.find(1 * 2);
        bool const h = it != s.held.end() && it->second;
        switch (modeAt(s.frame)) {
            case Mode::Wave: s.vy = h ? 1.0 : -1.0; s.y += s.vy; break;
            case Mode::Ship: s.vy = std::clamp(s.vy + (h ? 0.25 : -0.25), -2.0, 2.0); s.y += s.vy; break;
            case Mode::Cube:
                if (s.y <= 0 && h) s.vy = 4.0;
                else if (s.y > 0) s.vy -= 0.25;
                s.y += s.vy;
                if (s.y <= 0) { s.y = 0; s.vy = 0; }
                break;
        }
        if (s.y < floor) {
            s.y = floor;
            s.vy = 0.0;
        }
    }
    void apply(std::span<ProbeInput const> inputs) {
        for (auto const& in : inputs) s.held[in.button * 2 + (in.player2 ? 1 : 0)] = in.down;
    }
    bool step(std::span<ProbeInput const> inputs) override {
        apply(inputs);
        physics();
        ++s.frame;
        if (s.frame == lateNoiseAt) {
            s.y += lateNoise;
            lateNoiseAt = -1;
        }
        if (!path.empty()) {
            size_t const i = std::min(static_cast<size_t>(s.frame), path.size() - 1);
            if (std::abs(s.y - path[i]) > margin(s.frame)) s.dead = true;
            if (spike && spike(s.frame, s.y - path[i])) s.dead = true;
        }
        return true;
    }
    bool dead() const override { return s.dead; }
    bool finished() const override { return s.frame >= endFrame; }
    Fingerprint fingerprint() const override {
        Fingerprint fp;
        fp.values[0] = s.y;
        fp.values[1] = s.vy * 8.0;
        uint64_t h = static_cast<uint64_t>(modeAt(s.frame)) + 1;
        for (auto const& [k, v] : s.held) if (v) h = h * 31 + static_cast<uint64_t>(k) + 1;
        fp.hash = h;
        return fp;
    }
    bool restart() override { s = {}; slots.clear(); lateNoiseAt = -1; ++restarts; return true; }
    bool save(int slot) override {
        if (slot < 0) return false;
        if (anyHeld()) ++heldSavesTaken;
        slots.resize(static_cast<size_t>(slot));
        slots.push_back(s);
        ++saves;
        return true;
    }
    bool load(int slot) override {
        if (slot < 0 || slot >= static_cast<int>(slots.size())) return false;
        slots.resize(static_cast<size_t>(slot) + 1);
        s = slots.back();
        if (dropHeldOnLoad) s.held.clear();
        if (randomNoise) {
            rng = rng * 1664525u + 1013904223u;
            s.y += loadNoise * static_cast<double>(rng % 1000 + 1);
        } else {
            s.y += loadNoise;
        }
        lateNoiseAt = lateNoise != 0.0 ? s.frame + lateNoiseAfter : -1;
        ++loads;
        return true;
    }
    bool keepsHeldButtons() const override { return heldSaves; }

    /// Play the macro once without dying and keep its path: that's the level.
    void trace(std::vector<ProbeInput> const& inputs, int64_t frames) {
        State const keep = s;
        s = {};
        path.assign(1, s.y);
        size_t k = 0;
        for (int64_t f = 0; f < frames; ++f) {
            std::vector<ProbeInput> now;
            while (k < inputs.size() && inputs[k].frame == f) now.push_back(inputs[k++]);
            apply(now);
            physics();
            ++s.frame;
            path.push_back(s.y);
        }
        s = keep;
    }

    /// Does the macro, with some inputs moved, survive to `until`?
    bool survives(std::vector<ProbeInput> inputs, std::vector<std::pair<int64_t, int64_t>> const& moves, int64_t until) {
        for (auto const& [from, to] : moves) {
            for (auto& in : inputs) if (in.frame == from) { in.frame = to; break; }
        }
        std::stable_sort(inputs.begin(), inputs.end(), [](auto const& a, auto const& b) { return a.frame < b.frame; });
        State const keep = s;
        s = {};
        size_t k = 0;
        bool ok = true;
        while (s.frame < until) {
            std::vector<ProbeInput> now;
            while (k < inputs.size() && inputs[k].frame == s.frame) now.push_back(inputs[k++]);
            step(now);
            if (s.dead) { ok = false; break; }
        }
        s = keep;
        return ok;
    }
};

static FrameWindowEntry const* entryAt(FrameWindowSet const& set, int64_t frame, bool down) {
    for (auto const& e : set.entries) if (static_cast<int64_t>(e.frame) == frame && e.down == down) return &e;
    return nullptr;
}

static double windowAt(FrameWindowSet const& set, int64_t frame, bool down) {
    auto e = entryAt(set, frame, down);
    return e ? e->window : -1;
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

    test("gdr2: empty or cut-off replay says why", [] {
        std::vector<MacroInput> in = {{10, 1, false, true}, {14, 1, false, false}};
        auto empty = writeGdr2({}, 240.0, false);
        auto res = parseMacro(empty, "x.gdr2");
        CHECK(!res.ok);
        CHECK(res.error.find("TestBot replay (Test Level) has no inputs") != std::string::npos);
        CHECK(res.error.find("Record") != std::string::npos);
        // the same header with 2 inputs declared, then nothing
        auto full = writeGdr2(in, 240.0, false);
        full.resize(empty.size());
        res = parseMacro(full, "x.gdr2");
        CHECK(!res.ok);
        CHECK(res.error.find("cut off") != std::string::npos && res.error.find("2 inputs") != std::string::npos);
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
        auto fwe = [](double frame, double window, bool p2, bool down, bool known) {
            FrameWindowEntry e;
            e.frame = frame;
            e.window = window;
            e.player2 = p2;
            e.down = down;
            e.known = known;
            return e;
        };
        set.entries = {fwe(100, 1.0, false, true, true), fwe(300, 6.5, false, true, true), fwe(305, 2.0, false, false, true), fwe(400, 3, false, true, false)};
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
            FrameWindowEntry e;
            e.frame = static_cast<double>(in.frame);
            e.window = in.frame % 2 ? 1.0 : 8.0;
            fw.entries.push_back(e);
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

    auto pin = [](int64_t f, bool down, uint8_t button = 1) { ProbeInput p; p.frame = f; p.down = down; p.button = button; return p; };

    test("window probe: measures press and release windows like a player would", [&] {
        std::vector<ProbeInput> inputs = {
            pin(100, true), pin(110, false),     // tap with a short hold
            pin(200, true), pin(260, false),     // frame-perfect press, a long hold
            pin(300, true), pin(305, false),
        };
        for (bool held : {true, false}) {
            RangeGame g;
            g.heldSaves = held;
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
            // a tap: its release (305) moves with it, so the release's own range limits it: 295..304
            CHECK_NEAR(windowAt(set, 300, true), 10, 0);
            CHECK_NEAR(windowAt(set, 110, false), 22, 0);  // 105..126
            CHECK_NEAR(windowAt(set, 260, false), 3, 0);   // 259..261
            CHECK_NEAR(windowAt(set, 305, false), 9, 0);   // 301 (after its press)..309
            auto e = entryAt(set, 100, true);
            CHECK(e && e->early == 3 && e->late == 3 && e->hasSides());
            CHECK(probe.measuredCount() == 6 && probe.done());
            if (held) CHECK(g.savesWhileHeld > 0 && probe.stats().heldSaves > 0);
            else CHECK(g.savesWhileHeld == 0);
            CHECK(probe.stats().inexactLoads == 0 && probe.stats().exactLoads > 0);

            // the same work in small slices gives the same answer
            RangeGame g2;
            g2.heldSaves = held;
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
        }
    });

    test("window probe: a tap's release moves with it (a late tap is let go late too)", [&] {
        // 1-frame taps, as bots write them: the press alone could never be tried late
        std::vector<ProbeInput> taps = {pin(100, true), pin(101, false), pin(200, true), pin(201, false)};
        RangeGame g;
        g.pressOk = {{95, 108}, {190, 210}};
        g.releaseOk = {{96, 109}, {191, 260}};
        WindowProbe probe(taps);
        while (!probe.run(g, 1000000)) {}
        CHECK(probe.error().empty());
        auto const set = probe.result();
        auto e = entryAt(set, 100, true);
        CHECK(e && e->early == 5 && e->late == 8);   // 95..108, its release 96..109
        auto e2 = entryAt(set, 200, true);
        CHECK(e2 && e2->early == 10 && e2->late == 10);

        // without it the press stops at its own release
        RangeGame g2;
        g2.pressOk = g.pressOk;
        g2.releaseOk = g.releaseOk;
        ProbeSettings apart;
        apart.tapFrames = 0;
        WindowProbe old(taps, apart);
        while (!old.run(g2, 1000000)) {}
        auto const oldSet = old.result();
        auto o = entryAt(oldSet, 100, true);
        CHECK(o && o->early == 5 && o->late == 0);
    });

    test("window probe: a side that keeps coming back in line stops once the map can't use more", [&] {
        std::vector<ProbeInput> taps = {pin(100, true), pin(101, false), pin(300, true), pin(301, false)};
        RangeGame g, g2;
        g.pressOk = g2.pressOk = {{60, 140}, {260, 340}};
        g.releaseOk = g2.releaseOk = {{61, 141}, {261, 341}};
        WindowProbe full(taps);
        while (!full.run(g, 1000000)) {}
        ProbeSettings capped;
        capped.enoughShift = 12;
        WindowProbe quick(taps, capped);
        while (!quick.run(g2, 1000000)) {}
        auto const a = full.result(), b = quick.result();
        auto fa = entryAt(a, 100, true), fb = entryAt(b, 100, true);
        CHECK(fa && fa->early == 16 && fa->late == 16);
        CHECK(fb && fb->early == 12 && fb->late == 12);
        CHECK(quick.stepsUsed() < full.stepsUsed());
    });

    test("window probe: a macro that dies stops with an error, keeping what it measured", [&] {
        std::vector<ProbeInput> inputs = {pin(100, true), pin(104, false), pin(200, true), pin(204, false), pin(300, true), pin(304, false)};
        RangeGame g;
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

    test("window probe: level end counts as surviving; first frames come from a restart", [&] {
        RangeGame g;
        g.pressOk = {{50, 52}};
        g.releaseOk = {{55, 1000}};
        g.endFrame = 70;
        WindowProbe probe({pin(50, true), pin(56, false)});
        while (!probe.run(g, 1000000)) {}
        CHECK(probe.error().empty());
        CHECK_NEAR(windowAt(probe.result(), 50, true), 3, 0);
        CHECK_NEAR(windowAt(probe.result(), 56, false), 18, 0);  // 55..72: tried up to +16, never dies

        // inputs in the first frames: no save before them, so each try restarts the level
        RangeGame g3;
        g3.pressOk = {{0, 5}, {38, 42}};
        g3.releaseOk = {{1, 10}, {45, 60}};
        WindowProbe early({pin(1, true), pin(3, false), pin(40, true), pin(50, false)});
        while (!early.run(g3, 1000000)) {}
        CHECK(early.error().empty());
        CHECK_NEAR(windowAt(early.result(), 1, true), 6, 0);     // 0..5, its release (3) comes along
        CHECK_NEAR(windowAt(early.result(), 3, false), 9, 0);    // 2..10
        CHECK_NEAR(windowAt(early.result(), 40, true), 5, 0);
        CHECK(early.stats().restartSaves >= 2);

        // restarts that land on frame 1: an input on frame 0 goes in with frame 1's
        RangeGame g4;
        g4.startAt = 1;
        g4.pressOk = {{0, 5}, {38, 42}};
        g4.releaseOk = {{1, 10}, {45, 60}};
        WindowProbe late1({pin(0, true), pin(3, false), pin(40, true), pin(50, false)});
        while (!late1.run(g4, 1000000)) {}
        CHECK(late1.error().empty());
        CHECK(windowAt(late1.result(), 0, true) >= 1);
        CHECK_NEAR(windowAt(late1.result(), 3, false), 10, 0);   // 1..10
        CHECK_NEAR(windowAt(late1.result(), 40, true), 5, 0);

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

    // wave: press 100, release 140, press 180, release 220. 9 units of room until frame 150, 3 after.
    std::vector<ProbeInput> wave = {pin(100, true), pin(140, false), pin(180, true), pin(220, false)};
    auto waveGame = [&](CorridorGame& g) {
        g.margin = [](int64_t f) { return f < 150 ? 9.0 : 3.0; };
        g.trace(wave, 600);
    };

    test("window probe: wave clicks out of line move the next clicks with them", [&] {
        CorridorGame g;
        waveGame(g);
        WindowProbe probe(wave);
        while (!probe.run(g, 1000000)) {}
        CHECK(probe.error().empty());
        auto set = probe.result();
        CHECK(set.entries.size() == 4);
        // a wave press d frames late puts the player 2d lower until the release is late too:
        // 1 frame survives anyway (2 units off), 2..4 only with the release moved, 5 dies before it
        auto p = entryAt(set, 100, true);
        CHECK(p && p->early == 1 && p->late == 1 && p->earlyRealign == 4 && p->lateRealign == 4);
        CHECK(p && p->window == 3);
        for (int d : {-4, -3, -2, -1, 1, 2, 3, 4}) {
            auto r = p ? p->realignFor(d) : nullptr;
            CHECK(r && r->exact && r->shifts.size() == 1 && r->shifts[0].frame == 140 && !r->shifts[0].down && r->shifts[0].shift == d);
        }
        CHECK(p && !p->realignFor(5) && !p->realignFor(0));
        // the release: one frame off survives (the next press realigns it), two die after frame 150
        auto r = entryAt(set, 140, false);
        CHECK(r && r->early == 1 && r->late == 1 && r->lateRealign == 1);
        auto rr = r ? r->realignFor(1) : nullptr;
        CHECK(rr && rr->exact && rr->shifts.size() == 1 && rr->shifts[0].frame == 180 && rr->shifts[0].down && rr->shifts[0].shift == 1);
        CHECK(probe.stats().realigned >= 1 && probe.stats().drifting >= 1 && probe.stats().searchesFound >= 8);
        CHECK(probe.stats().inexactLoads == 0);
        // every realign really survives
        bool allSurvive = true;
        for (auto const& e : set.entries) {
            for (auto const& re : e.realign) {
                std::vector<std::pair<int64_t, int64_t>> mv = {{static_cast<int64_t>(e.frame), static_cast<int64_t>(e.frame) + re.offset}};
                for (auto const& sh : re.shifts) mv.push_back({sh.frame, sh.frame + sh.shift});
                if (!g.survives(wave, mv, 500)) allSurvive = false;
            }
        }
        CHECK(allSurvive);

        // the same in small slices
        CorridorGame g2;
        waveGame(g2);
        WindowProbe sliced(wave);
        while (!sliced.run(g2, 5)) {}
        auto set2 = sliced.result();
        bool same = set2.entries.size() == set.entries.size();
        for (size_t i = 0; same && i < set.entries.size(); ++i) {
            same = set.entries[i].early == set2.entries[i].early && set.entries[i].lateRealign == set2.entries[i].lateRealign
                && set.entries[i].realign.size() == set2.entries[i].realign.size();
        }
        CHECK(same);

        // the measured tables survive the cache file
        auto bytesOut = writeMcw1(set);
        auto back = parseFrameWindows(bytesOut, "x.mcw");
        CHECK(back.ok && back.set.entries.size() == set.entries.size());
        auto pb = back.ok ? entryAt(back.set, 100, true) : nullptr;
        CHECK(pb && pb->early == 1 && pb->lateRealign == 4 && pb->realign.size() == p->realign.size());
        auto rb = pb ? pb->realignFor(-3) : nullptr;
        CHECK(rb && rb->exact && rb->shifts.size() == 1 && rb->shifts[0].shift == -3 && rb->shifts[0].frame == 140);
        CHECK(back.ok && back.set.lookup(100.0 / 240.0, true, false, 0.004).value_or(0) == 3);
    });

    test("map + judge: measured sides and realign tables move the next notes", [&] {
        CorridorGame g;
        waveGame(g);
        WindowProbe probe(wave);
        while (!probe.run(g, 1000000)) {}
        auto set = probe.result();
        Macro m;
        m.fps = 240;
        for (auto const& in : wave) m.inputs.push_back({in.frame, in.button, in.player2, in.down});
        GeneratorSettings gs;
        gs.useSong = false;
        gs.holdStyle = HoldStyle::HoldCircle;
        auto map = generateBeatmap(m, &set, nullptr, gs);
        CHECK(map.objects.size() == 2);
        if (map.objects.size() != 2) return;
        auto const& o = map.objects[0];
        CHECK(o.isHold() && o.earlyFrames == 1 && o.lateFrames == 1 && o.windowSource == WindowSource::Imported);
        CHECK(map.realignNotes == 2);
        // the press 3 frames late: its own release moves 3 frames too
        auto r3 = o.retimeFor(3, false);
        CHECK(r3 && r3->exact && r3->shifts.size() == 1 && r3->shifts[0].object == 0 && r3->shifts[0].end);
        CHECK(r3 && std::abs(r3->shifts[0].seconds - 3.0 / 240.0) < 1e-12);
        // the release a frame early: the next press comes a frame early
        auto rr = o.retimeFor(-1, true);
        CHECK(rr && rr->shifts.size() == 1 && rr->shifts[0].object == 1 && !rr->shifts[0].end && rr->shifts[0].seconds < 0);
        CHECK(!o.retimeFor(0, false) && !o.retimeFor(9, false));

        JudgeSettings js;
        js.requireAim = false;
        Session ses;
        ses.load(&map, js);
        ses.press(0, o.time + 3.0 / 240.0, o.pos);
        CHECK(ses.runtime(0).state == ObjectState::Holding && ses.realigns() == 1);
        CHECK_NEAR(ses.endTimeOf(0), o.endTime + 3.0 / 240.0, 1e-9);
        CHECK_NEAR(ses.localTime(0, ses.endTimeOf(0)), o.endTime, 1e-9);
        ses.update(o.endTime + 1.0 / 240.0, {});
        CHECK(ses.runtime(0).state == ObjectState::Holding);   // its end moved: still holding
        ses.release(0, ses.endTimeOf(0));
        CHECK(ses.runtime(0).state == ObjectState::Done && ses.runtime(0).result == Judgement::Great);
        CHECK_NEAR(ses.timeOf(1), map.objects[1].time, 1e-12);  // released on its (moved) time: nothing else moves

        // switched off: nothing moves
        js.realign = false;
        Session off;
        off.load(&map, js);
        off.press(0, o.time + 3.0 / 240.0, o.pos);
        CHECK(off.realigns() == 0 && std::abs(off.endTimeOf(0) - o.endTime) < 1e-12);

        // lopsided windows: 0 frames early, 6 late
        FrameWindowSet lop;
        lop.fps = 240;
        FrameWindowEntry e;
        e.frame = 100;
        e.window = 7;
        e.early = 0;
        e.late = 6;
        e.earlyRealign = 0;
        e.lateRealign = 6;
        lop.entries.push_back(e);
        Macro tap;
        tap.fps = 240;
        tap.inputs = {{100, 1, false, true}, {101, 1, false, false}};
        auto tapMap = generateBeatmap(tap, &lop, nullptr, gs);
        CHECK(tapMap.objects.size() == 1);
        if (tapMap.objects.empty()) return;
        auto const& t = tapMap.objects[0];
        CHECK(t.earlyFrames == 0 && t.lateFrames == 6 && t.w300 < t.w300Late && t.w50 < t.w50Late);
        CHECK(t.hit300(-0.001) == t.w300 && t.hit300(0.001) == t.w300Late && t.lateLimit() == t.w50Late);
        Session ts;
        ts.load(&tapMap, js);
        double const lateHit = t.time + (t.w300 + t.w300Late) / 2.0;   // a 300 late, would be a 100 early
        ts.press(0, lateHit, t.pos);
        CHECK(ts.runtime(0).result == Judgement::Great);
    });

    test("window probe: a side out of line goes on past enoughShift", [&] {
        CorridorGame g, g2;
        waveGame(g);
        waveGame(g2);
        WindowProbe full(wave);
        while (!full.run(g, 1000000)) {}
        ProbeSettings capped;
        capped.enoughShift = 1;
        WindowProbe quick(wave, capped);
        while (!quick.run(g2, 1000000)) {}
        auto const a = full.result(), b = quick.result();
        bool same = a.entries.size() == b.entries.size();
        for (size_t i = 0; same && i < a.entries.size(); ++i) {
            same = a.entries[i].early == b.entries[i].early && a.entries[i].late == b.entries[i].late &&
                   a.entries[i].realign.size() == b.entries[i].realign.size();
        }
        CHECK(same);   // a wave click moves the player for good: no side is in line, nothing is cut
    });

    test("window probe: a run out of line that dies later on narrows the window", [&] {
        // the wave again, 9 units of room until frame 700 and 1.5 after: a click 1 frame off stays 2 units
        // off for good (no new timings looked for here), so it survives the horizon and dies at 700
        auto make = [&](CorridorGame& g) {
            g.margin = [](int64_t f) { return f < 700 ? 9.0 : 1.5; };
            g.trace(wave, 1400);
        };
        CorridorGame g1, g2;
        make(g1);
        make(g2);
        ProbeSettings shortSight;
        shortSight.refine = false;
        shortSight.driftHorizon = 0;
        ProbeSettings followed;
        followed.refine = false;
        WindowProbe a(wave, shortSight), b(wave, followed);
        while (!a.run(g1, 1000000)) {}
        while (!b.run(g2, 1000000)) {}
        CHECK(a.error().empty() && b.error().empty());
        auto const ra = a.result(), rb = b.result();
        auto const* ea = entryAt(ra, 100, true);
        auto const* eb = entryAt(rb, 100, true);
        CHECK(ea && eb);
        if (!ea || !eb) return;
        CHECK(ea->early >= 1 && ea->late >= 1);   // looks fine within the horizon
        CHECK(eb->early == 0 && eb->late == 0 && eb->earlyRealign == 0 && eb->lateRealign == 0);
        CHECK(b.stats().driftChecks > 0 && b.stats().driftDeaths > 0 && a.stats().driftChecks == 0);
        std::printf("    followed on: %zu checks, %zu died later, %lld steps (%lld without)\n", b.stats().driftChecks,
            b.stats().driftDeaths, static_cast<long long>(b.stepsUsed()), static_cast<long long>(a.stepsUsed()));
    });

    test("window probe: a later death that only one offset runs into still ends the window", [&] {
        // a spike at frame 700 that only a run 4 units off hits: the click 2 frames off dies there,
        // 1 and 3 frames off go past it. The window ends at 1, not wherever the widest one dies
        CorridorGame g;
        g.margin = [](int64_t) { return 9.0; };
        g.spike = [](int64_t f, double off) { return f >= 700 && f < 704 && std::abs(std::abs(off) - 4.0) < 0.5; };
        g.trace(wave, 1400);
        ProbeSettings st;
        st.refine = false;
        WindowProbe probe(wave, st);
        while (!probe.run(g, 1000000)) {}
        CHECK(probe.error().empty());
        auto const r = probe.result();
        auto const* e = entryAt(r, 100, true);
        CHECK(e);
        if (!e) return;
        CHECK(e->early == 1 && e->late == 1);
        CHECK(probe.stats().driftDeaths > 0);
    });

    test("window probe: spam the run doesn't need is left out, spam that matters stays", [&] {
        // a wave on a floor at 90: six quick taps while it slides along it do nothing (it is back on
        // the floor a frame later); then a climb through a tight gap with 1-frame let-gos, each of which matters
        std::vector<ProbeInput> spam;
        for (int k = 0; k < 6; ++k) {
            spam.push_back(pin(30 + 4 * k, true));
            spam.push_back(pin(31 + 4 * k, false));
        }
        spam.push_back(pin(100, true));
        for (int k = 0; k < 4; ++k) {
            spam.push_back(pin(110 + 4 * k, false));
            spam.push_back(pin(111 + 4 * k, true));
        }
        spam.push_back(pin(140, false));
        auto make = [&](CorridorGame& g) {
            g.floor = 90.0;
            g.margin = [](int64_t f) { return f >= 100 && f < 160 ? 1.5 : 9.0; };
            g.trace(spam, 400);
        };
        CorridorGame g, g2;
        make(g);
        make(g2);
        WindowProbe probe(spam);
        while (!probe.run(g, 1000000)) {}
        CHECK(probe.error().empty());
        auto const set = probe.result();
        size_t dropped = 0, kept = 0;
        bool floorOnly = true;
        for (auto const& e : set.entries) {
            if (e.dropped) {
                ++dropped;
                floorOnly = floorOnly && e.frame < 60 && !e.known;
            } else if (e.known) {
                ++kept;
            }
        }
        CHECK(dropped == 12 && floorOnly);
        CHECK(kept == spam.size() - 12);
        CHECK(probe.stats().thinned == 12 && probe.stats().thinTries > 0);
        // the climb's let-gos are measured on the macro without the floor spam
        auto const* dip = entryAt(set, 114, false);
        CHECK(dip && dip->known && dip->hasSides());

        // the cache keeps it, and the map leaves those inputs out
        auto bytes = writeMcw1(set);
        auto back = parseFrameWindows(bytes, "x.mcw");
        CHECK(back.ok);
        size_t backDropped = 0;
        for (auto const& e : back.set.entries) backDropped += e.dropped && !e.known;
        CHECK(backDropped == 12);
        Macro m;
        m.fps = 240;
        for (auto const& in : spam) m.inputs.push_back({in.frame, 1, false, in.down});
        GeneratorSettings gs;
        Beatmap with = generateBeatmap(m, &back.set, nullptr, gs);
        Beatmap without = generateBeatmap(m, nullptr, nullptr, gs);
        CHECK(with.thinnedInputs == 12);
        CHECK(with.objects.size() + 6 == without.objects.size());

        // switched off: nothing is left out
        ProbeSettings off;
        off.thin = false;
        WindowProbe all(spam, off);
        while (!all.run(g2, 1000000)) {}
        auto const allSet = all.result();
        CHECK(std::none_of(allSet.entries.begin(), allSet.entries.end(), [](auto const& e) { return e.dropped; }));
        std::printf("    spam: %zu tries, %zu inputs left out, %lld steps of %lld\n", probe.stats().thinTries, probe.stats().thinned,
            static_cast<long long>(probe.stats().thinSteps), static_cast<long long>(probe.stepsUsed()));
    });

    test("window probe: loads that aren't exact fall back to replays of the save", [&] {
        CorridorGame exact;
        waveGame(exact);
        WindowProbe a(wave);
        while (!a.run(exact, 1000000)) {}

        // a little off on every load, the same each time: compared with a replay of the save
        CorridorGame noisy;
        waveGame(noisy);
        noisy.loadNoise = 1e-7;
        WindowProbe b(wave);
        while (!b.run(noisy, 1000000)) {}
        CHECK(b.error().empty());
        CHECK(b.stats().inexactLoads > 0 && b.stats().localReferences > 0);
        // a different amount each time: plain windows only
        CorridorGame random;
        waveGame(random);
        random.loadNoise = 1e-8;
        random.randomNoise = true;
        WindowProbe c(wave);
        while (!c.run(random, 1000000)) {}
        CHECK(c.error().empty());
        auto sa = a.result(), sb = b.result(), sc = c.result();
        CHECK(sa.entries.size() == sb.entries.size() && sa.entries.size() == sc.entries.size());
        bool same = true, samePlain = true;
        for (size_t i = 0; i < std::min({sa.entries.size(), sb.entries.size(), sc.entries.size()}); ++i) {
            auto const &x = sa.entries[i], &y = sb.entries[i], &z = sc.entries[i];
            same = same && x.early == y.early && x.late == y.late && x.lateRealign == y.lateRealign && x.realign.size() == y.realign.size();
            samePlain = samePlain && x.early == z.early && x.late == z.late;
        }
        CHECK(same);
        CHECK(samePlain);
        if (!samePlain)
            for (size_t i = 0; i < std::min(sa.entries.size(), sc.entries.size()); ++i)
                std::printf("    %g %d: exact %d/%d  random %d/%d\n", sa.entries[i].frame, sa.entries[i].down, sa.entries[i].early,
                    sa.entries[i].late, sc.entries[i].early, sc.entries[i].late);

        // right after the load it matches, 30 frames on it doesn't: caught where a try dies or drifts
        CorridorGame late;
        waveGame(late);
        late.lateNoise = 1e-6;
        WindowProbe d(wave);
        while (!d.run(late, 1000000)) {}
        CHECK(d.error().empty());
        CHECK(d.stats().lateMismatches > 0 && d.stats().localReferences > 0);
        auto sd = d.result();
        bool sameLate = sa.entries.size() == sd.entries.size();
        for (size_t i = 0; sameLate && i < sa.entries.size(); ++i) {
            auto const &x = sa.entries[i], &y = sd.entries[i];
            sameLate = x.early == y.early && x.late == y.late && x.earlyRealign == y.earlyRealign &&
                       x.lateRealign == y.lateRealign && x.realign.size() == y.realign.size();
        }
        CHECK(sameLate);
        std::printf("    late load error: %zu caught, %lld check steps of %lld (exact game: %lld)\n", d.stats().lateMismatches,
            static_cast<long long>(d.stats().checkSteps), static_cast<long long>(d.stepsUsed()), static_cast<long long>(a.stepsUsed()));
    });

    test("window probe: a cube jump comes back in line when it lands, so tries stop early", [&] {
        std::vector<ProbeInput> cube = {pin(100, true), pin(104, false), pin(300, true), pin(304, false)};
        auto setup = [&](CorridorGame& g) {
            g.modeAt = [](int64_t) { return CorridorGame::Mode::Cube; };
            g.margin = [](int64_t f) { return (f >= 101 && f < 106) || (f >= 301 && f < 306) ? 6.0 : 1e9; };
            g.trace(cube, 800);
        };
        CorridorGame g;
        setup(g);
        WindowProbe probe(cube);
        while (!probe.run(g, 1000000)) {}
        CHECK(probe.error().empty());
        auto set = probe.result();
        auto p = entryAt(set, 100, true);
        CHECK(p && p->early == 1 && p->late == 1 && p->realign.empty());
        CHECK(probe.stats().aligned >= 2 && probe.stats().drifting == 0);

        // the old way (each try runs its full length) gives the same windows, for more work
        CorridorGame g2;
        setup(g2);
        ProbeSettings plain;
        plain.compare = false;
        WindowProbe slow(cube, plain);
        while (!slow.run(g2, 1000000)) {}
        auto set2 = slow.result();
        bool same = set2.entries.size() == set.entries.size();
        for (size_t i = 0; same && i < set.entries.size(); ++i) same = set.entries[i].window == set2.entries[i].window;
        CHECK(same);
        CHECK(probe.stepsUsed() * 2 < slow.stepsUsed());
    });

    test("window probe: ship clicks get realigned timings that survive", [&] {
        std::vector<ProbeInput> ship = {pin(100, true), pin(130, false), pin(160, true), pin(190, false), pin(220, true), pin(250, false)};
        CorridorGame g;
        g.modeAt = [](int64_t) { return CorridorGame::Mode::Ship; };
        g.margin = [](int64_t) { return 6.0; };
        g.trace(ship, 700);
        ProbeSettings holds;
        holds.tapFrames = 0;   // press and release are notes of their own here (a hold), not one tap
        WindowProbe probe(ship, holds);
        while (!probe.run(g, 1000000)) {}
        CHECK(probe.error().empty());
        auto set = probe.result();
        CHECK(set.entries.size() == 6);
        auto p = entryAt(set, 100, true);
        CHECK(p && p->lateRealign >= p->late && p->earlyRealign >= p->early);
        CHECK(p && !p->realign.empty());
        size_t entries = 0;
        bool allSurvive = true, sideOk = true;
        for (auto const& e : set.entries) {
            sideOk = sideOk && e.earlyRealign >= e.early && e.lateRealign >= e.late;
            for (auto const& re : e.realign) {
                ++entries;
                std::vector<std::pair<int64_t, int64_t>> mv = {{static_cast<int64_t>(e.frame), static_cast<int64_t>(e.frame) + re.offset}};
                for (auto const& sh : re.shifts) mv.push_back({sh.frame, sh.frame + sh.shift});
                if (!g.survives(ship, mv, 600)) allSurvive = false;
            }
        }
        CHECK(entries > 0 && allSurvive && sideOk);
        std::printf("    ship: %zu realign entries, press 100: %d/%d plain, %d/%d realigned, %lld steps\n", entries,
            p ? p->early : -1, p ? p->late : -1, p ? p->earlyRealign : -1, p ? p->lateRealign : -1,
            static_cast<long long>(probe.stepsUsed()));
    });

    test("window probe: held buttons are saved, so clicks under a long hold are measured", [&] {
        // button 3 (move right) held for 6 seconds while jumping
        std::vector<ProbeInput> held = {pin(5, true, 3), pin(600, true), pin(640, false), pin(900, true), pin(940, false), pin(1500, false, 3)};
        auto setup = [&](CorridorGame& g) {
            g.margin = [](int64_t) { return 9.0; };
            g.trace(held, 2000);
        };
        CorridorGame g;
        setup(g);
        WindowProbe probe(held);
        while (!probe.run(g, 1000000)) {}
        CHECK(probe.error().empty());
        CHECK(probe.measuredCount() == 6);
        CHECK(g.heldSavesTaken > 0 && probe.stats().heldSaves >= 5 && probe.stats().inexactLoads == 0);
        auto heldSet = probe.result();
        auto j = entryAt(heldSet, 600, true);
        CHECK(j && j->early >= 1 && j->late >= 1);

        // without held saves only what has a clean save close enough is measured
        CorridorGame g2;
        setup(g2);
        g2.heldSaves = false;
        WindowProbe p2(held);
        while (!p2.run(g2, 1000000)) {}
        CHECK(p2.measuredCount() == 1 && g2.heldSavesTaken == 0);

        // held saves that don't really hold: noticed, measured anyway, then dropped
        CorridorGame g3;
        setup(g3);
        g3.dropHeldOnLoad = true;
        WindowProbe p3(held);
        while (!p3.run(g3, 1000000)) {}
        CHECK(p3.error().empty());
        CHECK(p3.stats().inexactLoads >= 3 && p3.stats().heldSavesDropped);
        CHECK(p3.measuredCount() >= 3);
    });

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
