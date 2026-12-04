#include "MapPopup.hpp"

#include "../Config.hpp"
#include "../Game.hpp"
#include "../Measure.hpp"
#include "TabletPopup.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/CCMenuItemSpriteExtra.hpp>
#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>

using namespace geode::prelude;

namespace mcmod {

namespace {

CCLabelBMFont* smallLabel(char const* text, float scale, CCPoint pos, CCPoint anchor = {0.f, 0.5f}) {
    auto label = CCLabelBMFont::create(text, "bigFont.fnt");
    label->setScale(scale);
    label->setAnchorPoint(anchor);
    label->setPosition(pos);
    return label;
}

CCMenuItemSpriteExtra* textButton(char const* text, CCObject* target, SEL_MenuHandler selector, float scale = 0.55f) {
    auto sprite = ButtonSprite::create(text, "goldFont.fnt", "GJ_button_04.png", scale);
    return CCMenuItemSpriteExtra::create(sprite, target, selector);
}

void fitLabel(CCLabelBMFont* label, std::string const& text, float maxWidth, float scale) {
    label->setString(text.c_str());
    label->setScale(scale);
    float w = label->getContentSize().width * scale;
    if (w > maxWidth) label->setScale(scale * maxWidth / w);
}

} // namespace

MapPopup* MapPopup::create() {
    auto ret = new MapPopup();
    if (ret->initPopup()) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

bool MapPopup::initPopup() {
    if (!Popup::init(300.f, 200.f)) return false;
    this->setTitle("Macro Circles");
    this->setID("map-popup"_spr);

    auto size = m_mainLayer->getContentSize();
    auto menu = CCMenu::create();
    menu->setPosition({0.f, 0.f});
    menu->setContentSize(size);
    m_mainLayer->addChild(menu, 2);

    // macro
    m_mainLayer->addChild(smallLabel("Macro", 0.35f, {18.f, 142.f}));
    m_macroLabel = smallLabel("", 0.3f, {80.f, 142.f});
    m_mainLayer->addChild(m_macroLabel);
    auto loadMacro = textButton("Load", this, menu_selector(MapPopup::onLoadMacro));
    loadMacro->setPosition({size.width - 38.f, 142.f});
    menu->addChild(loadMacro);

    // frame windows (optional: without them windows are estimated from the clicks)
    m_mainLayer->addChild(smallLabel("Windows", 0.35f, {18.f, 112.f}));
    m_windowsLabel = smallLabel("", 0.3f, {80.f, 112.f});
    m_mainLayer->addChild(m_windowsLabel);
    auto loadWindows = textButton("Load", this, menu_selector(MapPopup::onLoadWindows), 0.5f);
    loadWindows->setPosition({size.width - 36.f, 112.f});
    menu->addChild(loadWindows);
    // or find them in the level: replay the macro with each click moved until it dies
    auto measure = textButton("Measure", this, menu_selector(MapPopup::onMeasure), 0.5f);
    measure->setPosition({size.width - 96.f, 112.f});
    menu->addChild(measure);
    auto clearSprite = CCSprite::createWithSpriteFrameName("GJ_deleteIcon_001.png");
    clearSprite->setScale(0.45f);
    auto clearWindows = CCMenuItemSpriteExtra::create(clearSprite, this, menu_selector(MapPopup::onClearWindows));
    clearWindows->setPosition({size.width - 146.f, 112.f});
    menu->addChild(clearWindows);

    // layout difficulty: slider + number field, linked both ways
    m_mainLayer->addChild(smallLabel("Layout", 0.35f, {18.f, 80.f}));
    m_layoutStart = static_cast<float>(config().gen.layoutDifficulty);
    m_layoutSlider = SliderNode::create([](SliderNode*, float) {});
    m_layoutSlider->setMin(0.f);
    m_layoutSlider->setMax(10.f);
    m_layoutSlider->setSnapStep(0.1f);
    m_layoutSlider->setValue(m_layoutStart);
    m_layoutSlider->setScale(0.7f);
    m_layoutSlider->setPosition({150.f, 80.f});
    m_mainLayer->addChild(m_layoutSlider);

    m_layoutInput = TextInput::create(54.f, "5.0");
    m_layoutInput->setCommonFilter(CommonFilter::UFloat);
    m_layoutInput->setMaxCharCount(4);
    m_layoutInput->setScale(0.7f);
    m_layoutInput->setPosition({size.width - 38.f, 80.f});
    m_mainLayer->addChild(m_layoutInput);
    m_layoutSlider->linkTextInput(m_layoutInput, 1);
    m_layoutInput->setString(fmt::format("{:.1f}", m_layoutStart));

    // what came out
    m_infoLabel = smallLabel("", 0.28f, {size.width / 2.f, 52.f}, {0.5f, 0.5f});
    m_infoLabel->setColor({200, 200, 200});
    m_mainLayer->addChild(m_infoLabel);

    // controls
#ifdef GEODE_IS_DESKTOP
    auto tablet = textButton("Tablet", this, menu_selector(MapPopup::onTablet), 0.5f);
    tablet->setPosition({size.width / 2.f - 50.f, 22.f});
    menu->addChild(tablet);
    auto keys = textButton("Keys", this, menu_selector(MapPopup::onSettings), 0.5f);
    keys->setPosition({size.width / 2.f + 50.f, 22.f});
    menu->addChild(keys);
#else
    auto keys = textButton("Settings", this, menu_selector(MapPopup::onSettings), 0.5f);
    keys->setPosition({size.width / 2.f, 22.f});
    menu->addChild(keys);
#endif

    refreshLabels();
    this->scheduleUpdate();
    return true;
}

void MapPopup::refreshLabels() {
    auto& game = Game::get();
    fitLabel(m_macroLabel, game.hasMacro() ? game.macroName() : std::string("none"), 130.f, 0.3f);
    m_macroLabel->setColor(game.hasMacro() ? ccColor3B{255, 255, 255} : ccColor3B{150, 150, 150});
    fitLabel(m_windowsLabel, game.windowsName().empty() ? std::string("from clicks") : game.windowsName(), 62.f, 0.3f);
    m_windowsLabel->setColor(game.windowsName().empty() ? ccColor3B{150, 150, 150} : ccColor3B{255, 255, 255});

    std::string info;
    if (game.hasMap()) {
        auto const& map = game.map();
        size_t circles = map.objects.size() - map.holds - map.sliders;
        info = fmt::format("{} circles  {} holds", circles, map.holds);
        if (map.sliders) info += fmt::format("  {} sliders", map.sliders);
        if (map.bpm > 0) info += fmt::format("  {:.0f} bpm", map.bpm);
        else if (game.songLoading()) info += "  reading song...";
    } else if (game.hasMacro()) {
        info = "open a level to build the map";
    }
    m_infoLabel->setString(info.c_str());
}

void MapPopup::update(float) {
    refreshLabels();
}

void MapPopup::onClose(CCObject* sender) {
    float value = std::clamp(m_layoutSlider->getValue(), 0.f, 10.f);
    if (std::abs(value - m_layoutStart) > 1e-3f) setLayoutDifficulty(value);
    Popup::onClose(sender);
}

void MapPopup::onLoadMacro(CCObject*) {
    file::FilePickOptions options;
    options.filters.push_back({"Macros", {"*.gdr2", "*.gdr", "*.json", "*.zbf", "*.txt"}});
    Ref<MapPopup> self = this;
    async::spawn(file::pick(file::PickMode::OpenFile, options), [self](Result<std::optional<asp::fs::Path>> result) {
        if (!result.isOk() || !result.unwrap().has_value()) return;
        std::string error;
        auto& game = Game::get();
        if (!game.loadMacro(result.unwrap()->string(), error)) {
            FLAlertLayer::create("Macro", fmt::format("Couldn't load it: {}", error), "OK")->show();
        } else if (game.windowsName().empty() && Measurer::get().blocker().empty()) {
            // no windows for this macro yet: offer to find them now
            createQuickPopup("Frame windows",
                "Measure how many frames each click of this macro has? The level replays it behind a "
                "cover; long levels take a few minutes. Without it the windows are guessed from the clicks.",
                "Later", "Measure", 340.f, [self](FLAlertLayer*, bool measure) {
                    if (!measure) return;
                    if (self->getParent()) self->onClose(nullptr);
                    std::string error;
                    if (!Measurer::get().start(error)) FLAlertLayer::create("Frame windows", error, "OK")->show();
                });
        }
        if (self->getParent()) self->refreshLabels();
    });
}

void MapPopup::onLoadWindows(CCObject*) {
    file::FilePickOptions options;
    options.filters.push_back({"Frame windows", {"*.fwc", "*.json"}});
    Ref<MapPopup> self = this;
    async::spawn(file::pick(file::PickMode::OpenFile, options), [self](Result<std::optional<asp::fs::Path>> result) {
        if (!result.isOk() || !result.unwrap().has_value()) return;
        std::string error;
        if (!Game::get().loadWindows(result.unwrap()->string(), error)) {
            FLAlertLayer::create("Frame windows", fmt::format("Couldn't load them: {}", error), "OK")->show();
        }
        if (self->getParent()) self->refreshLabels();
    });
}

void MapPopup::onClearWindows(CCObject*) {
    Game::get().clearWindows();
    refreshLabels();
}

void MapPopup::onMeasure(CCObject*) {
    // the measurement runs in the level: close this first, the prompt comes up over the pause menu
    this->onClose(nullptr);
    Measurer::get().prompt();
}

void MapPopup::onTablet(CCObject*) {
    if (auto popup = TabletPopup::create()) popup->show();
}

void MapPopup::onSettings(CCObject*) {
    openSettingsPopup(Mod::get(), false);
}

} // namespace mcmod
