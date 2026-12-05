#pragma once

// Tablet area editor, osu!-style: a live picture of the tablet with the mapped area (drag it),
// numbers for size / position / rotation, aspect lock, and whether the area covers the whole
// screen or only the playfield.

#include "../../core/InputMap.hpp"
#include "../Compat.hpp"

#include <Geode/binding/CCMenuItemToggler.hpp>
#include <Geode/binding/TextInputDelegate.hpp>
#include <Geode/cocos/draw_nodes/CCDrawNode.h>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>

namespace mcmod {

class TabletPopup : public geode::Popup
#if MC_GD_2081
    , public TextInputDelegate  // Geode v5's TextInput has no focus callback
#endif
{
public:
    static TabletPopup* create();

protected:
    enum Field { TabletW, TabletH, AreaW, AreaH, CenterX, CenterY, Rotation, FieldCount };

    mc::TabletArea m_area;
    mc::MapTarget m_target = mc::MapTarget::Screen;
    cocos2d::CCDrawNode* m_preview = nullptr;
    cocos2d::CCRect m_box;              // preview rectangle (main layer space)
    geode::TextInput* m_fields[FieldCount] = {};
    CCMenuItemToggler* m_lockToggle = nullptr;
    CCMenuItemToggler* m_playfieldToggle = nullptr;
    bool m_dragging = false;
    mc::Vec2 m_dragOffset;

    bool initPopup();
    void update(float dt) override;

    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchMoved(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchEnded(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;

    double targetAspect() const;
    float previewScale() const;
    cocos2d::CCPoint toPreview(double xmm, double ymm) const;
    mc::Vec2 fromPreview(cocos2d::CCPoint p) const;

    void onField(Field field, std::string const& text);
#if MC_GD_2081
    void textInputClosed(CCTextInputNode* node) override;
    void enterPressed(CCTextInputNode* node) override;
#endif
    void onLock(cocos2d::CCObject*);
    void onPlayfield(cocos2d::CCObject*);
    void onFull(cocos2d::CCObject*);
    void onCenter(cocos2d::CCObject*);
    void onReset(cocos2d::CCObject*);
    void apply(bool updateFields);
    void writeFields();
    void redraw();
};

} // namespace mcmod
