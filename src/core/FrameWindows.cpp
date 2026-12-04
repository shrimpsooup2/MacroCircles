#include "FrameWindows.hpp"

#include "Json.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mc {

FrameWindowEntry const* FrameWindowSet::lookupEntry(double timeSeconds, bool down, bool player2, double toleranceSeconds) const {
    if (entries.empty() || fps <= 0) return nullptr;
    double target = timeSeconds * fps;
    double tolFrames = toleranceSeconds * fps;

    // entries are sorted by frame: binary search the neighbourhood
    auto it = std::lower_bound(entries.begin(), entries.end(), target - tolFrames,
        [](FrameWindowEntry const& e, double f) { return e.frame < f; });

    FrameWindowEntry const* best = nullptr;
    double bestDist = 1e300;
    bool bestSamePlayer = false;
    for (; it != entries.end() && it->frame <= target + tolFrames; ++it) {
        if (!it->known || it->down != down) continue;
        double dist = std::abs(it->frame - target);
        bool samePlayer = it->player2 == player2;
        // prefer the same player, then the closest frame, then the larger window
        // (sub-frame "inputs per frame" entries carry small 1/k windows)
        bool better = !best
            || (samePlayer && !bestSamePlayer)
            || (samePlayer == bestSamePlayer && dist < bestDist - 1e-9)
            || (samePlayer == bestSamePlayer && std::abs(dist - bestDist) <= 1e-9 && it->window > best->window);
        if (better) {
            best = &*it;
            bestDist = dist;
            bestSamePlayer = samePlayer;
        }
    }
    return best;
}

std::optional<double> FrameWindowSet::lookup(double timeSeconds, bool down, bool player2, double toleranceSeconds) const {
    if (auto e = lookupEntry(timeSeconds, down, player2, toleranceSeconds)) return e->window;
    return std::nullopt;
}

RealignEntry const* FrameWindowEntry::realignFor(int offset) const {
    for (auto const& r : realign) {
        if (r.offset == offset) return &r;
    }
    return nullptr;
}

size_t FrameWindowSet::knownCount() const {
    return static_cast<size_t>(std::count_if(entries.begin(), entries.end(), [](auto const& e) { return e.known; }));
}

namespace {

FrameWindowParseResult fail(std::string message) {
    FrameWindowParseResult r;
    r.error = std::move(message);
    return r;
}

template <class T>
bool readLE(std::span<uint8_t const> data, size_t& pos, T& out) {
    if (pos + sizeof(T) > data.size()) return false;
    std::memcpy(&out, data.data() + pos, sizeof(T));  // FWC writes host order; every GD platform is little-endian
    pos += sizeof(T);
    return true;
}

FrameWindowParseResult parseFwc(std::span<uint8_t const> data) {
    bool legacy = std::memcmp(data.data(), "FWCB", 4) == 0;
    FrameWindowParseResult res;
    auto& set = res.set;
    set.format = legacy ? "FWCB" : "FWC2";

    size_t pos = 4;
    uint32_t count = 0;
    if (!readLE(data, pos, set.fps) || !readLE(data, pos, count)) return fail("The .fwc file is truncated.");
    if (!(set.fps > 0) || !std::isfinite(set.fps)) set.fps = 240.0;

    size_t recordSize = legacy ? (4 + 4 + 1) : (4 + 8 + 1 + 4);
    if (static_cast<uint64_t>(count) * recordSize > data.size() - pos) return fail("The .fwc entry count doesn't match the file size.");

    set.entries.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        int32_t frame = 0;
        double window = 1.0;
        uint8_t flags = 0;
        int32_t ifCount = 1;
        bool ok = readLE(data, pos, frame);
        if (legacy) {
            int32_t w = 1;
            ok = ok && readLE(data, pos, w);
            window = w;
        } else {
            ok = ok && readLE(data, pos, window);
        }
        ok = ok && readLE(data, pos, flags);
        if (!legacy) ok = ok && readLE(data, pos, ifCount);
        if (!ok) return fail("The .fwc file is truncated.");

        FrameWindowEntry e;
        e.frame = frame;
        e.window = window;
        e.known = (flags & 1) != 0 && window > 0 && std::isfinite(window);  // "shouldDraw" = window was set
        e.player2 = (flags & 2) != 0;
        e.down = (flags & 4) != 0;
        set.entries.push_back(e);
    }
    res.ok = true;
    return res;
}

