#include "Measure.hpp"

#include "Eclipse.hpp"
#include "Game.hpp"
#include "../core/WindowProbe.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/CheckpointObject.hpp>
#include <Geode/binding/FMODAudioEngine.hpp>
#include <Geode/binding/GameStatsManager.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/PauseLayer.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/modify/GameStatsManager.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/ui/Popup.hpp>

#include <fmod.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <type_traits>
#include <utility>

using namespace geode::prelude;

namespace mcmod {

namespace {

using Clock = std::chrono::steady_clock;

// ------------------------------------------------------------------ player snapshot
//
// GD's PlayerCheckpoint keeps the position as a float CCPoint and leaves out a lot of the
// physics state (slope / collision bookkeeping, dash, forces...). Bots work around that in
// practice mode by copying those fields themselves when a checkpoint is made and putting them
// back after it loads; this does the same, so a replay from a save continues exactly like the
// run it was saved from. Only plain values: GD restores the containers and the game mode.

#define MC_PLAYER_FIELDS(X)                                                                         \
    X(m_positionX) X(m_positionY) X(m_unmodifiedPositionX) X(m_unmodifiedPositionY) X(m_position)    \
    X(m_fRotationX) X(m_fRotationY) X(m_isRotationAligned) X(m_startRotationX) X(m_startRotationY)   \
    X(m_rotationXOffset) X(m_rotationYOffset)                                                       \
    X(m_yVelocity) X(m_fallSpeed) X(m_yVelocityBeforeSlope) X(m_groundYVelocity) X(m_yVelocityRelated) \
    X(m_wasTeleported) X(m_fixGravityBug) X(m_reverseSync) X(m_reverseCooldown) X(m_maybeReverseSpeed) \
    X(m_reverseSyncStep)                                                                            \
    X(m_dashX) X(m_dashY) X(m_dashAngle) X(m_dashStartTime) X(m_isDashing) X(m_dashFireFrame)        \
    X(m_slopeStartTime) X(m_slopeEndTime) X(m_slopeAngle) X(m_slopeAngleRadians) X(m_slopeRotation)  \
    X(m_slopeSlidingMaybeRotated) X(m_slopeCenterOffset) X(m_slopeIsDownhill) X(m_slopeVelocity)     \
    X(m_currentSlopeYVelocity) X(m_lastSlopeSnapY) X(m_lastSlopeSnapOffset)                         \
    X(m_lastSlopeSnapAtFarEdge) X(m_lastSlopeSnapAtNearEdge) X(m_slopeResnapped)                    \
    X(m_isOnSlope) X(m_wasOnSlope) X(m_isCollidingWithSlope) X(m_collidingWithSlopeId)              \
    X(m_noPotentialSlope) X(m_currentPotentialSlope) X(m_currentSlope) X(m_currentSlope2)           \
    X(m_isCurrentSlopeTop)                                                                          \
    X(m_lastCollisionBottom) X(m_lastCollisionTop) X(m_lastCollisionLeft) X(m_lastCollisionRight)   \
    X(m_prevCollisionBottom) X(m_prevCollisionTop) X(m_collidedTopMinY) X(m_collidedBottomMaxY)     \
    X(m_collidedLeftMaxX) X(m_collidedRightMinX) X(m_collidingBetweenSteps) X(m_maybeIsColliding)   \
    X(m_collidedObject) X(m_lastGroundObject) X(m_preLastGroundObject) X(m_collidingWithLeft)       \
    X(m_collidingWithRight) X(m_objectSnappedTo) X(m_snapDistance) X(m_lastActivatedPortal)         \
    X(m_scaleXRelated2) X(m_scaleXRelated3) X(m_scaleXRelated4) X(m_scaleXRelated5)                 \
    X(m_isBallRotating) X(m_ballSpinning) X(m_ballRollSpeed) X(m_rotationSpeed) X(m_rotateSpeed)    \
    X(m_isRotating)                                                                                 \
    X(m_speedMultiplier) X(m_playerSpeed) X(m_playerSpeedAC) X(m_accelerationOrSpeed)               \
    X(m_isAccelerating) X(m_yStart) X(m_gravity) X(m_gravityMod) X(m_vehicleSize)                   \
    X(m_isUpsideDown) X(m_isGoingLeft) X(m_isSideways) X(m_isOnGround) X(m_touchingGround)          \
    X(m_wasTouchingGround) X(m_wasCollidingTopOrBottom) X(m_isRising) X(m_hasStartedFalling)        \
    X(m_landedSinceFlip) X(m_specialGroundHit) X(m_groundObjectMaterial) X(m_isOnIce)               \
    X(m_gameModeChangedTime) X(m_lastJumpTime) X(m_lastFlipTime) X(m_lastSpiderFlipTime)            \
    X(m_lastLandTime) X(m_lastGroundXDeltaTime) X(m_totalTime) X(m_lastMovedTime)                   \
    X(m_diagonalYStep) X(m_shipRotation) X(m_lastPortalPos) X(m_lastGroundedPos) X(m_fallStartY)    \
    X(m_ringJumpedSincePress) X(m_usedRingThisStep) X(m_stateRingJump)                              \
    X(m_wasJumpBuffered) X(m_wasRobotJump) X(m_stateJumpBuffered) X(m_statePreJump)                 \
    X(m_touchedRing) X(m_touchedCustomRing) X(m_touchedGravityPortal) X(m_brokeBlockSincePress)     \
    X(m_touchedPad) X(m_hasEverJumped) X(m_hasEverHitRing) X(m_fixRobotJump)                        \
    X(m_decreaseBoostSlide) X(m_isLocked) X(m_controlsDisabled) X(m_inputsLocked) X(m_isOutOfBounds) \
    X(m_stateOnGround) X(m_stateBoostX) X(m_stateBoostY) X(m_stateNoWallPush) X(m_stateScale)       \
    X(m_stateNoAutoJump) X(m_stateDartSlide) X(m_stateHitHead) X(m_stateFlipGravity)                \
    X(m_stateForce) X(m_stateForceVector) X(m_affectedByForces)                                     \
    X(m_platformerXVelocity) X(m_holdingRight) X(m_holdingLeft) X(m_leftPressedFirst)               \
    X(m_platformXMove) X(m_hasPlatformMomentum) X(m_platformMomentum) X(m_forcedSlopeSlide)         \
    X(m_isSliding) X(m_slopeSpeedBonus) X(m_platformRideTime) X(m_slopeJumpCount)                   \
    X(m_slopeJumpResetTime) X(m_changedDirectionsTime) X(m_isMoving) X(m_forcedSlideLeft)           \
    X(m_forcedSlideRight) X(m_lastSlideLeft) X(m_slideSlopeAngle)

template <class T>
using Field = std::remove_cvref_t<T>;

struct PlayerSnapshot {
#define MC_DECLARE(f) Field<decltype(std::declval<PlayerObject&>().f)> f{};
    MC_PLAYER_FIELDS(MC_DECLARE)
#undef MC_DECLARE
    float rotation = 0.f;
    bool valid = false;

