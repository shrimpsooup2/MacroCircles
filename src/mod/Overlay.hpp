#pragma once

// The circles, drawn on top of the level. Flat and quiet on purpose: circles, approach
// rings, hold circles with a ring that fills, a cursor, and two small numbers (combo and
// accuracy). Optional key overlay and hit error bar.

#include "../core/Judge.hpp"

#include <Geode/cocos/base_nodes/CCNode.h>
#include <Geode/cocos/draw_nodes/CCDrawNode.h>
#include <Geode/cocos/label_nodes/CCLabelBMFont.h>
#include <Geode/cocos/layers_scenes_transitions_nodes/CCLayer.h>

#include <deque>
#include <vector>

namespace mcmod {

class Overlay : public cocos2d::CCNode {
public:
    static Overlay* create();

    /// Redraw for the current game state (called once per game frame).
    void refresh();
    void onMapChanged();
    void onReset();
    void showResults();

private:
    struct HitFx {
        mc::Vec2 pos;
        mc::Judgement judgement = mc::Judgement::None;
        double time = 0.0;      // real time (input clock)
        int color = 0;
        bool burst = true;
    };
    struct ErrorTick {
        double offset = 0.0;
        double time = 0.0;
        mc::Judgement judgement = mc::Judgement::None;
    };

    cocos2d::CCLayerColor* m_dim = nullptr;
    cocos2d::CCDrawNode* m_draw = nullptr;
    cocos2d::CCDrawNode* m_top = nullptr;   // cursor, effects, HUD shapes
    cocos2d::CCNode* m_numberLayer = nullptr;
    std::vector<cocos2d::CCLabelBMFont*> m_numbers;
    cocos2d::CCLabelBMFont* m_combo = nullptr;
    cocos2d::CCLabelBMFont* m_accuracy = nullptr;
    cocos2d::CCLabelBMFont* m_rank = nullptr;
    cocos2d::CCLabelBMFont* m_resultLine = nullptr;

    std::deque<HitFx> m_fx;
    std::deque<ErrorTick> m_errors;
    bool m_results = false;
    double m_resultsTime = 0.0;

    bool init() override;
    void update(float dt) override;
    cocos2d::CCLabelBMFont* number(size_t index);
    void drawObjects(double t, float scale);
    void drawEffects(double realNow, float scale);
    void drawCursor(double realNow);
    void drawHud(double t);
    void drawKeys();
    void drawErrorMeter(double realNow);
    void updateResults(double realNow);
};

} // namespace mcmod