FrameWindowParseResult parseMcw1(std::span<uint8_t const> data) {
    FrameWindowParseResult res;
    auto& set = res.set;
    set.format = "measured";
    size_t pos = 4;
    uint32_t count = 0;
    if (!readLE(data, pos, set.fps) || !readLE(data, pos, count)) return fail("The window file is truncated.");
    if (!(set.fps > 0) || !std::isfinite(set.fps)) set.fps = 240.0;
    if (static_cast<uint64_t>(count) * 27 > data.size() - pos) return fail("The window file's entry count doesn't match its size.");
    set.entries.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        FrameWindowEntry e;
        uint8_t flags = 0;
        int16_t sides[4] = {};
        uint16_t realignCount = 0;
        bool ok = readLE(data, pos, e.frame) && readLE(data, pos, e.window) && readLE(data, pos, flags);
        for (auto& v : sides) ok = ok && readLE(data, pos, v);
        ok = ok && readLE(data, pos, realignCount);
        if (!ok) return fail("The window file is truncated.");
        e.known = (flags & 1) != 0 && e.window > 0 && std::isfinite(e.window) && std::isfinite(e.frame);
        e.player2 = (flags & 2) != 0;
        e.down = (flags & 4) != 0;
        e.dropped = (flags & 16) != 0;
        if (e.dropped) e.known = false;
        if (flags & 8) {
            e.early = sides[0];
            e.late = sides[1];
            e.earlyRealign = sides[2];
            e.lateRealign = sides[3];
        }
        e.realign.reserve(realignCount);
        for (uint16_t k = 0; k < realignCount; ++k) {
            RealignEntry r;
            int16_t offset = 0;
            uint8_t exact = 0, shiftCount = 0;
            if (!readLE(data, pos, offset) || !readLE(data, pos, exact) || !readLE(data, pos, shiftCount)) return fail("The window file is truncated.");
            r.offset = offset;
            r.exact = exact != 0;
            for (uint8_t m = 0; m < shiftCount; ++m) {
                RealignShift sh;
                uint8_t down = 0;
                int16_t shift = 0;
                if (!readLE(data, pos, sh.frame) || !readLE(data, pos, down) || !readLE(data, pos, shift)) return fail("The window file is truncated.");
                sh.down = down != 0;
                sh.shift = shift;
                r.shifts.push_back(sh);
            }
            e.realign.push_back(std::move(r));
        }
        set.entries.push_back(std::move(e));
    }
    res.ok = true;
    return res;
}

FrameWindowParseResult parseNandl(std::span<uint8_t const> data) {
    std::string err;
    auto root = parseJson(std::string_view(reinterpret_cast<char const*>(data.data()), data.size()), &err);
    if (!root) return fail("Could not read the JSON file: " + err);
    auto list = root->get("frameWindows");
    if (!list || !list->isArray()) return fail("This JSON file has no \"frameWindows\" list (expected NaNDL calculator / Frame Window Counter export).");

    FrameWindowParseResult res;
    auto& set = res.set;
    set.format = "NaNDL JSON";
    if (auto settings = root->get("settings")) {
        // windows are measured in windowFps frames, positions in gameFps frames
        double gameFps = settings->getAny({"gameFps"}) ? settings->get("gameFps")->asNumber().value_or(240.0) : 240.0;
        set.fps = gameFps > 0 ? gameFps : 240.0;
        double windowFps = settings->get("windowFps") ? settings->get("windowFps")->asNumber().value_or(set.fps) : set.fps;
        double windowScale = windowFps > 0 ? set.fps / windowFps : 1.0;
        for (auto const& item : list->array) {
            auto pos = item.get("timePosition") ? item.get("timePosition")->asNumber() : std::nullopt;
            if (!pos) continue;
            FrameWindowEntry e;
            e.frame = *pos;
            e.window = (item.get("frameWindow") ? item.get("frameWindow")->asNumber().value_or(1.0) : 1.0) * windowScale;
            e.known = e.window > 0;
            e.player2 = item.get("isPlayer2") ? item.get("isPlayer2")->asBool().value_or(false) : false;
            if (auto h = item.getAny({"isHold", "hold", "down"})) e.down = h->asBool().value_or(true);
            set.entries.push_back(e);
        }
    } else {
        for (auto const& item : list->array) {
            auto pos = item.get("timePosition") ? item.get("timePosition")->asNumber() : std::nullopt;
            if (!pos) continue;
            FrameWindowEntry e;
            e.frame = *pos;
            e.window = item.get("frameWindow") ? item.get("frameWindow")->asNumber().value_or(1.0) : 1.0;
            e.known = e.window > 0;
            e.player2 = item.get("isPlayer2") ? item.get("isPlayer2")->asBool().value_or(false) : false;
            if (auto h = item.getAny({"isHold", "hold", "down"})) e.down = h->asBool().value_or(true);
            set.entries.push_back(e);
        }
    }
    res.ok = true;
    return res;
}

} // namespace

