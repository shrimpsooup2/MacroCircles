// The real WindowProbe, driving web-dashers in a browser over stdin/stdout (probe.js relays).
// Replies are "ok held frame dead won hash speed x y yv y2 yv2".
#include "WindowProbe.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

using namespace mc;

struct BridgeGame : ProbeGame {
    int64_t f = 0;
    bool isDead = false, won = false, held = false, ok = false, heldSaves = true;
    Fingerprint fp;
    long calls = 0;

    void ask(std::string const& cmd) {
        std::fputs(cmd.c_str(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
        ++calls;
        std::string line;
        if (!std::getline(std::cin, line)) { std::fprintf(stderr, "bridge closed\n"); std::exit(2); }
        std::istringstream in(line);
        int o = 0, h = 0, d = 0, w = 0;
        double hash = 0, speed = 0, x = 0, y = 0, yv = 0, y2 = 0, yv2 = 0;
        in >> o >> h >> f >> d >> w >> hash >> speed >> x >> y >> yv >> y2 >> yv2;
        ok = o != 0; isDead = d != 0; won = w != 0;
        if (cmd[0] != 'S') held = h != 0;
        uint64_t sb = 0;
        std::memcpy(&sb, &speed, sizeof sb);
        fp.hash = static_cast<uint64_t>(hash) * 0x9E3779B97F4A7C15ull ^ sb;
        fp.values = {x, y, yv * 2.0, y2, yv2 * 2.0, 0, 0, 0};
    }
    int64_t frame() const override { return f; }
    bool step(std::span<ProbeInput const> inputs) override {
        for (auto const& in : inputs) if (!in.player2 && in.button == 1) held = in.down;
        int64_t const before = f;
        ask(std::string("S ") + (held ? "1" : "0"));
        return f == before + 1 || isDead || won;   // the winning frame may not count up
    }
    bool dead() const override { return isDead; }
    bool finished() const override { return won; }
    Fingerprint fingerprint() const override { return fp; }
    bool restart() override { held = false; ask("R"); return ok; }
    bool save(int slot) override { ask("V " + std::to_string(slot)); return ok; }
    bool load(int slot) override { ask("L " + std::to_string(slot)); return ok; }
    bool keepsHeldButtons() const override { return heldSaves; }
    int maxSlots() const override { return 4; }
};

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "wdprobe macro.txt results.txt [opts]\n"); return 1; }
    std::vector<ProbeInput> inputs;
    {
        std::ifstream m(argv[1]);
        int64_t fr; int down;
        while (m >> fr >> down) inputs.push_back({fr, 1, false, down != 0});
    }
    ProbeSettings s;
    BridgeGame game;
    for (int i = 3; i < argc; ++i) {
        if (!std::strcmp(argv[i], "norealign")) s.realign = s.refine = false;
        else if (!std::strcmp(argv[i], "nocompare")) { s.compare = false; s.realign = s.refine = false; }
        else if (!std::strcmp(argv[i], "noheld")) game.heldSaves = false;
        else if (!std::strncmp(argv[i], "enough=", 7)) s.enoughShift = std::atoi(argv[i] + 7);
        else if (!std::strncmp(argv[i], "tap=", 4)) s.tapFrames = std::atoi(argv[i] + 4);
        else if (!std::strncmp(argv[i], "drift=", 6)) s.driftHorizon = std::atoi(argv[i] + 6);
        else if (!std::strcmp(argv[i], "nothin")) s.thin = false;
        else if (!std::strncmp(argv[i], "from=", 5)) s.onlyFrom = std::atoll(argv[i] + 5);
        else if (!std::strncmp(argv[i], "to=", 3)) s.onlyTo = std::atoll(argv[i] + 3);
    }
    WindowProbe probe(inputs, s);
    auto const t0 = std::chrono::steady_clock::now();
    while (!probe.run(game, 20000)) {
        double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::fprintf(stderr, "  %.0fs  %s click %zu/%zu, %lld steps, %.0f%%\n", secs,
            probe.recordingBaseline() ? "baseline" : "", probe.testedCount(), probe.targetCount(),
            static_cast<long long>(probe.stepsUsed()), probe.progress() * 100.0);
    }
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    auto const& st = probe.stats();
    std::ofstream out(argv[2]);
    out << "{\"seconds\":" << secs << ",\"steps\":" << probe.stepsUsed() << ",\"calls\":" << game.calls
        << ",\"error\":\"" << probe.error() << "\",\"targets\":" << probe.targetCount()
        << ",\"measured\":" << probe.measuredCount() << ",\"shortened\":" << probe.shortenedCount()
        << ",\"stats\":{\"aligned\":" << st.aligned << ",\"drifting\":" << st.drifting << ",\"realigned\":" << st.realigned
        << ",\"searches\":" << st.searches << ",\"found\":" << st.searchesFound
        << ",\"heldSaves\":" << st.heldSaves << ",\"cleanSaves\":" << st.cleanSaves << ",\"restartSaves\":" << st.restartSaves
        << ",\"exactLoads\":" << st.exactLoads << ",\"inexactLoads\":" << st.inexactLoads
        << ",\"localRefs\":" << st.localReferences << ",\"replays\":" << st.replays
        << ",\"baselineFrames\":" << st.baselineFrames << ",\"baseline\":" << st.baselineSteps << ",\"advance\":" << st.advanceSteps
        << ",\"plain\":" << st.plainSteps << ",\"rescue\":" << st.rescueSteps << ",\"refine\":" << st.refineSteps
        << ",\"local\":" << st.localSteps << ",\"resync\":" << st.resyncSteps << ",\"check\":" << st.checkSteps << ",\"lateMismatch\":" << st.lateMismatches
        << ",\"driftChecks\":" << st.driftChecks << ",\"driftDeaths\":" << st.driftDeaths << ",\"drift\":" << st.driftSteps
        << ",\"thinTries\":" << st.thinTries << ",\"thinned\":" << st.thinned << ",\"thin\":" << st.thinSteps
        << ",\"heldDropped\":" << st.heldSavesDropped << ",\"deterministic\":" << st.deterministic << "},\"entries\":[";
    auto const res = probe.result();
    bool first = true;
    for (auto const& e : res.entries) {
        out << (first ? "" : ",") << "{\"frame\":" << e.frame << ",\"down\":" << e.down << (e.dropped ? ",\"dropped\":1" : "") << ",\"window\":" << e.window
            << ",\"early\":" << e.early << ",\"late\":" << e.late << ",\"earlyR\":" << e.earlyRealign << ",\"lateR\":" << e.lateRealign
            << ",\"realign\":[";
        bool f2 = true;
        for (auto const& r : e.realign) {
            out << (f2 ? "" : ",") << "{\"offset\":" << r.offset << ",\"exact\":" << r.exact << ",\"shifts\":[";
            bool f3 = true;
            for (auto const& sh : r.shifts) {
                out << (f3 ? "" : ",") << "[" << sh.frame << "," << sh.down << "," << sh.shift << "]";
                f3 = false;
            }
            out << "]}";
            f2 = false;
        }
        out << "]}";
        first = false;
    }
    out << "]}\n";
    std::fprintf(stderr, "done in %.0f s: %zu of %zu measured, %lld steps, %ld bridge calls%s%s\n", secs, probe.measuredCount(),
        probe.targetCount(), static_cast<long long>(probe.stepsUsed()), game.calls,
        probe.error().empty() ? "" : ", stopped: ", probe.error().c_str());
    std::puts("Q");
    std::fflush(stdout);
    return 0;
}