    void capture(PlayerObject* p) {
        valid = p != nullptr;
        if (!p) return;
#define MC_CAPTURE(f) f = p->f;
        MC_PLAYER_FIELDS(MC_CAPTURE)
#undef MC_CAPTURE
        rotation = p->getRotation();
    }

    void apply(PlayerObject* p) const {
        if (!valid || !p) return;
        // the node first (it may derive the doubles from the rounded position), then the exact values
        p->setPosition(m_position);
        p->setRotation(rotation);
#define MC_APPLY(f) p->f = f;
        MC_PLAYER_FIELDS(MC_APPLY)
#undef MC_APPLY
    }
};

struct LayerSnapshot {
    GameObject* collision1 = nullptr;
    GameObject* collision2 = nullptr;
    int currentStep = 0;

    void capture(PlayLayer* l) {
        collision1 = l->m_player1CollisionBlock;
        collision2 = l->m_player2CollisionBlock;
        currentStep = l->m_currentStep;
    }
    void apply(PlayLayer* l) const {
        l->m_player1CollisionBlock = collision1;
        l->m_player2CollisionBlock = collision2;
        l->m_currentStep = currentStep;
    }
};

// ------------------------------------------------------------------ the game, as the probe sees it

class GameDriver final : public mc::ProbeGame {
public:
    PlayLayer* layer = nullptr;
    bool twoPlayer = false;
    bool inStep = false;
    bool injecting = false;
    bool deadFlag = false;
    bool finishedFlag = false;
    std::string fault;

