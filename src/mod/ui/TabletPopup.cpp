#include "TabletPopup.hpp"

#include "../Config.hpp"
#include "../Game.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/CCMenuItemSpriteExtra.hpp>

#include <cmath>

using namespace geode::prelude;

namespace mcmod {

namespace {

constexpr double kPi = 3.14159265358979323846;

CCLabelBMFont* label(char const* text, float scale, CCPoint pos, CCPoint anchor = {0.f, 0.5f}) {
    auto l = CCLabelBMFont::create(text, "bigFont.fnt");
    l->setScale(scale);
    l->setAnchorPoint(anchor);
    l->setPosition(pos);
    return l;
}

CCMenuItemSpriteExtra* textButton(char const* text, CCObject* target, SEL_MenuHandler selector) {
    auto sprite = ButtonSprite::create(text, "goldFont.fnt", "GJ_button_04.png", 0.45f);
    return CCMenuItemSpriteExtra::create(sprite, target, selector);
}

ccColor4F const kClear = {0.f, 0.f, 0.f, 0.f};

} // namespace

TabletPopup* TabletPopup::create() {
    auto ret = new TabletPopup();
    if (ret->initPopup()) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

bool TabletPopup::initPopup() {
    if (!Popup::init(400.f, 250.f)) return false;
    this->setTitle("Tablet area");
    this->setID("tablet-popup"_spr);

    m_area = config().input.area;
    m_target = config().input.target;

    auto size = m_mainLayer->getContentSize();
    m_box = CCRect(16.f, 52.f, 210.f, 150.f);

    auto frame = CCDrawNode::create();
    frame->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
    frame->drawRect(m_box, {0.f, 0.f, 0.f, 0.35f}, 0.f, kClear);
    m_mainLayer->addChild(frame, 0);

    m_preview = CCDrawNode::create();
    m_preview->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
    m_mainLayer->addChild(m_preview, 1);

    auto menu = CCMenu::create();
    menu->setPosition({0.f, 0.f});
    menu->setContentSize(size);
    m_mainLayer->addChild(menu, 3);

    // number fields: two columns
    struct Row { char const* name; Field a; Field b; };
    Row const rows[] = {
        {"Tablet", TabletW, TabletH},
        {"Area", AreaW, AreaH},
        {"Center", CenterX, CenterY},
        {"Rotate", Rotation, FieldCount},
    };
    float y = 196.f;
    float const x0 = 240.f;
    for (auto const& row : rows) {
        m_mainLayer->addChild(label(row.name, 0.28f, {x0, y}));
        for (int c = 0; c < 2; ++c) {
            Field f = c == 0 ? row.a : row.b;
            if (f == FieldCount) continue;
            auto input = TextInput::create(48.f, "0");
            input->setCommonFilter(f == Rotation ? CommonFilter::Float : kUnsignedFloatFilter);
            input->setMaxCharCount(6);
            input->setScale(0.62f);
            input->setPosition({x0 + 78.f + 38.f * static_cast<float>(c), y});
            // apply on Enter / when leaving the field, so a half-typed number never clamps the area
#if MC_GD_2081
            input->setDelegate(this, static_cast<int>(f));
#else
            input->setEnterCallback([this, f](std::string const& text) { this->onField(f, text); });
            input->setFocusCallback([this, f, input](TextInput::FocusState state) {
                if (state == TextInput::FocusState::Unfocused) this->onField(f, input->getString());
            });
#endif
            m_mainLayer->addChild(input, 2);
            m_fields[f] = input;
        }
        y -= 28.f;
    }
    m_mainLayer->addChild(label("mm", 0.22f, {x0 + 78.f, y + 10.f}, {0.5f, 0.5f}));

    // toggles
    m_lockToggle = CCMenuItemToggler::createWithStandardSprites(this, menu_selector(TabletPopup::onLock), 0.5f);
    m_lockToggle->setPosition({x0 + 8.f, 72.f});
    m_lockToggle->toggle(m_area.lockAspect);
    menu->addChild(m_lockToggle);
    m_mainLayer->addChild(label("Keep screen ratio", 0.26f, {x0 + 22.f, 72.f}));

    m_playfieldToggle = CCMenuItemToggler::createWithStandardSprites(this, menu_selector(TabletPopup::onPlayfield), 0.5f);
    m_playfieldToggle->setPosition({x0 + 8.f, 50.f});
    m_playfieldToggle->toggle(m_target == mc::MapTarget::Playfield);
    menu->addChild(m_playfieldToggle);
    m_mainLayer->addChild(label("Playfield only", 0.26f, {x0 + 22.f, 50.f}));

    // quick actions
    auto full = textButton("Full", this, menu_selector(TabletPopup::onFull));
    full->setPosition({m_box.getMidX() - 62.f, 30.f});
    menu->addChild(full);
    auto center = textButton("Center", this, menu_selector(TabletPopup::onCenter));
    center->setPosition({m_box.getMidX(), 30.f});
    menu->addChild(center);
    auto reset = textButton("Reset", this, menu_selector(TabletPopup::onReset));
    reset->setPosition({m_box.getMidX() + 62.f, 30.f});
    menu->addChild(reset);

    apply(true);
    this->scheduleUpdate();
    return true;
}

double TabletPopup::targetAspect() const {
    if (m_target == mc::MapTarget::Playfield) return 512.0 / 384.0;
    auto win = CCDirector::sharedDirector()->getWinSize();
    return win.height > 0 ? win.width / win.height : 16.0 / 9.0;
}

float TabletPopup::previewScale() const {
    float sx = (m_box.size.width - 12.f) / static_cast<float>(m_area.tabletWidth);
    float sy = (m_box.size.height - 12.f) / static_cast<float>(m_area.tabletHeight);
    return std::min(sx, sy);
}

CCPoint TabletPopup::toPreview(double xmm, double ymm) const {
    float k = previewScale();
    float w = static_cast<float>(m_area.tabletWidth) * k, h = static_cast<float>(m_area.tabletHeight) * k;
    float ox = m_box.getMidX() - w / 2.f, oy = m_box.getMidY() - h / 2.f;
    // tablet millimetres have y going down; the preview has y going up
    return {ox + static_cast<float>(xmm) * k, oy + h - static_cast<float>(ymm) * k};
}

mc::Vec2 TabletPopup::fromPreview(CCPoint p) const {
    float k = previewScale();
    float w = static_cast<float>(m_area.tabletWidth) * k, h = static_cast<float>(m_area.tabletHeight) * k;
    float ox = m_box.getMidX() - w / 2.f, oy = m_box.getMidY() - h / 2.f;
    return {(p.x - ox) / k, (oy + h - p.y) / k};
}

void TabletPopup::apply(bool updateFields) {
    m_area = mc::sanitizeArea(m_area, targetAspect());
    saveTabletArea(m_area, m_target);
    if (updateFields) writeFields();
    redraw();
}

void TabletPopup::writeFields() {
    double const values[FieldCount] = {
        m_area.tabletWidth, m_area.tabletHeight, m_area.width, m_area.height,
        m_area.centerX, m_area.centerY, m_area.rotation,
    };
    for (int f = 0; f < FieldCount; ++f) {
        if (!m_fields[f]) continue;
        m_fields[f]->setString(fmt::format("{:.1f}", values[f]), false);
    }
}

#if MC_GD_2081
void TabletPopup::textInputClosed(CCTextInputNode* node) {
    int f = node ? node->getTag() : -1;
    if (f >= 0 && f < FieldCount && m_fields[f]) onField(static_cast<Field>(f), m_fields[f]->getString());
}

void TabletPopup::enterPressed(CCTextInputNode* node) {
    textInputClosed(node);
}
#endif

void TabletPopup::onField(Field field, std::string const& text) {
    double v = 0.0;
    try {
        v = std::stod(text);
    } catch (...) {
        writeFields();  // not a number: put the old value back
        return;
    }
    double const aspect = targetAspect();
    switch (field) {
        case TabletW: m_area.tabletWidth = v; break;
        case TabletH: m_area.tabletHeight = v; break;
        case AreaW: m_area.width = v; break;
        case AreaH:
            m_area.height = v;
            if (m_area.lockAspect) m_area.width = v * aspect;  // height drives width while locked
            break;
        case CenterX: m_area.centerX = v; break;
        case CenterY: m_area.centerY = v; break;
        case Rotation: m_area.rotation = v; break;
        default: break;
    }
    apply(true);
}

void TabletPopup::onLock(CCObject*) {
    // the toggler flips after the callback
    m_area.lockAspect = !m_lockToggle->isToggled();
    apply(true);
}

void TabletPopup::onPlayfield(CCObject*) {
    m_target = m_playfieldToggle->isToggled() ? mc::MapTarget::Screen : mc::MapTarget::Playfield;
    apply(true);
}

void TabletPopup::onFull(CCObject*) {
    m_area.width = m_area.tabletWidth;
    m_area.height = m_area.tabletHeight;
    m_area.rotation = 0.0;
    m_area.centerX = m_area.tabletWidth / 2.0;
    m_area.centerY = m_area.tabletHeight / 2.0;
    apply(true);
}

void TabletPopup::onCenter(CCObject*) {
    m_area.centerX = m_area.tabletWidth / 2.0;
    m_area.centerY = m_area.tabletHeight / 2.0;
    apply(true);
}

void TabletPopup::onReset(CCObject*) {
    bool lock = m_area.lockAspect;
    m_area = mc::TabletArea{};
    m_area.lockAspect = lock;
    apply(true);
}

void TabletPopup::update(float) {
    redraw();  // live pen position
}

void TabletPopup::redraw() {
    auto* d = m_preview;
    d->clear();

    // the tablet
    auto lo = toPreview(0, m_area.tabletHeight), hi = toPreview(m_area.tabletWidth, 0);
    d->drawRect(lo, hi, {0.16f, 0.16f, 0.2f, 1.f}, 1.f, {1.f, 1.f, 1.f, 0.35f});

    // the mapped area (rotated)
    double const c = std::cos(m_area.rotation * kPi / 180.0), s = std::sin(m_area.rotation * kPi / 180.0);
    auto corner = [&](double ux, double uy) {
        return toPreview(m_area.centerX + ux * c - uy * s, m_area.centerY + ux * s + uy * c);
    };
    double const hw = m_area.width / 2.0, hh = m_area.height / 2.0;
    CCPoint quad[4] = {corner(-hw, -hh), corner(hw, -hh), corner(hw, hh), corner(-hw, hh)};
    d->drawPolygon(quad, 4, {1.f, 0.42f, 0.62f, 0.35f}, 1.f, {1.f, 1.f, 1.f, 0.9f});
    // which way is up on screen
    d->drawSegment(corner(0, -hh), corner(0, -hh * 0.6), 1.2f, {1.f, 1.f, 1.f, 0.9f});

    // with the screen target, show where the playfield lands inside the area
    if (m_target == mc::MapTarget::Screen) {
        mc::InputMapSettings ims;
        ims.area = m_area;
        ims.target = m_target;
        auto layout = Game::layout();
        mc::Vec2 pf[4] = {
            mc::playfieldToTablet({0.f, 0.f}, ims, layout), mc::playfieldToTablet({512.f, 0.f}, ims, layout),
            mc::playfieldToTablet({512.f, 384.f}, ims, layout), mc::playfieldToTablet({0.f, 384.f}, ims, layout),
        };
        CCPoint field[4];
        for (int i = 0; i < 4; ++i) field[i] = toPreview(pf[i].x, pf[i].y);
        d->drawPolygon(field, 4, kClear, 0.6f, {1.f, 1.f, 1.f, 0.45f});
    }

    // the pen, where the driver puts it right now
    double nx = 0, ny = 0;
    if (Game::absolutePointer(nx, ny) && nx >= 0 && nx <= 1 && ny >= 0 && ny <= 1) {
        d->drawDot(toPreview(nx * m_area.tabletWidth, ny * m_area.tabletHeight), 2.5f, {1.f, 0.85f, 0.55f, 1.f});
    }
}

bool TabletPopup::ccTouchBegan(CCTouch* touch, CCEvent* event) {
    auto p = m_mainLayer->convertToNodeSpace(touch->getLocation());
    if (m_box.containsPoint(p)) {
        auto mm = fromPreview(p);
        m_dragging = true;
        m_dragOffset = {mm.x - static_cast<float>(m_area.centerX), mm.y - static_cast<float>(m_area.centerY)};
        return true;
    }
    return Popup::ccTouchBegan(touch, event);
}

void TabletPopup::ccTouchMoved(CCTouch* touch, CCEvent* event) {
    if (!m_dragging) return Popup::ccTouchMoved(touch, event);
    auto mm = fromPreview(m_mainLayer->convertToNodeSpace(touch->getLocation()));
    m_area.centerX = mm.x - m_dragOffset.x;
    m_area.centerY = mm.y - m_dragOffset.y;
    apply(true);
}

void TabletPopup::ccTouchEnded(CCTouch* touch, CCEvent* event) {
    if (!m_dragging) return Popup::ccTouchEnded(touch, event);
    m_dragging = false;
}

} // namespace mcmod
