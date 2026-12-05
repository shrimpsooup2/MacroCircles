#include "Macro.hpp"

#include "Json.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <sstream>

namespace mc {

size_t Macro::pressCount() const {
    return static_cast<size_t>(std::count_if(inputs.begin(), inputs.end(), [](auto const& i) { return i.down; }));
}

void normalizeInputs(Macro& macro) {
    std::stable_sort(macro.inputs.begin(), macro.inputs.end(), [](MacroInput const& a, MacroInput const& b) {
        return a.frame < b.frame;
    });
}

void mergePlayers(Macro& macro) {
    normalizeInputs(macro);
    int held[4] = {0, 0, 0, 0};
    std::vector<MacroInput> out;
    out.reserve(macro.inputs.size());
    for (MacroInput in : macro.inputs) {
        int& h = held[in.button & 3];
        in.player2 = false;
        if (in.down) {
            if (h++ == 0) out.push_back(in);
        } else if (h > 0) {
            if (--h == 0) out.push_back(in);
        }
        // a release with nothing held is dropped
    }
    macro.inputs = std::move(out);
}

std::string macroExtension(std::string_view fileName) {
    std::string lower(fileName);
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    // strip directories
    if (auto slash = lower.find_last_of("/\\"); slash != std::string::npos) lower = lower.substr(slash + 1);
    for (std::string_view compound : {".gdr.json", ".mhr.json", ".mhr.txt"}) {
        if (lower.size() > compound.size() && lower.ends_with(compound)) return std::string(compound);
    }
    auto dot = lower.find_last_of('.');
    if (dot == std::string::npos) return "";
    return lower.substr(dot);
}

namespace {

MacroParseResult fail(std::string message) {
    MacroParseResult r;
    r.ok = false;
    r.error = std::move(message);
    return r;
}

MacroParseResult finish(Macro macro) {
    if (macro.fps <= 0.0 || !std::isfinite(macro.fps)) macro.fps = 240.0;
    std::erase_if(macro.inputs, [](MacroInput const& i) { return i.frame < 0; });
    normalizeInputs(macro);
    if (macro.inputs.empty()) return fail("The macro has no inputs.");
    if (std::none_of(macro.inputs.begin(), macro.inputs.end(), [](auto const& i) { return i.down; })) {
        return fail("The macro has no button presses.");
    }
    MacroParseResult r;
    r.ok = true;
    r.macro = std::move(macro);
    return r;
}

// ------------------------------------------------------------------ GDR2 (binary)
//
// Layout (see maxnut/GDReplayFormat): "GDR", varint version, string inputTag,
// strings author/description, float32 BE duration, varint gameVersion,
// float64 BE framerate, varint seed/coins, bool ldm/platformer, string botName,
// varint botVersion, varint levelId, string levelName, varint extSize + ext,
// varint deathCount + delta varints, varint inputCount, varint p1Count,
// then packed varint inputs (P1 first, then P2), each optionally followed by
// varint extSize + ext bytes when inputTag is non-empty.

class BinaryReader {
public:
    explicit BinaryReader(std::span<uint8_t const> data) : m_data(data) {}

    bool ok() const { return m_ok; }
    bool empty() const { return m_pos >= m_data.size(); }
    size_t remaining() const { return m_ok ? m_data.size() - m_pos : 0; }

    void raw(void* out, size_t n) {
        if (!m_ok || m_pos + n > m_data.size()) { m_ok = false; return; }
        std::memcpy(out, m_data.data() + m_pos, n);
        m_pos += n;
    }

    uint64_t varint() {
        uint64_t result = 0;
        int shift = 0;
        while (true) {
            if (!m_ok || m_pos >= m_data.size()) { m_ok = false; return 0; }
            uint8_t byte = m_data[m_pos++];
            if (shift < 64) result |= static_cast<uint64_t>(byte & 0x7F) << shift;
            if ((byte & 0x80) == 0) break;
            shift += 7;
            if (shift > 70) { m_ok = false; return 0; }
        }
        return result;
    }

    std::string string() {
        uint64_t len = varint();
        if (!m_ok || len > remaining() || len > 0xFFFF) { m_ok = false; return {}; }
        std::string out(reinterpret_cast<char const*>(m_data.data() + m_pos), static_cast<size_t>(len));
        m_pos += static_cast<size_t>(len);
        return out;
    }