    int64_t rawFrame() const {
        return static_cast<int64_t>(layer->m_gameState.m_currentProgress / 2);
    }

    // The frame whose inputs the next step takes. GD reads inputs in processQueuedButtons;
    // `m_delta` is how far m_currentProgress / 2 has moved by then (measured once at the start).
    int64_t frame() const override { return rawFrame() + m_delta; }
    bool dead() const override { return deadFlag; }
    bool finished() const override { return finishedFlag || layer->m_levelEndAnimationStarted; }

    bool step(std::span<mc::ProbeInput const> inputs) override {
        m_pending.assign(inputs.begin(), inputs.end());
        m_pendingFrame = frame();
        int64_t moved = advance();
        if (finished()) {
            m_pending.clear();
            return true;
        }
        if (!m_pending.empty()) {
            fault = fmt::format("the inputs for frame {} did not go in", m_pendingFrame);
            return false;
        }
        if (moved != 1) {
            fault = fmt::format("the game moved {} frames in one step at frame {}", moved, m_pendingFrame);
            return false;
        }
        return true;
    }

    bool save() override {
        layer->removeAllCheckpoints();
        CheckpointObject* checkpoint = layer->createCheckpoint();
        if (!checkpoint) {
            fault = "GD did not make a checkpoint";
            return false;
        }
        layer->storeCheckpoint(checkpoint);
        m_checkpoint = checkpoint;
        m_player1.capture(layer->m_player1);
        if (layer->m_gameState.m_isDualMode) m_player2.capture(layer->m_player2);
        else m_player2.valid = false;
        m_layerState.capture(layer);
        m_savedRaw = rawFrame();
        return true;
    }

    bool load() override {
        if (!m_checkpoint) return false;
        releaseHeld();
        // GD may have placed checkpoints of its own (auto checkpoints): keep only ours, last
        auto checkpoints = layer->m_checkpointArray;
        while (checkpoints && checkpoints->count() > 0 && checkpoints->lastObject() != m_checkpoint.data()) {
            layer->removeCheckpoint(false);
        }
        if (!checkpoints || checkpoints->count() == 0) {
            fault = "our checkpoint was removed";
            return false;
        }
        layer->resetLevel();   // practice mode: back to the last checkpoint
        if (m_loads < 3 && layer->m_player1) {
            log::debug("measure: load {} -> frame {} (saved {}), GD's checkpoint is off by x {:.6f} y {:.6f}",
                m_loads, rawFrame(), m_savedRaw, layer->m_player1->m_positionX - m_player1.m_positionX,
                layer->m_player1->m_positionY - m_player1.m_positionY);
        }
        m_player1.apply(layer->m_player1);
        if (m_player2.valid) m_player2.apply(layer->m_player2);
        m_layerState.apply(layer);
        ++m_loads;
        deadFlag = false;
        finishedFlag = false;
        m_pending.clear();
        return true;
    }

    /// Find out when inputs go in relative to the frame counter. Call at the start of the level.
    bool calibrate() {
        m_calibrating = true;
        m_seenHookFrame = -1;
        int64_t before = rawFrame();
        advance();
        m_calibrating = false;
        // only the update call that actually stepped counts (GD skips steps after a reset)
        m_seenHookFrame = m_steppedHookFrame;
        if (m_seenHookFrame < 0) {
            fault = "GD did not read inputs during a step";
            return false;
        }
        m_delta = static_cast<int>(m_seenHookFrame - before);
        if (m_delta < 0 || m_delta > 1) {
            fault = fmt::format("unexpected input timing ({} frames)", m_delta);
            return false;
        }
        log::info("measure: inputs go in at frame counter + {}", m_delta);
        return true;
    }

