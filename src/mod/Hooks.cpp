// Game hooks: level lifecycle, the game's input path, and the pause menu button.

#include "Config.hpp"
#include "Game.hpp"
#include "Measure.hpp"
#include "ui/MapPopup.hpp"
#include "Compat.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/UILayer.hpp>
#include <Geode/ui/BasedButtonSprite.hpp>

using namespace geode::prelude;
using namespace mcmod;

class $modify(MCPlayLayer, PlayLayer) {
#if MC_GD_2081
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;
#else
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (!PlayLayer::init(level, dontCreateObjects)) return false;
#endif
        Game::get().attach(this);
        return true;
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        // while measuring, resets are loads of a save: nothing for the map to do
        if (!Measurer::get().active()) Game::get().onReset();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (!Measurer::get().active()) Game::get().onFrame();
    }

    void pauseGame(bool unfocused) {
        if (Measurer::get().onPause(unfocused)) return;
        Game::get().onPause();
        PlayLayer::pauseGame(unfocused);
    }

    void resume() {
        PlayLayer::resume();
        Game::get().onResume();
    }

    void levelComplete() {
        if (Measurer::get().onLevelEnd()) return;   // a replay reached the end: it survived
        PlayLayer::levelComplete();
        Game::get().onComplete();
    }

    void onQuit() {
        Measurer::get().onQuit(this);
        Game::get().detach(this);
        PlayLayer::onQuit();
    }
};

class $modify(MCBaseLayer, GJBaseGameLayer) {
    bool isPlayLayer() {
        return static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this;
    }