    template <class T>
    T bigEndian() {
        uint8_t bytes[sizeof(T)];
        raw(bytes, sizeof(T));
        if (!m_ok) return T{};
        std::reverse(bytes, bytes + sizeof(T));
        T out;
        std::memcpy(&out, bytes, sizeof(T));
        return out;
    }

    void skip(uint64_t n) {
        if (!m_ok || n > remaining()) { m_ok = false; return; }
        m_pos += static_cast<size_t>(n);
    }

private:
    std::span<uint8_t const> m_data;
    size_t m_pos = 0;
    bool m_ok = true;
};

MacroParseResult parseGdr2(std::span<uint8_t const> data) {
    BinaryReader r(data);
    char magic[3];
    r.raw(magic, 3);
    if (!r.ok() || std::memcmp(magic, "GDR", 3) != 0) return fail("Not a GDR2 file.");

    Macro macro;
    macro.format = "GDR2";
    (void)r.varint();                    // format version
    std::string inputTag = r.string();
    macro.author = r.string();
    (void)r.string();                    // description
    (void)r.bigEndian<float>();          // duration (seconds)
    (void)r.varint();                    // game version
    macro.fps = r.bigEndian<double>();
    (void)r.varint();                    // seed
    (void)r.varint();                    // coins
    (void)r.varint();                    // ldm
    macro.platformer = r.varint() != 0;
    macro.botName = r.string();
    (void)r.varint();                    // bot version
    macro.levelId = static_cast<uint32_t>(r.varint());
    macro.levelName = r.string();
    r.skip(r.varint());                  // replay extension
    uint64_t deathCount = r.varint();
    for (uint64_t i = 0; i < deathCount && r.ok(); ++i) (void)r.varint();
    uint64_t inputCount = r.varint();
    uint64_t p1Remaining = r.varint();
    if (!r.ok()) return fail("The GDR2 header is truncated or corrupted.");

    bool hasInputExt = !inputTag.empty();
    bool player2 = p1Remaining == 0;
    uint64_t frame = 0;
    macro.inputs.reserve(static_cast<size_t>(std::min<uint64_t>(inputCount, 1'000'000)));
    while (!r.empty()) {
        uint64_t packed = r.varint();
        if (!r.ok()) return fail("The GDR2 input data is truncated.");
        MacroInput in;
        if (macro.platformer) {
            frame += packed >> 3;
            in.button = static_cast<uint8_t>((packed >> 1) & 3);
        } else {
            frame += packed >> 1;
            in.button = 1;
        }
        in.down = (packed & 1) != 0;
        in.frame = static_cast<int64_t>(frame);
        in.player2 = player2;
        if (hasInputExt) {
            r.skip(r.varint());
            if (!r.ok()) return fail("The GDR2 input extension data is truncated.");
        }
        if (in.button == 0) in.button = 1;
        macro.inputs.push_back(in);

        if (p1Remaining > 0 && --p1Remaining == 0) {
            // switch to player 2 inputs; their deltas restart from 0
            player2 = true;
            frame = 0;
        }
    }
    if (macro.inputs.empty()) {
        // The usual cause: the bot saved its replay before anything was recorded (Eclipse writes
        // the file as soon as a replay is created, and a restart from the start clears the
        // recording). Say what the file is, so it's clear it was read, not misread.
        std::string what = macro.botName.empty() ? std::string("This .gdr2") : "This " + macro.botName + " replay";
        if (!macro.levelName.empty()) what += " (" + macro.levelName + ")";
        if (inputCount > 0) {
            return fail(what + " is cut off: its header says it has " + std::to_string(inputCount) +
                        " inputs, but the file ends right after the header.");
        }
        return fail(what + " has no inputs in it: it was saved before anything was recorded. "
                    "In Eclipse: set the bot to Record, play the level to the end, then press Save "
                    "(restarting from the start clears the recording).");
    }
    return finish(std::move(macro));
}

// ------------------------------------------------------------------ JSON-ish formats

std::optional<double> num(JValue const& obj, std::initializer_list<std::string_view> keys) {
    if (auto v = obj.getAny(keys)) return v->asNumber();
    return std::nullopt;
}

std::optional<bool> flag(JValue const& obj, std::initializer_list<std::string_view> keys) {
    if (auto v = obj.getAny(keys)) return v->asBool();
    return std::nullopt;
}

void readMetadata(JValue const& root, Macro& macro) {
    if (auto fps = num(root, {"framerate", "fps", "tps"})) macro.fps = *fps;
    else if (auto meta = root.get("meta")) {
        if (auto mfps = num(*meta, {"fps", "framerate", "tps"})) macro.fps = *mfps;
    }
    if (auto bot = root.get("bot"); bot && bot->isObject()) {
        if (auto n = bot->get("name"); n && n->isString()) macro.botName = n->string;
    }
    if (auto level = root.get("level"); level && level->isObject()) {
        if (auto n = level->get("name"); n && n->isString()) macro.levelName = n->string;
        if (auto id = num(*level, {"id"})) macro.levelId = static_cast<uint32_t>(*id);
    }
    if (auto a = root.get("author"); a && a->isString()) macro.author = a->string;
    if (auto p = flag(root, {"platformer"})) macro.platformer = *p;
}

/// GDR v1 / xdBot / Mega Hack style list of {frame, down, btn, 2p}.
bool readInputList(JValue const& list, Macro& macro) {
    if (!list.isArray()) return false;
    for (auto const& item : list.array) {
        if (!item.isObject()) continue;
        auto frame = num(item, {"frame", "f", "tick"});
        auto down = flag(item, {"down", "hold", "holding", "pressed", "press"});
        if (!frame || !down) continue;
        MacroInput in;
        in.frame = static_cast<int64_t>(std::llround(*frame));
        in.down = *down;
        double btn = num(item, {"btn", "button"}).value_or(1.0);
        in.button = static_cast<uint8_t>(btn >= 1 && btn <= 3 ? btn : 1);
        if (in.button != 1) macro.platformer = true;
        if (auto p2 = flag(item, {"2p", "p2", "player2"})) {
            in.player2 = *p2;
        } else if (auto p1 = flag(item, {"player1", "p1"})) {
            in.player2 = !*p1;
        }
        macro.inputs.push_back(in);
    }
    return true;
}

MacroParseResult parseTasbot(JValue const& root) {
    Macro macro;
    macro.format = "TASBot";
    readMetadata(root, macro);
    for (auto const& item : root.get("macro")->array) {
        auto frame = num(item, {"frame"});
        if (!frame) continue;
        for (auto [key, p2] : {std::pair{"player_1", false}, std::pair{"player_2", true}}) {
            auto player = item.get(key);
            if (!player) continue;
            int click = static_cast<int>(num(*player, {"click"}).value_or(0));
            if (click == 1 || click == 2) {
                macro.inputs.push_back({static_cast<int64_t>(*frame), 1, p2, click == 1});
            }
        }
    }
    return finish(std::move(macro));
}

MacroParseResult parseNandl(JValue const& root) {
    Macro macro;
    macro.format = "NaNDL JSON";
    if (auto settings = root.get("settings")) {
        if (auto fps = num(*settings, {"gameFps", "fps"})) macro.fps = *fps;
    }
    for (auto const& item : root.get("frameWindows")->array) {
        auto pos = num(item, {"timePosition", "frame"});
        if (!pos) continue;
        // sub-frame entries (inputs per frame > 1) share the integer frame
        if (*pos != std::floor(*pos)) continue;
        MacroInput in;
        in.frame = static_cast<int64_t>(std::floor(*pos));
        in.down = flag(item, {"isHold", "hold", "down"}).value_or(true);
        in.player2 = flag(item, {"isPlayer2", "p2", "2p"}).value_or(false);
        macro.inputs.push_back(in);
    }
    return finish(std::move(macro));
}

MacroParseResult parseJsonMacro(JValue const& root, std::string_view ext, std::string formatName) {
    if (root.isArray()) {
        Macro macro;
        macro.format = formatName;
        readInputList(root, macro);
        return finish(std::move(macro));
    }
    if (!root.isObject()) return fail("Unrecognised macro file.");

    if (auto fw = root.get("frameWindows"); fw && fw->isArray()) return parseNandl(root);
    if (auto m = root.get("macro"); m && m->isArray()) return parseTasbot(root);

    Macro macro;
    readMetadata(root, macro);
    if (auto inputs = root.get("inputs"); inputs && inputs->isArray()) {
        macro.format = formatName;
        if (macro.botName == "xdBot" || ext == ".json") {
            macro.format = formatName == "GDR (MessagePack)" ? formatName : (macro.botName.empty() ? "GDR/xdBot JSON" : macro.botName + " JSON");
        }
        readInputList(*inputs, macro);
    } else if (auto events = root.get("events"); events && events->isArray()) {
        macro.format = "Mega Hack JSON";
        readInputList(*events, macro);
    } else if (auto actions = root.get("actions"); actions && actions->isArray()) {
        macro.format = "JSON";
        readInputList(*actions, macro);
    } else {
        return fail("This JSON file doesn't contain any macro inputs.");
    }
    return finish(std::move(macro));
}

// ------------------------------------------------------------------ zBot (.zbf)

MacroParseResult parseZbf(std::span<uint8_t const> data) {
    if (data.size() < 8) return fail("The zBot file is too small.");
    float delta = 0.f, speedhack = 1.f;
    std::memcpy(&delta, data.data(), 4);
    std::memcpy(&speedhack, data.data() + 4, 4);
    Macro macro;
    macro.format = "zBot";
    if (delta > 0.f && speedhack > 0.f && std::isfinite(delta) && std::isfinite(speedhack)) {
        macro.fps = 1.0 / static_cast<double>(delta) / static_cast<double>(speedhack);
    }
    auto truthy = [](uint8_t b) { return b == 0x31 || b == 1; };
    for (size_t off = 8; off + 6 <= data.size(); off += 6) {
        int32_t frame;
        std::memcpy(&frame, data.data() + off, 4);
        bool down = truthy(data[off + 4]);
        bool player1 = truthy(data[off + 5]);
        macro.inputs.push_back({frame, 1, !player1, down});
    }
    return finish(std::move(macro));
}

// ------------------------------------------------------------------ plain text

MacroParseResult parseText(std::string_view text) {
    Macro macro;
    macro.format = "Text";
    std::istringstream stream{std::string(text)};
    std::string line;
    bool first = true;
    while (std::getline(stream, line)) {
        if (auto hash = line.find('#'); hash != std::string::npos) line.resize(hash);
        std::istringstream ls(line);
        std::vector<std::string> tok;
        for (std::string t; ls >> t;) {
            std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            tok.push_back(t);
        }
        if (tok.empty()) continue;
        if (tok[0] == "fps" || tok[0] == "tps") {
            if (tok.size() > 1) macro.fps = std::atof(tok[1].c_str());
            first = false;
            continue;
        }
        if (first && tok.size() == 1) {
            macro.fps = std::atof(tok[0].c_str());
            first = false;
            continue;
        }
        first = false;
        if (tok.size() < 2) continue;
        char* end = nullptr;
        long long frame = std::strtoll(tok[0].c_str(), &end, 10);
        if (end == tok[0].c_str()) continue;
        bool down;
        auto const& d = tok[1];
        if (d == "1" || d == "press" || d == "down" || d == "p" || d == "true") down = true;
        else if (d == "0" || d == "release" || d == "up" || d == "r" || d == "false") down = false;
        else continue;
        bool p2 = tok.size() > 2 && (tok[2] == "1" || tok[2] == "p2" || tok[2] == "true");
        macro.inputs.push_back({frame, 1, p2, down});
    }
    return finish(std::move(macro));
}

bool looksLikeText(std::span<uint8_t const> data) {
    size_t n = std::min<size_t>(data.size(), 512);
    for (size_t i = 0; i < n; ++i) {
        uint8_t c = data[i];
        if (c == 0) return false;
        if (c < 0x09 || (c > 0x0d && c < 0x20)) return false;
    }
    return true;
}

} // namespace

MacroParseResult parseMacro(std::span<uint8_t const> data, std::string_view fileName) {
    if (data.empty()) return fail("The file is empty.");
    std::string ext = macroExtension(fileName);

    if (data.size() >= 3 && std::memcmp(data.data(), "GDR", 3) == 0) return parseGdr2(data);
    if (data.size() >= 4 && (std::memcmp(data.data(), "FWC2", 4) == 0 || std::memcmp(data.data(), "FWCB", 4) == 0)) {
        return fail("This is a Frame Window Counter (.fwc) file. Load it as frame windows, and load a macro separately.");
    }
    if (ext == ".zbf") return parseZbf(data);
    if (ext == ".cml" || ext == ".slc") {
        return fail("This format isn't supported yet. Export the macro as .gdr2 from your bot (xdBot/Silicate can convert) and load that.");
    }

    // skip whitespace / BOM to sniff JSON
    size_t i = 0;
    if (data.size() >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) i = 3;
    while (i < data.size() && std::isspace(data[i])) ++i;
    if (i < data.size() && (data[i] == '{' || data[i] == '[')) {
        std::string err;
        auto text = std::string_view(reinterpret_cast<char const*>(data.data()), data.size());
        auto root = parseJson(text, &err);
        if (!root) return fail("Could not read the JSON macro: " + err);
        return parseJsonMacro(*root, ext, ext == ".gdr.json" || ext == ".gdr" ? "GDR (JSON)" : "JSON");
    }

    // GDR v1 binary is a MessagePack map
    uint8_t b0 = data[0];
    if ((b0 & 0xf0) == 0x80 || b0 == 0xde || b0 == 0xdf) {
        std::string err;
        auto root = parseMsgpack(data, &err);
        if (root && root->isObject()) return parseJsonMacro(*root, ext, "GDR (MessagePack)");
        if (ext == ".gdr") return fail("Could not read the .gdr macro: " + err);
    }

    if (looksLikeText(data)) {
        auto text = std::string_view(reinterpret_cast<char const*>(data.data()), data.size());
        auto res = parseText(text);
        if (res.ok) return res;
    }
    return fail("Unrecognised macro format. Supported: .gdr2, .gdr, .gdr.json, xdBot/TASBot/Mega Hack .json, .zbf, .txt");
}

// ------------------------------------------------------------------ GDR2 writer

std::vector<uint8_t> writeGdr2(Macro const& macro, std::string const& description, uint32_t gameVersion) {
    std::vector<uint8_t> out = {'G', 'D', 'R'};
    auto varint = [&](uint64_t v) {
        do {
            uint8_t b = v & 0x7F;
            v >>= 7;
            if (v) b |= 0x80;
            out.push_back(b);
        } while (v);
    };
    auto str = [&](std::string const& v) {
        varint(v.size());
        out.insert(out.end(), v.begin(), v.end());
    };
    auto bigEndian = [&](auto v) {
        uint8_t b[sizeof(v)];
        std::memcpy(b, &v, sizeof(v));
        for (size_t i = sizeof(v); i-- > 0;) out.push_back(b[i]);
    };

    std::vector<MacroInput> inputs = macro.inputs;
    std::stable_sort(inputs.begin(), inputs.end(), [](MacroInput const& a, MacroInput const& b) { return a.frame < b.frame; });

    varint(2);                                   // format version
    str("");                                     // input tag (no per-input extensions)
    str(macro.author);
    str(description);
    bigEndian(static_cast<float>(macro.duration()));
    varint(gameVersion);
    bigEndian(macro.fps > 0 ? macro.fps : 240.0);
    varint(0);                                   // seed
    varint(0);                                   // coins
    varint(0);                                   // low detail mode
    varint(macro.platformer ? 1 : 0);
    str(macro.botName.empty() ? std::string("Macro Circles") : macro.botName);
    varint(1);                                   // bot version
    varint(macro.levelId);
    str(macro.levelName);
    varint(0);                                   // replay extension (empty)
    varint(0);                                   // deaths
    varint(inputs.size());
    size_t p1 = 0;
    for (auto const& in : inputs) p1 += !in.player2;
    varint(p1);
    for (int pass = 0; pass < 2; ++pass) {
        uint64_t prev = 0;
        for (auto const& in : inputs) {
            if (in.player2 != (pass == 1)) continue;
            uint64_t frame = static_cast<uint64_t>(std::max<int64_t>(0, in.frame));
            uint64_t delta = frame - prev;
            uint64_t packed = macro.platformer
                ? (delta << 3) | (static_cast<uint64_t>(in.button & 3) << 1) | (in.down ? 1u : 0u)
                : (delta << 1) | (in.down ? 1u : 0u);
            varint(packed);
            prev = frame;
        }
    }
    return out;
}

uint64_t macroHash(Macro const& macro) {
    uint64_t h = 14695981039346656037ull;
    auto mix = [&](uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            h ^= (v >> (i * 8)) & 0xff;
            h *= 1099511628211ull;
        }
    };
    mix(static_cast<uint64_t>(std::llround(macro.fps * 1000.0)));
    for (auto const& in : macro.inputs) {
        mix(static_cast<uint64_t>(in.frame));
        mix(static_cast<uint64_t>(in.button) | (in.player2 ? 0x100u : 0u) | (in.down ? 0x200u : 0u));
    }
    return h;
}

} // namespace mc