    /// From the processQueuedButtons hook.
    void onQueuedButtons() {
        if (!inStep) return;
        int64_t const f = rawFrame();
        if (m_calibrating) {
            if (m_callHookFrame < 0) m_callHookFrame = f;
            return;
        }
        if (m_pending.empty() || f < m_pendingFrame) return;
        for (auto const& in : m_pending) press(in);
        m_pending.clear();
    }

    void releaseHeld() {
        for (int b = 1; b <= 3; ++b) {
            for (int p = 0; p < 2; ++p) {
                if (!m_held[b][p]) continue;
                send(false, b, p == 1);
            }
        }
    }

    void clearCheckpoint() {
        m_checkpoint = nullptr;
    }

private:
    int m_delta = 0;
    bool m_calibrating = false;
    int64_t m_seenHookFrame = -1;
    int64_t m_callHookFrame = -1;     // first input read in the current update call
    int64_t m_steppedHookFrame = -1;  // ... in the last call that moved the frame
    std::vector<mc::ProbeInput> m_pending;
    int64_t m_pendingFrame = 0;
    bool m_held[4][2] = {};
    Ref<CheckpointObject> m_checkpoint;
    PlayerSnapshot m_player1, m_player2;
    LayerSnapshot m_layerState;
    int64_t m_savedRaw = -1;
    int m_loads = 0;

    // One physics step: no carried-over time, dt = one 240 TPS step at the current time warp
    // (GD shortens steps under time warp). GD skips a few updates after a reset (m_resumeTimer).
    int64_t advance() {
        int64_t const before = rawFrame();
        m_steppedHookFrame = -1;
        for (int i = 0; i < 64; ++i) {
            layer->m_extraDelta = 0.0;
            float warp = std::clamp(layer->m_gameState.m_timeWarp, 0.05f, 1.f);
            m_callHookFrame = -1;
            inStep = true;
            layer->update(warp / 240.f);
            inStep = false;
            if (rawFrame() != before) {
                m_steppedHookFrame = m_callHookFrame;
                break;
            }
            if (finished()) break;
        }
        return rawFrame() - before;
    }

    void press(mc::ProbeInput const& in) {
        if (in.button < 1 || in.button > 3) return;
        send(in.down, in.button, twoPlayer && in.player2);
    }

