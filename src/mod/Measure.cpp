#include "Measure.hpp"

#include "Config.hpp"
#include "Eclipse.hpp"
#include "Game.hpp"
#include "../core/WindowProbe.hpp"
#include "Compat.hpp"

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
#include <cmath>
#include <chrono>
#include <cstring>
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
// run it was saved from. Plain values, plus the held buttons (m_holdingButtons, m_jumpBuffered,
// m_holdingLeft / Right): putting those back is what lets a save be taken while a button is
// held, without the side effects of pressing it again. GD restores the game mode itself.

// GD 2.2081 has the same fields, some under the placeholder names its bindings still use
// (m_unk50C for m_prevCollisionBottom...); two are new in 2.209, and one is only on Android and
// iOS there.
#if MC_GD_2081
#define MC_RENAMED(X, now, before) X(before)
#define MC_SINCE_2209(X, f)
#if defined(GEODE_IS_ANDROID) || defined(GEODE_IS_IOS)
#define MC_2081_MOBILE_ONLY(X, f) X(f)
#else
#define MC_2081_MOBILE_ONLY(X, f)
#endif
#else
#define MC_RENAMED(X, now, before) X(now)
#define MC_SINCE_2209(X, f) X(f)
#define MC_2081_MOBILE_ONLY(X, f) X(f)
#endif

