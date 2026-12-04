#pragma once

// The map popup (pause menu / Eclipse): load the macro and optional frame windows, and set
// the layout difficulty with a slider or by typing a number.

#include <Geode/ui/Popup.hpp>
#include <Geode/ui/SliderNode.hpp>
#include <Geode/ui/TextInput.hpp>

namespace mcmod {

class MapPopup : public geode::Popup {
public:
    static MapPopup* create();

protected:
    cocos2d::CCLabelBMFont* m_macroLabel = nullptr;
    cocos2d::CCLabelBMFont* m_windowsLabel = nullptr;
    cocos2d::CCLabelBMFont* m_infoLabel = nullptr;
    geode::SliderNode* m_layoutSlider = nullptr;
    geode::TextInput* m_layoutInput = nullptr;
    float m_layoutStart = 5.f;

    bool initPopup();
    void update(float dt) override;
    void onClose(cocos2d::CCObject* sender) override;

    void onLoadMacro(cocos2d::CCObject*);
    void onLoadWindows(cocos2d::CCObject*);
    void onClearWindows(cocos2d::CCObject*);
    void onMeasure(cocos2d::CCObject*);
    void onTablet(cocos2d::CCObject*);
    void onSettings(cocos2d::CCObject*);
    void refreshLabels();
};

} // namespace mcmod
