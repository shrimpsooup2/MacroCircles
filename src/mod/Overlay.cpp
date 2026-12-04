#include "Overlay.hpp"

#include "Config.hpp"
#include "Game.hpp"

#include <Geode/Geode.hpp>

#include <algorithm>
#include <cmath>

using namespace geode::prelude;

namespace mcmod {

namespace {

constexpr float kPi = 3.14159265358979f;

// muted combo colours
ccColor4F const kCombo[] = {
    {1.00f, 0.42f, 0.62f, 1.f},
    {0.38f, 0.78f, 1.00f, 1.f},
    {1.00f, 0.80f, 0.36f, 1.f},
    {0.55f, 0.92f, 0.60f, 1.f},
};

ccColor4F alpha(ccColor4F c, float a) {
    c.a *= std::clamp(a, 0.f, 1.f);
    return c;
}

ccColor4F white(float a) {
    return {1.f, 1.f, 1.f, std::clamp(a, 0.f, 1.f)};
}

ccColor4F const kClear = {0.f, 0.f, 0.f, 0.f};

ccColor4F judgementColor(mc::Judgement j) {
    switch (j) {
        case mc::Judgement::Great: return {0.45f, 0.80f, 1.00f, 1.f};
        case mc::Judgement::Ok: return {0.45f, 0.95f, 0.45f, 1.f};
        case mc::Judgement::Meh: return {1.00f, 0.75f, 0.30f, 1.f};
        case mc::Judgement::Miss: return {1.00f, 0.25f, 0.25f, 1.f};
        default: return white(1.f);
    }
}

void ring(CCDrawNode* d, CCPoint c, float radius, float width, ccColor4F color, unsigned segments = 48) {
    if (color.a <= 0.003f || radius <= 0.f) return;
    d->drawCircle(c, radius, kClear, width, color, segments);
}

/// Arc from 12 o'clock, clockwise, covering `fraction` of the circle.
void arc(CCDrawNode* d, CCPoint c, float radius, float width, float fraction, ccColor4F color) {
    fraction = std::clamp(fraction, 0.f, 1.f);
    if (fraction <= 0.f || color.a <= 0.003f) return;
    int const steps = std::max(2, static_cast<int>(64 * fraction));
    CCPoint prev = {c.x, c.y + radius};
    for (int i = 1; i <= steps; ++i) {
        float a = kPi / 2.f - 2.f * kPi * fraction * static_cast<float>(i) / static_cast<float>(steps);
        CCPoint p = {c.x + radius * std::cos(a), c.y + radius * std::sin(a)};
        d->drawSegment(prev, p, width / 2.f, color);
        prev = p;
    }
}

float objectScale() {
    return static_cast<float>(Game::layout().fieldW / 512.0);
}

} // namespace

Overlay* Overlay::create() {
    auto ret = new Overlay();
    if (ret->init()) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

bool Overlay::init() {
    if (!CCNode::init()) return false;
    auto win = CCDirector::sharedDirector()->getWinSize();
    this->setContentSize(win);
    this->setID("overlay"_spr);

    m_dim = CCLayerColor::create({0, 0, 0, 0}, win.width, win.height);
    this->addChild(m_dim, 0);

    m_draw = CCDrawNode::create();
    m_draw->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
    this->addChild(m_draw, 1);

    m_numberLayer = CCNode::create();
    this->addChild(m_numberLayer, 2);

    m_top = CCDrawNode::create();
    m_top->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
    this->addChild(m_top, 3);

    m_combo = CCLabelBMFont::create("", "bigFont.fnt");
    m_combo->setAnchorPoint({0.f, 0.f});
    m_combo->setPosition({8.f, 6.f});
    m_combo->setScale(0.45f);
    m_combo->setOpacity(220);
    this->addChild(m_combo, 4);

    m_accuracy = CCLabelBMFont::create("", "bigFont.fnt");
    m_accuracy->setAnchorPoint({1.f, 1.f});
    m_accuracy->setPosition({win.width - 8.f, win.height - 6.f});
    m_accuracy->setScale(0.32f);
    m_accuracy->setOpacity(200);
    this->addChild(m_accuracy, 4);

    m_rank = CCLabelBMFont::create("", "bigFont.fnt");
    m_rank->setPosition({win.width / 2.f, win.height / 2.f + 18.f});
    m_rank->setVisible(false);
    this->addChild(m_rank, 5);

    m_resultLine = CCLabelBMFont::create("", "bigFont.fnt");
    m_resultLine->setPosition({win.width / 2.f, win.height / 2.f - 26.f});
    m_resultLine->setScale(0.4f);
    m_resultLine->setVisible(false);
    this->addChild(m_resultLine, 5);

    m_barLabel = CCLabelBMFont::create("", "bigFont.fnt");
    m_barLabel->setAnchorPoint({0.f, 0.5f});
    m_barLabel->setScale(0.26f);
    m_barLabel->setOpacity(210);
    this->addChild(m_barLabel, 4);
    return true;
}

CCLabelBMFont* Overlay::number(size_t index) {
    while (m_numbers.size() <= index) {
        auto label = CCLabelBMFont::create("1", "bigFont.fnt");
        m_numberLayer->addChild(label);
        m_numbers.push_back(label);
    }
    return m_numbers[index];
}

void Overlay::onMapChanged() {
    m_fx.clear();
    m_errors.clear();
    m_hitAt.clear();
    m_results = false;
    m_rank->setVisible(false);
    m_resultLine->setVisible(false);
}

void Overlay::onReset() {
    onMapChanged();
}

void Overlay::showResults() {
    m_results = true;
    m_resultsTime = geode::utils::getInputTimestamp();
    // the level stops updating at the end; keep the result card animating on our own
    this->scheduleUpdate();
}

void Overlay::update(float) {
    if (m_results) refresh();
    else this->unscheduleUpdate();
}

void Overlay::refresh() {
    auto& game = Game::get();
    auto const& cfg = config();
    double const realNow = geode::utils::getInputTimestamp();
    double const t = game.levelTime() - cfg.offsetSeconds;
    float const scale = objectScale();

    m_dim->setOpacity(game.hasMap() ? static_cast<GLubyte>(std::clamp(cfg.dim, 0.f, 1.f) * 255.f) : 0);
    m_draw->clear();
    m_top->clear();
    for (auto* label : m_numbers) label->setVisible(false);

    if (!game.hasMap()) {
        m_combo->setString("");
        m_accuracy->setString("");
        m_barLabel->setString("");
        return;
    }

    for (auto const& e : game.takeEvents()) {
        auto const& obj = game.map().objects[e.object];
        // the press: a circle's only event, a hold's or slider's first
        if (e.judgement != mc::Judgement::Miss && (obj.isLong() ? e.sliderHead : true)) m_hitAt[e.object] = e.offset;
        if (e.sliderHead) continue;
        m_fx.push_back({e.pos, e.judgement, realNow, obj.comboColor, e.judgement != mc::Judgement::Miss});
        if (e.judgement != mc::Judgement::Miss) m_errors.push_back({e.offset, realNow, e.judgement});
    }
    while (!m_fx.empty() && realNow - m_fx.front().time > 0.6) m_fx.pop_front();
    while (m_errors.size() > 24 || (!m_errors.empty() && realNow - m_errors.front().time > 3.0)) m_errors.pop_front();

    drawObjects(t, scale);
    drawEffects(realNow, scale);
    if (cfg.showHud) drawHud(t);
    else {
        m_combo->setString("");
        m_accuracy->setString("");
    }
    if (cfg.showKeys) drawKeys();
    if (cfg.showErrorMeter) drawErrorMeter(realNow);
    if (cfg.showTimingBar) drawTimingBar(t);
    else m_barLabel->setString("");
#ifndef GEODE_IS_MOBILE
    drawCursor(realNow);
#endif
    updateResults(realNow);
}

void Overlay::drawObjects(double t, float scale) {
    auto& game = Game::get();
    auto const& map = game.map();
    auto const& session = game.session();
    auto const& objs = map.objects;
    float const r = map.radius * scale;
    double const approach = map.approachTime;
    double const fadeIn = std::max(0.05, map.fadeInTime);

    // collect visible objects, then draw later ones first so earlier ones sit on top.
    // Times come from the session: a click that landed off can have moved the notes after it.
    std::vector<size_t> visible;
    for (size_t i = session.firstActive(); i < objs.size(); ++i) {
        auto const& o = objs[i];
        if (o.time - approach > t + 0.25) break;
        if (session.timeOf(i) - approach > t) continue;
        auto state = session.runtime(i).state;
        if (state == mc::ObjectState::Done || state == mc::ObjectState::Skipped) continue;
        visible.push_back(i);
    }

    size_t numberIndex = 0;
    for (auto it = visible.rbegin(); it != visible.rend(); ++it) {
        size_t const i = *it;
        auto const& o = objs[i];
        auto const& rt = session.runtime(i);
        bool const holding = rt.state == mc::ObjectState::Holding;
        ccColor4F const color = kCombo[o.comboColor % 4];
        double const due = session.timeOf(i);
        double const local = session.localTime(i, t);   // t on the note's own clock

        float a = static_cast<float>((t - (due - approach)) / fadeIn);
        if (!holding && t > due) a *= static_cast<float>(1.0 - (t - due) / std::max(0.02, o.lateLimit()));
        a = std::clamp(a, 0.f, 1.f);
        if (a <= 0.f) continue;

        CCPoint const head = Game::toCocos(o.pos);

        if (o.isSlider()) {
            // body: white edge, darker fill, drawn as a fat polyline
            auto const& path = o.path;
            for (size_t k = 1; k < path.size(); ++k) {
                m_draw->drawSegment(Game::toCocos(path[k - 1]), Game::toCocos(path[k]), r, white(0.75f * a));
            }
            ccColor4F body = {color.r * 0.35f, color.g * 0.35f, color.b * 0.35f, 0.85f * a};
            for (size_t k = 1; k < path.size(); ++k) {
                m_draw->drawSegment(Game::toCocos(path[k - 1]), Game::toCocos(path[k]), r * 0.86f, body);
            }
            ring(m_draw, Game::toCocos(o.endPosition()), r * 0.86f, r * 0.08f, white(0.6f * a));
        }

        if (!holding || !o.isSlider()) {
            // the circle: flat fill and a white edge
            m_draw->drawDot(head, r * 0.9f, alpha(color, 0.9f * a));
            ring(m_draw, head, r * 0.9f, r * 0.09f, white(a));
            auto* label = number(numberIndex++);
            label->setString(fmt::format("{}", o.comboNumber).c_str());
            label->setPosition(head);
            label->setScale(r / 46.f);
            label->setOpacity(static_cast<GLubyte>(255.f * a));
            label->setVisible(true);
        }

        if (o.isHold()) {
            // hold circle: a track around it, and while held a ring that fills to the release
            float const R = r * 1.22f;
            ring(m_draw, head, R, r * 0.07f, white(0.28f * a));
            if (holding) {
                float p = static_cast<float>(o.holdProgress(local));
                arc(m_draw, head, R, r * 0.17f, p, color);
                if (p >= 1.f) ring(m_draw, head, R, r * 0.2f, white(0.9f));  // full: let go
            }
        }

        if (o.isSlider() && t >= due) {
            CCPoint ball = Game::toCocos(o.positionAt(local));
            m_draw->drawDot(ball, r * 0.75f, alpha(color, holding ? 1.f : 0.5f));
            ring(m_draw, ball, r * 0.75f, r * 0.08f, white(1.f));
            if (holding) ring(m_draw, ball, r * 1.9f, r * 0.05f, white(0.5f));
        }

        if (t < due && !holding) {
            // approach ring
            float k = static_cast<float>((due - t) / approach);
            ring(m_draw, head, r * (1.f + 2.6f * k), std::max(1.2f, r * 0.06f), alpha(color, a));
        }
    }
}

void Overlay::drawEffects(double realNow, float scale) {
    auto const& map = Game::get().map();
    float const r = map.radius * scale;
    for (auto const& fx : m_fx) {
        float const age = static_cast<float>(realNow - fx.time);
        CCPoint const c = Game::toCocos(fx.pos);
        if (fx.burst && age < 0.18f) {
            // the hit circle swells and fades
            float p = age / 0.18f;
            ring(m_draw, c, r * (0.9f + 0.45f * p), r * 0.09f, white(1.f - p));
        }
        float const life = 0.45f;
        if (age > life) continue;
        float const fade = 1.f - age / life;
        switch (fx.judgement) {
            case mc::Judgement::Ok:
            case mc::Judgement::Meh:
                m_top->drawDot({c.x, c.y - r * 0.2f}, r * 0.16f, alpha(judgementColor(fx.judgement), fade));
                break;
            case mc::Judgement::Miss: {
                float s = r * 0.35f;
                auto col = alpha(judgementColor(mc::Judgement::Miss), fade);
                m_top->drawSegment({c.x - s, c.y - s}, {c.x + s, c.y + s}, r * 0.07f, col);
                m_top->drawSegment({c.x - s, c.y + s}, {c.x + s, c.y - s}, r * 0.07f, col);
            } break;
            default: break;
        }
    }
}

void Overlay::drawCursor(double realNow) {
    auto& game = Game::get();
    auto const& trail = game.trail();
    size_t const n = trail.size();
    for (size_t i = 0; i < n; ++i) {
        float age = static_cast<float>(realNow - trail[i].time) / 0.12f;
        m_top->drawDot(Game::toCocos(trail[i].pos), 3.2f, {1.f, 0.85f, 0.55f, 0.45f * (1.f - age)});
    }
    CCPoint c = Game::toCocos(game.cursor());
    m_top->drawDot(c, 5.5f, {1.f, 0.9f, 0.7f, 0.95f});
    ring(m_top, c, 7.5f, 1.2f, white(0.85f), 24);
}

void Overlay::drawHud(double t) {
    auto& game = Game::get();
    auto const& stats = game.session().stats();
    auto const& map = game.map();
    auto win = this->getContentSize();

    m_combo->setString(stats.combo > 0 ? fmt::format("{}x", stats.combo).c_str() : "");
    m_accuracy->setString(stats.judged() > 0 ? fmt::format("{:.2f}%", stats.accuracy() * 100.0).c_str() : "");

    // progress: one thin line along the top edge
    double start = map.startTime(), end = map.endTime();
    float frac = end > start ? static_cast<float>(std::clamp((t - start) / (end - start), 0.0, 1.0)) : 0.f;
    if (frac > 0.f) m_top->drawSegment({0.f, win.height - 1.f}, {win.width * frac, win.height - 1.f}, 1.f, white(0.35f));
}

void Overlay::drawKeys() {
    auto& game = Game::get();
    auto win = this->getContentSize();
    float const size = 11.f;
    float const x = win.width - 12.f;
    for (int k = 0; k < 4; ++k) {
        float y = win.height / 2.f + (1.5f - static_cast<float>(k)) * (size + 5.f);
        CCPoint lo = {x - size / 2.f, y - size / 2.f}, hi = {x + size / 2.f, y + size / 2.f};
        bool held = game.keyHeld(k);
        m_top->drawRect(lo, hi, held ? ccColor4F{1.f, 0.85f, 0.55f, 0.9f} : kClear, 1.f, white(held ? 0.9f : 0.4f));
    }
}

void Overlay::drawErrorMeter(double realNow) {
    auto const& map = Game::get().map();
    if (map.objects.empty()) return;
    auto win = this->getContentSize();
    // scale by the typical windows of this map
    double w300 = 0, w100 = 0, w50 = 0;
    for (auto const& o : map.objects) {
        w300 += o.w300;
        w100 += o.w100;
        w50 += o.w50;
    }
    double n = static_cast<double>(map.objects.size());
    w300 /= n;
    w100 /= n;
    w50 /= n;
    float const half = 70.f;
    float const y = 10.f;
    float const cx = win.width / 2.f;
    auto px = [&](double off) { return cx + static_cast<float>(std::clamp(off / w50, -1.0, 1.0)) * half; };
    auto band = [&](double w, ccColor4F c) {
        m_top->drawRect({px(-w), y - 2.f}, {px(w), y + 2.f}, c, 0.f, kClear);
    };
    band(w50, alpha(judgementColor(mc::Judgement::Meh), 0.35f));
    band(w100, alpha(judgementColor(mc::Judgement::Ok), 0.4f));
    band(w300, alpha(judgementColor(mc::Judgement::Great), 0.45f));
    m_top->drawSegment({cx, y - 5.f}, {cx, y + 5.f}, 0.6f, white(0.8f));
    for (auto const& e : m_errors) {
        float fade = 1.f - static_cast<float>((realNow - e.time) / 3.0);
        float x = px(e.offset);
        m_top->drawSegment({x, y - 4.f}, {x, y + 4.f}, 0.7f, alpha(judgementColor(e.judgement), fade));
    }
}

void Overlay::drawTimingBar(double t) {
    auto& game = Game::get();
    auto const& map = game.map();
    auto const& session = game.session();
    auto const& objs = map.objects;
    m_barLabel->setString("");
    if (objs.empty()) return;
    auto win = this->getContentSize();
    // a fixed scale for every map: the widest window there is (max300 * 2.5) about fills it
    double const span = 0.16;                   // seconds shown on each side of the now line
    float const half = std::min(110.f, win.height * 0.34f);
    float const k = half / static_cast<float>(span);
    float const x = 12.f, w = 10.f;
    float const cy = win.height / 2.f;
    float const top = cy + half, bottom = cy - half;
    m_top->drawRect({x - w / 2.f, bottom}, {x + w / 2.f, top}, {0.f, 0.f, 0.f, 0.35f}, 0.6f, white(0.22f));

    // time runs down: a note's block sits above the line until it's due, and its early side (the
    // bottom) reaches the line first. A press `offset` seconds off lands `offset * k` from its middle.
    auto zone = [&](float lo, float hi, ccColor4F c) {
        lo = std::max(lo, bottom);
        hi = std::min(hi, top);
        if (hi > lo) m_top->drawRect({x - w / 2.f + 1.f, lo}, {x + w / 2.f - 1.f, hi}, c, 0.f, kClear);
    };
    // the next note to hit gets its full 300 / 100 / 50 zones; later ones only a faint 300 zone and
    // pressed ones only their middle and the tick (in bot spam the windows overlap a lot)
    auto from = std::lower_bound(objs.begin(), objs.end(), t - span - 1.0,
        [](mc::HitObject const& o, double v) { return o.time < v; });
    size_t const first = static_cast<size_t>(from - objs.begin());
    size_t next = SIZE_MAX;
    for (size_t i = first; i < objs.size() && objs[i].time <= t + span + 1.0; ++i) {
        if (session.runtime(i).state == mc::ObjectState::Pending) { next = i; break; }
    }
    auto draw = [&](size_t i) {
        auto const& o = objs[i];
        bool const pressed = session.runtime(i).state != mc::ObjectState::Pending;
        float const c = cy + static_cast<float>(session.timeOf(i) - t) * k;
        if (c - o.w50 * k > top || c + o.lateLimit() * k < bottom) return;
        if (i == next) {
            zone(c - static_cast<float>(o.w50) * k, c + static_cast<float>(o.hit50(1.0)) * k, white(0.18f));
            zone(c - static_cast<float>(o.w100) * k, c + static_cast<float>(o.hit100(1.0)) * k, white(0.34f));
            zone(c - static_cast<float>(o.w300) * k, c + static_cast<float>(o.hit300(1.0)) * k, white(0.6f));
        } else if (!pressed) {
            zone(c - static_cast<float>(o.w300) * k, c + static_cast<float>(o.hit300(1.0)) * k, white(0.14f));
        }
        if (c >= bottom && c <= top) m_top->drawSegment({x - w / 2.f + 1.f, c}, {x + w / 2.f - 1.f, c}, 0.35f, white(pressed ? 0.35f : 0.9f));
        if (auto it = m_hitAt.find(i); it != m_hitAt.end()) {
            float const y = c + static_cast<float>(it->second) * k;
            if (y >= bottom && y <= top) m_top->drawSegment({x - w / 2.f - 2.5f, y}, {x + w / 2.f + 2.5f, y}, 0.7f, white(0.95f));
        }
    };
    for (size_t i = first; i < objs.size() && objs[i].time <= t + span + 1.0; ++i) {
        if (i != next) draw(i);
    }
    if (next != SIZE_MAX) draw(next);   // on top
    m_top->drawSegment({x - w / 2.f - 4.f, cy}, {x + w / 2.f + 4.f, cy}, 0.8f, white(0.95f));

    // the next note's window in GD frames, beside its block
    if (next != SIZE_MAX) {
        auto const& o = objs[next];
        std::string text;
        if (o.earlyFrames >= 0 && o.lateFrames >= 0) {
            if (o.earlyFrames == 0 && o.lateFrames == 0) text = "1f";
            else if (o.earlyFrames == o.lateFrames) text = fmt::format("+-{}f", o.earlyFrames);
            else text = fmt::format("-{} +{}f", o.earlyFrames, o.lateFrames);
        } else if (o.frameWindow > 0.0) {
            text = fmt::format("~{}f", static_cast<int>(std::lround(o.frameWindow * 240.0 / o.windowFps)));
        }
        float const c = std::clamp(cy + static_cast<float>(session.timeOf(next) - t) * k, bottom + 4.f, top - 4.f);
        m_barLabel->setString(text.c_str());
        m_barLabel->setPosition({x + w / 2.f + 5.f, c});
    }
}

void Overlay::updateResults(double realNow) {
    if (!m_results) return;
    auto const& stats = Game::get().session().stats();
    auto rank = stats.rank();
    ccColor3B color = {255, 255, 255};
    if (rank == "SS" || rank == "S") color = {255, 214, 102};
    else if (rank == "A") color = {120, 230, 120};
    else if (rank == "B") color = {100, 180, 255};
    else if (rank == "C") color = {200, 140, 255};
    else color = {255, 90, 90};
    float p = std::clamp(static_cast<float>(realNow - m_resultsTime) / 0.35f, 0.f, 1.f);
    m_rank->setString(rank.c_str());
    m_rank->setColor(color);
    m_rank->setScale(1.6f + 0.6f * (1.f - p));
    m_rank->setOpacity(static_cast<GLubyte>(255 * p));
    m_rank->setVisible(true);
    m_resultLine->setString(fmt::format("{:.2f}%   {}x", stats.accuracy() * 100.0, stats.maxCombo).c_str());
    m_resultLine->setOpacity(static_cast<GLubyte>(230 * p));
    m_resultLine->setVisible(true);
}

} // namespace mcmod