#define MC_PLAYER_FIELDS(X) \
    X(m_positionX) X(m_positionY) X(m_unmodifiedPositionX) X(m_unmodifiedPositionY) X(m_position) \
    X(m_fRotationX) X(m_fRotationY) X(m_isRotationAligned) X(m_startRotationX) X(m_startRotationY) \
    X(m_rotationXOffset) X(m_rotationYOffset) X(m_yVelocity) X(m_fallSpeed) \
    X(m_yVelocityBeforeSlope) X(m_groundYVelocity) X(m_yVelocityRelated) X(m_wasTeleported) \
    X(m_fixGravityBug) X(m_reverseSync) MC_RENAMED(X, m_reverseCooldown, m_reverseRelated) \
    X(m_maybeReverseSpeed) MC_RENAMED(X, m_reverseSyncStep, m_maybeReverseAcceleration) X(m_dashX) \
    X(m_dashY) X(m_dashAngle) X(m_dashStartTime) X(m_isDashing) X(m_dashRing) X(m_dashFireFrame) \
    X(m_slopeStartTime) X(m_slopeEndTime) X(m_slopeAngle) X(m_slopeAngleRadians) X(m_slopeRotation) \
    X(m_slopeSlidingMaybeRotated) MC_SINCE_2209(X, m_slopeCenterOffset) \
    MC_RENAMED(X, m_slopeIsDownhill, m_slopeFlipGravityRelated) X(m_slopeVelocity) \
    X(m_currentSlopeYVelocity) MC_RENAMED(X, m_lastSlopeSnapY, m_unk3d0) \
    MC_RENAMED(X, m_lastSlopeSnapOffset, m_blackOrbRelated) \
    MC_RENAMED(X, m_lastSlopeSnapAtFarEdge, m_unk3e0) \
    MC_RENAMED(X, m_lastSlopeSnapAtNearEdge, m_unk3e1) \
    MC_RENAMED(X, m_slopeResnapped, m_maybeUpsideDownSlope) X(m_isOnSlope) X(m_wasOnSlope) \
    X(m_isCollidingWithSlope) X(m_collidingWithSlopeId) MC_RENAMED(X, m_noPotentialSlope, m_unk669) \
    X(m_currentPotentialSlope) X(m_currentSlope) X(m_currentSlope2) X(m_potentialSlopeMap) \
    X(m_isCurrentSlopeTop) X(m_lastCollisionBottom) X(m_lastCollisionTop) X(m_lastCollisionLeft) \
    X(m_lastCollisionRight) MC_RENAMED(X, m_prevCollisionBottom, m_unk50C) \
    MC_RENAMED(X, m_prevCollisionTop, m_unk510) X(m_collidedTopMinY) X(m_collidedBottomMaxY) \
    X(m_collidedLeftMaxX) X(m_collidedRightMinX) MC_2081_MOBILE_ONLY(X, m_collidingBetweenSteps) X(m_maybeIsColliding) \
    X(m_collidedObject) X(m_lastGroundObject) X(m_maybeLastGroundObject) X(m_preLastGroundObject) \
    X(m_collidingWithLeft) X(m_collidingWithRight) X(m_objectSnappedTo) X(m_snapDistance) \
    X(m_lastActivatedPortal) X(m_scaleXRelated2) X(m_scaleXRelated3) X(m_scaleXRelated4) \
    X(m_scaleXRelated5) X(m_isBallRotating) MC_RENAMED(X, m_ballSpinning, m_isBallRotating2) \
    MC_RENAMED(X, m_ballRollSpeed, m_xVelocityRelated2) X(m_rotationSpeed) X(m_rotateSpeed) \
    X(m_isRotating) X(m_speedMultiplier) X(m_playerSpeed) X(m_playerSpeedAC) \
    X(m_accelerationOrSpeed) X(m_isAccelerating) X(m_yStart) X(m_gravity) X(m_gravityMod) \
    X(m_vehicleSize) X(m_isUpsideDown) X(m_isGoingLeft) X(m_isSideways) X(m_isOnGround) \
    MC_RENAMED(X, m_touchingGround, m_isOnGround2) MC_RENAMED(X, m_wasTouchingGround, m_isOnGround4) \
    MC_SINCE_2209(X, m_wasCollidingTopOrBottom) MC_RENAMED(X, m_isRising, m_maybeIsBoosted) \
    MC_RENAMED(X, m_hasStartedFalling, m_maybeIsFalling) \
    MC_RENAMED(X, m_landedSinceFlip, m_isOnGround3) \
    MC_RENAMED(X, m_specialGroundHit, m_maybeSpriteRelated) X(m_groundObjectMaterial) X(m_isOnIce) \
    X(m_gameModeChangedTime) X(m_lastJumpTime) X(m_lastFlipTime) X(m_lastSpiderFlipTime) \
    X(m_lastLandTime) MC_RENAMED(X, m_lastGroundXDeltaTime, m_scaleXRelatedTime) X(m_totalTime) \
    X(m_lastMovedTime) MC_RENAMED(X, m_diagonalYStep, m_yVelocityRelated3) X(m_shipRotation) \
    X(m_lastPortalPos) X(m_lastGroundedPos) X(m_fallStartY) \
    MC_RENAMED(X, m_ringJumpedSincePress, m_padRingRelated) \
    MC_RENAMED(X, m_usedRingThisStep, m_ringJumpRelated) X(m_stateRingJump) X(m_wasJumpBuffered) \
    X(m_wasRobotJump) X(m_stateJumpBuffered) MC_RENAMED(X, m_statePreJump, m_stateRingJump2) \
    X(m_touchedRing) X(m_touchedCustomRing) X(m_touchedGravityPortal) \
    MC_RENAMED(X, m_brokeBlockSincePress, m_maybeTouchedBreakableBlock) X(m_touchedPad) \
    X(m_hasEverJumped) X(m_hasEverHitRing) X(m_fixRobotJump) X(m_decreaseBoostSlide) X(m_isLocked) \
    X(m_controlsDisabled) X(m_inputsLocked) X(m_isOutOfBounds) X(m_stateOnGround) X(m_stateBoostX) \
    X(m_stateBoostY) MC_RENAMED(X, m_stateNoWallPush, m_maybeStateForce2) X(m_stateScale) \
    X(m_stateNoAutoJump) X(m_stateDartSlide) X(m_stateHitHead) X(m_stateFlipGravity) X(m_stateForce) \
    X(m_stateForceVector) X(m_affectedByForces) X(m_platformerXVelocity) X(m_holdingRight) \
    X(m_holdingLeft) X(m_leftPressedFirst) MC_RENAMED(X, m_platformXMove, m_scaleXRelated) \
    MC_RENAMED(X, m_hasPlatformMomentum, m_maybeHasStopped) \
    MC_RENAMED(X, m_platformMomentum, m_xVelocityRelated) \
    MC_RENAMED(X, m_forcedSlopeSlide, m_maybeGoingCorrectSlopeDirection) X(m_isSliding) \
    MC_RENAMED(X, m_slopeSpeedBonus, m_maybeSlopeForce) \
    MC_RENAMED(X, m_platformRideTime, m_physDeltaRelated) \
    MC_RENAMED(X, m_slopeJumpCount, m_maybeSlidingTime) \
    MC_RENAMED(X, m_slopeJumpResetTime, m_maybeSlidingStartTime) X(m_changedDirectionsTime) \
    X(m_isMoving) MC_RENAMED(X, m_forcedSlideLeft, m_platformerMovingLeft) \
    MC_RENAMED(X, m_forcedSlideRight, m_platformerMovingRight) \
    MC_RENAMED(X, m_lastSlideLeft, m_isSlidingRight) \
    MC_RENAMED(X, m_slideSlopeAngle, m_maybeChangedDirectionAngle) X(m_jumpBuffered) \
    X(m_holdingButtons) X(m_touchedRings)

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
    unsigned int progress = 0;
    double levelTime = 0.0;

    void capture(PlayLayer* l) {
        collision1 = l->m_player1CollisionBlock;
        collision2 = l->m_player2CollisionBlock;
        currentStep = l->m_currentStep;
        progress = l->m_gameState.m_currentProgress;
        levelTime = l->m_gameState.m_levelTime;
    }
    void apply(PlayLayer* l) const {
        l->m_player1CollisionBlock = collision1;
        l->m_player2CollisionBlock = collision2;
        l->m_currentStep = currentStep;
        l->m_gameState.m_currentProgress = progress;   // the frame counter, in case the checkpoint rounds it
        l->m_gameState.m_levelTime = levelTime;
    }
};