FrameWindowParseResult parseFrameWindows(std::span<uint8_t const> data, std::string_view) {
    if (data.size() < 4) return fail("The file is empty.");
    FrameWindowParseResult res;
    if (std::memcmp(data.data(), "FWC2", 4) == 0 || std::memcmp(data.data(), "FWCB", 4) == 0) {
        res = parseFwc(data);
    } else if (std::memcmp(data.data(), "MCW1", 4) == 0) {
        res = parseMcw1(data);
    } else {
        size_t i = 0;
        while (i < data.size() && (data[i] == ' ' || data[i] == '\n' || data[i] == '\r' || data[i] == '\t' || data[i] == 0xEF || data[i] == 0xBB || data[i] == 0xBF)) ++i;
        if (i < data.size() && data[i] == '{') res = parseNandl(data);
        else return fail("Not a frame window file. Expected a Frame Window Counter .fwc or a NaNDL .json export.");
    }
    if (!res.ok) return res;
    std::stable_sort(res.set.entries.begin(), res.set.entries.end(), [](auto const& a, auto const& b) { return a.frame < b.frame; });
    if (res.set.knownCount() == 0) {
        return fail("This file has no frame windows filled in yet. Set the windows in Frame Window Counter, then export again.");
    }
    return res;
}

std::vector<uint8_t> writeFwc2(FrameWindowSet const& set) {
    std::vector<uint8_t> out;
    auto put = [&](auto const& v) {
        auto p = reinterpret_cast<uint8_t const*>(&v);
        out.insert(out.end(), p, p + sizeof(v));
    };
    out.insert(out.end(), {'F', 'W', 'C', '2'});
    put(set.fps);
    put(static_cast<uint32_t>(set.entries.size()));
    for (auto const& e : set.entries) {
        put(static_cast<int32_t>(std::lround(e.frame)));
        put(e.window);
        uint8_t flags = static_cast<uint8_t>((e.known ? 1 : 0) | (e.player2 ? 2 : 0) | (e.down ? 4 : 0));
        put(flags);
        put(static_cast<int32_t>(1));
    }
    return out;
}

std::vector<uint8_t> writeMcw1(FrameWindowSet const& set) {
    std::vector<uint8_t> out;
    auto put = [&](auto const& v) {
        auto p = reinterpret_cast<uint8_t const*>(&v);
        out.insert(out.end(), p, p + sizeof(v));
    };
    auto i16 = [](int v) { return static_cast<int16_t>(std::clamp(v, -32768, 32767)); };
    out.insert(out.end(), {'M', 'C', 'W', '1'});
    put(set.fps);
    put(static_cast<uint32_t>(set.entries.size()));
    for (auto const& e : set.entries) {
        put(e.frame);
        put(e.window);
        uint8_t flags = static_cast<uint8_t>((e.known ? 1 : 0) | (e.player2 ? 2 : 0) | (e.down ? 4 : 0) | (e.hasSides() ? 8 : 0) |
                                             (e.dropped ? 16 : 0));
        put(flags);
        put(i16(e.early));
        put(i16(e.late));
        put(i16(e.earlyRealign));
        put(i16(e.lateRealign));
        auto realignCount = static_cast<uint16_t>(std::min<size_t>(e.realign.size(), 65535));
        put(realignCount);
        for (size_t k = 0; k < realignCount; ++k) {
            auto const& r = e.realign[k];
            put(i16(r.offset));
            put(static_cast<uint8_t>(r.exact ? 1 : 0));
            auto shiftCount = static_cast<uint8_t>(std::min<size_t>(r.shifts.size(), 255));
            put(shiftCount);
            for (size_t m = 0; m < shiftCount; ++m) {
                put(static_cast<int32_t>(r.shifts[m].frame));
                put(static_cast<uint8_t>(r.shifts[m].down ? 1 : 0));
                put(i16(r.shifts[m].shift));
            }
        }
    }
    return out;
}

} // namespace mc