    void send(bool down, int button, bool player2) {
        injecting = true;
        layer->handleButton(down, button, !player2);
        injecting = false;
        m_held[button][player2 ? 1 : 0] = down;
    }
};

// ------------------------------------------------------------------ one measuring run

struct Run {
    PlayLayer* layer = nullptr;
    GameDriver driver;
    std::unique_ptr<mc::WindowProbe> probe;
    double macroFps = 240.0;
    Clock::time_point started;
    // put back afterwards
    int attempts = 0;
    int levelAttempts = 0;
    int levelJumps = 0;
    int clicks = 0;
    bool wasMuted = false;
    bool muted = false;
    // cover
    Ref<CCLayerColor> cover;
    CCLabelBMFont* detail = nullptr;
    CCLayerColor* barFill = nullptr;
    float barWidth = 260.f;
};

std::unique_ptr<Run> s_run;

FMOD::ChannelGroup* masterGroup() {
    auto engine = FMODAudioEngine::sharedEngine();
    if (!engine || !engine->m_system) return nullptr;
    FMOD::ChannelGroup* group = nullptr;
    if (engine->m_system->getMasterChannelGroup(&group) != FMOD_OK) return nullptr;
    return group;
}

void mute(Run& run) {
    if (auto group = masterGroup()) {
        group->getMute(&run.wasMuted);
        group->setMute(true);
        run.muted = true;
    }
}

void unmute(Run& run) {
    if (!run.muted) return;
    if (auto group = masterGroup()) group->setMute(run.wasMuted);
    run.muted = false;
}

void showCover(Run& run) {
    auto scene = CCScene::get();
    if (!scene) return;
    auto win = CCDirector::sharedDirector()->getWinSize();
    auto cover = CCLayerColor::create({12, 12, 18, 240}, win.width, win.height);
    cover->setID("measure-cover"_spr);

    auto title = CCLabelBMFont::create("Measuring frame windows", "bigFont.fnt");
    title->setScale(0.6f);
    title->setPosition({win.width / 2.f, win.height / 2.f + 40.f});
    cover->addChild(title);

    run.detail = CCLabelBMFont::create("starting...", "goldFont.fnt");
    run.detail->setScale(0.55f);
    run.detail->setPosition({win.width / 2.f, win.height / 2.f + 8.f});
    cover->addChild(run.detail);

    run.barWidth = std::min(260.f, win.width * 0.6f);
    auto barBack = CCLayerColor::create({255, 255, 255, 40}, run.barWidth, 6.f);
    barBack->setPosition({win.width / 2.f - run.barWidth / 2.f, win.height / 2.f - 22.f});
    cover->addChild(barBack);
    run.barFill = CCLayerColor::create({255, 107, 158, 255}, 0.f, 6.f);
    run.barFill->setPosition(barBack->getPosition());
    cover->addChild(run.barFill);

    auto hint = CCLabelBMFont::create("Each click is replayed a frame early and late until it dies.  Pause to cancel.", "chatFont.fnt");
    hint->setScale(0.6f);
    hint->setColor({170, 170, 180});
    hint->setPosition({win.width / 2.f, win.height / 2.f - 50.f});
    if (hint->getScaledContentSize().width > win.width - 20.f) {
        hint->setScale(0.6f * (win.width - 20.f) / hint->getScaledContentSize().width);
    }
    cover->addChild(hint);

    scene->addChild(cover, 1000);
    run.cover = cover;
}

void updateCover(Run& run) {
    if (!run.detail || !run.barFill) return;
    auto const& probe = *run.probe;
    double p = std::clamp(probe.progress(), 0.0, 1.0);
    run.barFill->setContentSize({run.barWidth * static_cast<float>(p), 6.f});
    double elapsed = std::chrono::duration<double>(Clock::now() - run.started).count();
    std::string eta;
    if (p > 0.03 && elapsed > 2.0) {
        double left = elapsed * (1.0 - p) / p;
        eta = left >= 90.0 ? fmt::format("  -  about {:.0f} min left", left / 60.0)
                           : fmt::format("  -  about {:.0f} s left", std::max(1.0, left));
    }
    run.detail->setString(fmt::format("click {} of {}{}", std::min(probe.testedCount() + 1, probe.targetCount()),
        probe.targetCount(), eta).c_str());
}

/// Put the level back the way the player had it. `restart`: start a normal attempt.
void restore(Run& run, bool restart) {
    auto layer = run.layer;
    unmute(run);
    if (run.cover) {
        run.cover->removeFromParent();
        run.cover = nullptr;
    }
    if (!layer || PlayLayer::get() != layer) return;
    run.driver.clearCheckpoint();
    layer->removeAllCheckpoints();
    if (layer->m_isPracticeMode) layer->togglePracticeMode(false);
    layer->m_attempts = run.attempts;
    layer->m_clicks = run.clicks;
    if (layer->m_level) {
        layer->m_level->m_attempts = run.levelAttempts;
        layer->m_level->m_jumps = run.levelJumps;
    }
    if (restart) layer->resetLevel();
}

std::string fpsHint(double fps) {
    if (std::abs(fps - 240.0) < 0.5) return "";
    return fmt::format("\n\nThis macro was made at {:.0f} TPS and the game runs at 240, so it can't be replayed exactly.", fps);
}

void finishRun() {
    auto run = std::move(s_run);   // inactive from here on: the hooks behave normally again
    auto const& probe = *run->probe;
    std::string error = !run->driver.fault.empty() ? run->driver.fault : probe.error();
    size_t measured = probe.measuredCount();
    size_t total = probe.targetCount();
    double seconds = std::chrono::duration<double>(Clock::now() - run->started).count();
    log::info("measure: {} of {} inputs measured ({} against a shorter run) in {:.1f} s, {} steps{}",
        measured, total, probe.shortenedCount(), seconds, probe.stepsUsed(),
        error.empty() ? std::string() : ", stopped: " + error);

    auto set = probe.result();
    restore(*run, true);

    if (measured == 0) {
        FLAlertLayer::create("Frame windows",
            fmt::format("Couldn't measure any click{}.{}", error.empty() ? std::string() : ": " + error,
                fpsHint(run->macroFps)), "OK")->show();
        return;
    }
    Game::get().setMeasuredWindows(std::move(set), measured, total);
    if (error.empty()) {
        Notification::create(fmt::format("Measured {} of {} clicks", measured, total), NotificationIcon::Success, 2.5f)->show();
    } else {
        FLAlertLayer::create("Frame windows",
            fmt::format("Measured {} of {} clicks, then stopped: {}. The rest are estimated.{}",
                measured, total, error, fpsHint(run->macroFps)), "OK")->show();
    }
}

} // namespace

// ------------------------------------------------------------------ Measurer

Measurer& Measurer::get() {
    static Measurer instance;
    return instance;
}

bool Measurer::active() const {
    return s_run != nullptr;
}

bool Measurer::stepping() const {
    return s_run && s_run->driver.inStep;
}

bool Measurer::injecting() const {
    return s_run && s_run->driver.injecting;
}

std::string Measurer::blocker() const {
    if (active()) return "Already measuring.";
    auto layer = PlayLayer::get();
    if (!layer) return "Open the level first.";
    auto& game = Game::get();
    if (!game.macroData()) return "Load a macro first.";
    if (layer->m_isPracticeMode) return "Leave practice mode first.";
    if (layer->m_startPosObject) return "Turn off the start position: the macro starts at the beginning of the level.";
    if (layer->m_levelEndAnimationStarted) return "Restart the level first.";
    if (eclipseBotBusy()) return "Set Eclipse's bot to Disabled first, or it would press too.";
    return "";
}

void Measurer::prompt() {
    auto why = blocker();
    if (!why.empty()) {
        FLAlertLayer::create("Frame windows", why, "OK")->show();
        return;
    }
    createQuickPopup("Frame windows",
        "Plays your macro in this level and moves each click a frame earlier and later until it "
        "dies, to find how many frames it really has (what Frame Window Counter has you find by hand). "
        "The harder clicks get the tighter circles.\n\n"
        "The level runs as fast as it can behind a cover: long levels take a few minutes. Pause to cancel.",
        "Cancel", "Measure", 360.f, [](FLAlertLayer*, bool measure) {
            if (!measure) return;
            std::string error;
            if (!Measurer::get().start(error)) FLAlertLayer::create("Frame windows", error, "OK")->show();
        });
}

bool Measurer::start(std::string& error) {
    error = blocker();
    if (!error.empty()) return false;
    auto layer = PlayLayer::get();
    auto& game = Game::get();

    mc::Macro macro = *game.macroData();
    if (!game.twoPlayer()) mc::mergePlayers(macro);
    auto run = std::make_unique<Run>();
    run->probe = std::make_unique<mc::WindowProbe>(mc::probeInputs(macro));
    if (run->probe->targetCount() == 0) {
        error = "The macro has no clicks to measure.";
        return false;
    }
    run->layer = layer;
    run->driver.layer = layer;
    run->driver.twoPlayer = game.twoPlayer();
    run->macroFps = macro.fps;
    run->attempts = layer->m_attempts;
    run->clicks = layer->m_clicks;
    if (layer->m_level) {
        run->levelAttempts = layer->m_level->m_attempts.value();
        run->levelJumps = layer->m_level->m_jumps.value();
    }

    // out of the pause menu, if we came from it
    if (auto scene = CCScene::get()) {
        if (auto pause = scene->getChildByType<PauseLayer>(0)) pause->onResume(nullptr);
    }

    s_run = std::move(run);   // active from here on
    auto& r = *s_run;
    mute(r);
    showCover(r);

    // practice mode, from the start: resetLevel then goes back to our checkpoint
    layer->togglePracticeMode(true);
    layer->removeAllCheckpoints();
    layer->resetLevel();
    bool ok = r.driver.calibrate();
    if (ok) {
        layer->removeAllCheckpoints();
        layer->resetLevel();
        if (r.driver.rawFrame() != 0) {
            r.driver.fault = "the level did not restart from the beginning";
            ok = false;
        }
    }
    r.driver.deadFlag = false;
    r.driver.finishedFlag = false;
    if (!ok) {
        error = fmt::format("Couldn't start: {}.", r.driver.fault);
        auto failed = std::move(s_run);
        restore(*failed, true);
        return false;
    }
    r.started = Clock::now();
    log::info("measure: {} inputs to measure", r.probe->targetCount());
    return true;
}

void Measurer::cancel(std::string const& why) {
    if (!s_run) return;
    auto run = std::move(s_run);
    log::info("measure: cancelled ({})", why);
    restore(*run, true);
    Notification::create("Measuring cancelled", NotificationIcon::Info, 1.5f)->show();
}

void Measurer::tick() {
    if (!s_run) return;
    auto& run = *s_run;
    if (PlayLayer::get() != run.layer) {
        auto gone = std::move(s_run);
        unmute(*gone);
        return;
    }
    // the cover doesn't need 60 FPS: most of each frame goes to the game
    auto const deadline = Clock::now() + std::chrono::milliseconds(25);
    do {
        if (run.probe->run(run.driver, 24)) {
            finishRun();
            return;
        }
    } while (Clock::now() < deadline);
    updateCover(run);
}

void Measurer::onQueuedButtons(GJBaseGameLayer* layer) {
    if (s_run && static_cast<GJBaseGameLayer*>(s_run->layer) == layer) s_run->driver.onQueuedButtons();
}

bool Measurer::onDestroyPlayer(PlayLayer* layer, GameObject* object) {
    if (!s_run || s_run->layer != layer) return false;
    if (object && object == layer->m_anticheatSpike) return false;  // GD's own check, not a death
    s_run->driver.deadFlag = true;
    return true;
}

bool Measurer::onLevelEnd() {
    if (!s_run) return false;
    s_run->driver.finishedFlag = true;
    return true;
}

bool Measurer::onPause(bool unfocused) {
    if (!s_run) return false;
    if (unfocused) return true;   // the window lost focus: keep going
    cancel("paused");
    return false;
}

void Measurer::onQuit(PlayLayer* layer) {
    if (!s_run || s_run->layer != layer) return;
    auto run = std::move(s_run);
    restore(*run, false);
}

bool Measurer::swallowStat() const {
    return active();
}

} // namespace mcmod

// ------------------------------------------------------------------ hooks only measuring needs

using namespace mcmod;

class $modify(MCMeasureBaseLayer, GJBaseGameLayer) {
    void update(float dt) {
        auto& m = Measurer::get();
        if (m.active() && !m.stepping() && static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this) {
            m.tick();   // runs the game itself, many steps per frame
            return;
        }
        GJBaseGameLayer::update(dt);
    }
};

class $modify(MCMeasurePlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (Measurer::get().onDestroyPlayer(this, object)) return;
        PlayLayer::destroyPlayer(player, object);
    }

    void playEndAnimationToPos(CCPoint position) {
        if (Measurer::get().onLevelEnd()) return;
        PlayLayer::playEndAnimationToPos(position);
    }

    void playPlatformerEndAnimationToPos(CCPoint position, bool instant) {
        if (Measurer::get().onLevelEnd()) return;
        PlayLayer::playPlatformerEndAnimationToPos(position, instant);
    }
};

class $modify(MCMeasureStats, GameStatsManager) {
    void incrementStat(char const* key, int amount) {
        if (Measurer::get().swallowStat()) return;
        GameStatsManager::incrementStat(key, amount);
    }
};