/// One save: a practice checkpoint (GD's own state) plus what it leaves out.
struct Slot {
    Ref<CheckpointObject> checkpoint;
    PlayerSnapshot player1, player2;
    LayerSnapshot layerState;
    bool held[4][2] = {};
};

constexpr int kMaxSlots = 4;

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

    // The player's state, for comparing a replay with the macro's own run: positions and
    // velocities (scaled so a difference reads as units off over a few frames), and a hash of
    // the discrete state (game mode, gravity, size, speed, ground, held buttons).
    mc::Fingerprint fingerprint() const override {
        mc::Fingerprint fp;
        uint64_t h = 1469598103934665603ull;
        auto mix = [&](uint64_t v) {
            h ^= v;
            h *= 1099511628211ull;
        };
        auto bits = [](float f) {
            uint32_t u = 0;
            std::memcpy(&u, &f, sizeof(u));
            return static_cast<uint64_t>(u);
        };
        auto flag = [](bool b, int shift) { return static_cast<uint64_t>(b ? 1 : 0) << shift; };
        auto player = [&](PlayerObject* p, size_t at) {
            if (!p) return;
            fp.values[at] = p->m_positionX;
            fp.values[at + 1] = p->m_positionY;
            fp.values[at + 2] = p->m_yVelocity * 2.0;
            fp.values[at + 3] = p->m_platformerXVelocity * 2.0;
            mix(flag(p->m_isShip, 0) | flag(p->m_isBird, 1) | flag(p->m_isBall, 2) | flag(p->m_isDart, 3)
                | flag(p->m_isRobot, 4) | flag(p->m_isSpider, 5) | flag(p->m_isSwing, 6) | flag(p->m_isUpsideDown, 7)
                | flag(p->m_isOnGround, 8) | flag(p->m_isDashing, 9) | flag(p->m_isSideways, 10)
                | flag(p->m_isGoingLeft, 11) | flag(p->m_isPlatformer, 12));
            mix(bits(p->m_vehicleSize));
            mix(bits(p->m_playerSpeed));
            for (auto const& [button, down] : p->m_holdingButtons) {
                if (down) mix(0x100u + static_cast<uint64_t>(button));
            }
        };
        player(layer->m_player1, 0);
        bool const dual = layer->m_gameState.m_isDualMode;
        mix(dual ? 2 : 1);
        if (dual) player(layer->m_player2, 4);
        fp.hash = h;
        return fp;
    }

    bool keepsHeldButtons() const override { return true; }
    int maxSlots() const override { return kMaxSlots; }

    /// From the very start, nothing held.
    bool restart() override {
        m_slots.clear();
        layer->removeAllCheckpoints();
        layer->resetLevel();
        settle();
        for (auto p : {layer->m_player1, layer->m_player2}) {
            if (!p) continue;
            p->m_holdingButtons.clear();
            p->m_jumpBuffered = false;
            p->m_holdingLeft = false;
            p->m_holdingRight = false;
        }
        std::memset(m_held, 0, sizeof(m_held));
        return true;
    }

    bool save(int slot) override {
        if (slot < 0 || slot >= kMaxSlots) {
            fault = "too many saves at once";
            return false;
        }
        dropFrom(slot);
        CheckpointObject* checkpoint = layer->createCheckpoint();
        if (!checkpoint) {
            fault = "GD did not make a checkpoint";
            return false;
        }
        layer->storeCheckpoint(checkpoint);
        Slot sl;
        sl.checkpoint = checkpoint;
        sl.player1.capture(layer->m_player1);
        if (layer->m_gameState.m_isDualMode) sl.player2.capture(layer->m_player2);
        sl.layerState.capture(layer);
        std::memcpy(sl.held, m_held, sizeof(m_held));
        m_slots.push_back(std::move(sl));
        return true;
    }

    bool load(int slot) override {
        if (slot < 0 || slot >= static_cast<int>(m_slots.size())) {
            fault = "a save went missing";
            return false;
        }
        m_slots.resize(static_cast<size_t>(slot) + 1);
        auto const& sl = m_slots.back();
        // GD may have placed checkpoints of its own (auto checkpoints): ours must be the last
        auto checkpoints = layer->m_checkpointArray;
        while (checkpoints && checkpoints->count() > 0 && checkpoints->lastObject() != sl.checkpoint.data()) {
            layer->removeCheckpoint(false);
        }
        if (!checkpoints || checkpoints->count() == 0) {
            fault = "our checkpoint was removed";
            return false;
        }
        layer->resetLevel();   // practice mode: back to the last checkpoint
        settle();
        if (m_loads < 3 && layer->m_player1) {
            log::debug("measure: load {} -> frame {} (saved {}), GD's checkpoint is off by x {:.6f} y {:.6f}",
                m_loads, rawFrame(), sl.layerState.progress / 2, layer->m_player1->m_positionX - sl.player1.m_positionX,
                layer->m_player1->m_positionY - sl.player1.m_positionY);
        }
        // the fields GD leaves out or rounds, and the held buttons, as they were
        sl.player1.apply(layer->m_player1);
        if (sl.player2.valid) sl.player2.apply(layer->m_player2);
        sl.layerState.apply(layer);
        std::memcpy(m_held, sl.held, sizeof(m_held));
        ++m_loads;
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

    void clearSlots() {
        m_slots.clear();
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
    std::vector<Slot> m_slots;
    int m_loads = 0;

    /// After a reset: no stale inputs queued, alive.
    void settle() {
        layer->m_queuedButtons.clear();
        deadFlag = false;
        finishedFlag = false;
        m_pending.clear();
    }

    /// Drop our saves from `slot` up, and any checkpoint GD placed above the ones we keep.
    void dropFrom(int slot) {
        if (static_cast<int>(m_slots.size()) > slot) m_slots.resize(static_cast<size_t>(slot));
        CheckpointObject* keep = m_slots.empty() ? nullptr : m_slots.back().checkpoint.data();
        auto checkpoints = layer->m_checkpointArray;
        while (checkpoints && checkpoints->count() > 0 && checkpoints->lastObject() != keep) {
            layer->removeCheckpoint(false);
        }
    }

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
    std::vector<Ref<GameObject>> deco;   // left out of the level's sections while measuring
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

    auto hint = CCLabelBMFont::create("Each click is replayed earlier and later until it dies; when it lands off, the next clicks are moved to match.  Pause to cancel.", "chatFont.fnt");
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
    if (probe.recordingBaseline()) {
        run.detail->setString(fmt::format("playing the macro once{}", eta).c_str());
    } else if (probe.thinning()) {
        run.detail->setString(fmt::format("leaving out spam the run doesn't need{}", eta).c_str());
    } else {
        run.detail->setString(fmt::format("click {} of {}{}", std::min(probe.testedCount() + 1, probe.targetCount()),
            probe.targetCount(), eta).c_str());
    }
}

/// Decoration with no groups: no trigger can move it or point at it, and it never touches the player,
/// so taking it out of the level's sections can't change the run. GD's per-update passes over the
/// objects near the player (visibility, colours, animations, collision lists) then skip it, and those
/// run on every physics step while measuring.
size_t skipDecoration(Run& run) {
    auto layer = run.layer;
    if (!layer || !layer->m_objects) return 0;
    for (auto obj : CCArrayExt<GameObject*>(layer->m_objects)) {
        if (!obj || obj->m_objectType != GameObjectType::Decoration) continue;
        if (obj->m_groupCount > 0 || obj->m_hasGroupParent) continue;
        layer->removeObjectFromSection(obj);
        run.deco.emplace_back(obj);
    }
    return run.deco.size();
}

void putDecorationBack(Run& run) {
    if (run.layer && PlayLayer::get() == run.layer) {
        for (auto& obj : run.deco) run.layer->addToSection(obj);
    }
    run.deco.clear();
}

/// Put the level back the way the player had it. `restart`: start a normal attempt.
void restore(Run& run, bool restart) {
    auto layer = run.layer;
    unmute(run);
    if (run.cover) {
        run.cover->removeFromParent();
        run.cover = nullptr;
    }
    putDecorationBack(run);
    if (!layer || PlayLayer::get() != layer) return;
    run.driver.clearSlots();
    layer->removeAllCheckpoints();
    layer->setVisible(true);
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
    auto const& st = probe.stats();
    log::info("measure: {} of {} inputs measured ({} against a shorter run) in {:.1f} s, {} steps{}",
        measured, total, probe.shortenedCount(), seconds, probe.stepsUsed(),
        error.empty() ? std::string() : ", stopped: " + error);
    log::info("measure: {} keep the alignment, {} drift, {} need the next clicks moved; {} of {} realign searches found one; "
        "{} out-of-line runs followed further, {} of them died later; {} spam inputs left out ({} tried)",
        st.aligned, st.drifting, st.realigned, st.searchesFound, st.searches, st.driftChecks, st.driftDeaths, st.thinned, st.thinTries);
    log::info("measure: saves {} held / {} clean / {} restart, loads {} exact / {} not ({} only showed later), {} local references, {} resync steps{}{}",
        st.heldSaves, st.cleanSaves, st.restartSaves, st.exactLoads, st.inexactLoads, st.lateMismatches, st.localReferences, st.resyncSteps,
        st.heldSavesDropped ? ", held saves dropped" : "", st.deterministic ? "" : ", the game didn't replay the same way twice");
    double const L = std::max<double>(1.0, static_cast<double>(st.baselineFrames));
    log::info("measure: steps in run lengths: baseline {:.1f}, advance {:.1f}, tries {:.1f}, rescue {:.1f}, refine {:.1f}, local {:.1f}, save checks {:.1f}, followed further {:.1f}, spam {:.1f}",
        st.baselineSteps / L, st.advanceSteps / L, st.plainSteps / L, st.rescueSteps / L, st.refineSteps / L, st.localSteps / L,
        st.checkSteps / L, st.driftSteps / L, st.thinSteps / L);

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
        std::string moves = st.realigned + st.drifting > 0
            ? fmt::format(", {} move the next ones when off", st.realigned + st.drifting) : std::string();
        if (st.thinned > 0) moves += fmt::format(", {} spam inputs left out", st.thinned);
        Notification::create(fmt::format("Measured {} of {} clicks{}", measured, total, moves), NotificationIcon::Success, 3.f)->show();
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
        "When a click that's off changes where you fly (ship, wave), it also finds how the next clicks "
        "have to move, so the notes after it can move with you. Bot spam that changes nothing is left out. "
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
    mc::ProbeSettings settings;
    settings.realign = settings.refine = config().measureRealign;
    settings.thin = config().measureThinSpam;
    // clicks let go sooner than a hold note are circles: a late one comes with a late let-go
    settings.tapFrames = std::max(1, static_cast<int>(std::lround(config().gen.holdMinDuration * 240.0)));
    // past the side where the map's 300 window is as wide as it gets, a side that keeps coming back in
    // line can stop (not below 8 frames, so the saved windows stay useful if the map settings change)
    {
        auto const& gen = config().gen;
        double const top = std::max(gen.min300, gen.max300);
        for (int side = 1; side <= settings.maxShift; ++side) {
            if (mc::mapWindow300((2.0 * side + 1.0) / 240.0, gen) >= top - 1e-12) {
                settings.enoughShift = std::max(side, 8);
                break;
            }
        }
    }
    run->probe = std::make_unique<mc::WindowProbe>(mc::probeInputs(macro), settings);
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
    layer->setVisible(false);   // behind the cover anyway: don't spend time drawing it
    if (config().measureSkipDeco) {
        log::info("measure: left out {} decoration objects", skipDecoration(r));
    }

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