    // every GD input (keys, clicks, touches, our forwarded presses) ends up here
    void handleButton(bool down, int button, bool isPlayer1) {
        if (isPlayLayer()) {
            auto& measurer = Measurer::get();
            if (measurer.active()) {
                if (!measurer.injecting()) return;   // only the macro plays while measuring
            } else if (!Game::get().allowGameButton(down, button)) {
                return;
            }
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    void processQueuedButtons(float dt, bool clearInputQueue) {
        GJBaseGameLayer::processQueuedButtons(dt, clearInputQueue);
        if (!isPlayLayer()) return;
        if (Measurer::get().active()) Measurer::get().onQueuedButtons(this);
        else Game::get().playMacro(this);
    }
};

#ifdef GEODE_IS_MOBILE
// Mobile: fingers are the cursor and the keys (osu!-mobile style: tap the circles).
class $modify(MCUILayer, UILayer) {
    struct Fields {
        int touchIds[2] = {-1, -1};
    };

    bool onPauseButton(CCTouch* touch) {
        if (!m_pauseBtn || !m_pauseBtn->getParent()) return false;
        auto local = m_pauseBtn->getParent()->convertToNodeSpace(touch->getLocation());
        auto box = m_pauseBtn->boundingBox();
        // generous margin: the pause button is small
        box.origin.x -= 10.f;
        box.origin.y -= 10.f;
        box.size.width += 20.f;
        box.size.height += 20.f;
        return box.containsPoint(local);
    }

    int slotFor(int id) {
        for (int i = 0; i < 2; ++i) if (m_fields->touchIds[i] == id) return i;
        return -1;
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent* event) {
        auto& game = Game::get();
        if (!game.running() || !config().mouseButtons || onPauseButton(touch)) {
            return UILayer::ccTouchBegan(touch, event);
        }
        int slot = slotFor(-1);
        if (slot < 0) return true;  // a third finger does nothing
        m_fields->touchIds[slot] = touch->getID();
        game.setPointer(touch->getLocation());
        game.keyDown(KeyTouch1 + slot, touch->getTimestamp());
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent* event) {
        if (slotFor(touch->getID()) >= 0) {
            Game::get().setPointer(touch->getLocation());
            return;
        }
        UILayer::ccTouchMoved(touch, event);
    }

    void ccTouchEnded(CCTouch* touch, CCEvent* event) {
        int slot = slotFor(touch->getID());
        if (slot >= 0) {
            m_fields->touchIds[slot] = -1;
            Game::get().keyUp(KeyTouch1 + slot, touch->getTimestamp());
            return;
        }
        UILayer::ccTouchEnded(touch, event);
    }

    void ccTouchCancelled(CCTouch* touch, CCEvent* event) {
        int slot = slotFor(touch->getID());
        if (slot >= 0) {
            m_fields->touchIds[slot] = -1;
            Game::get().keyUp(KeyTouch1 + slot, touch->getTimestamp());
            return;
        }
        UILayer::ccTouchCancelled(touch, event);
    }
};
#endif

class $modify(MCPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        // the mod's logo, drawn: a hit circle with a filling hold ring and a tilted cube inside
        auto icon = CCNode::create();
        icon->setContentSize({30.f, 30.f});
        auto draw = CCDrawNode::create();
        draw->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
        CCPoint const c = {15.f, 15.f};
        ccColor4F const pink = {1.f, 0.42f, 0.62f, 1.f};
        ccColor4F const white = {1.f, 1.f, 1.f, 1.f};
        ccColor4F const clear = {0.f, 0.f, 0.f, 0.f};
        float const ringR = 12.5f;
        draw->drawCircle(c, ringR, clear, 0.8f, {1.f, 1.f, 1.f, 0.25f}, 40);
        // filled part: 250 degrees clockwise from 12 o'clock, pink fading to white
        int const steps = 28;
        float const sweep = 250.f / 360.f * 2.f * 3.14159265f;
        CCPoint prev = {c.x, c.y + ringR};
        for (int i = 1; i <= steps; ++i) {
            float f = static_cast<float>(i) / static_cast<float>(steps);
            float a = 3.14159265f / 2.f - sweep * f;
            CCPoint p = {c.x + ringR * std::cos(a), c.y + ringR * std::sin(a)};
            float w = std::clamp((f - 0.4f) / 0.6f, 0.f, 1.f);
            draw->drawSegment(prev, p, 1.1f, {1.f, 0.42f + 0.58f * w, 0.62f + 0.38f * w, 1.f});
            prev = p;
        }
        draw->drawDot(c, 8.5f, pink);
        draw->drawCircle(c, 8.5f, clear, 1.3f, white, 40);
        // tilted cube
        auto square = [&](float half, float angle, ccColor4F color) {
            CCPoint v[4];
            for (int k = 0; k < 4; ++k) {
                float a = angle + 3.14159265f / 4.f + static_cast<float>(k) * 3.14159265f / 2.f;
                v[k] = CCPoint(c.x + half * 1.41421356f * std::cos(a), c.y + half * 1.41421356f * std::sin(a));
            }
            draw->drawPolygon(v, 4, color, 0.f, clear);
        };
        float const tilt = 18.f * 3.14159265f / 180.f;
        square(3.3f, tilt, white);
        square(1.65f, tilt, pink);
        icon->addChild(draw);

        auto sprite = CircleButtonSprite::create(icon, CircleBaseColor::Gray, CircleBaseSize::Small);
        auto button = CCMenuItemSpriteExtra::create(sprite, this, menu_selector(MCPauseLayer::onMacroCircles));
        button->setID("macro-circles-button"_spr);

        if (auto rightMenu = this->getChildByIDRecursive("right-button-menu")) {
            rightMenu->addChild(button);
            rightMenu->updateLayout();
        } else {
            auto win = CCDirector::sharedDirector()->getWinSize();
            auto menu = CCMenu::create();
            menu->setID("macro-circles-menu"_spr);
            menu->setPosition({win.width - 30.f, win.height / 2.f});
            menu->addChild(button);
            this->addChild(menu, 10);
        }
    }

    void onMacroCircles(CCObject*) {
        if (auto popup = MapPopup::create()) popup->show();
    }
};
