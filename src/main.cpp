#include <Geode/Geode.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/ui/Button.hpp>
#include <algorithm>
#include <deque>
#include <string>
#include <unordered_map>

using namespace geode::prelude;

#if defined(GEODE_IS_WINDOWS)
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/RetryLevelLayer.hpp>

namespace {
constexpr double kRewindSnapshotInterval = 1.0 / 60.0;

struct TimedCheckpoint {
    double elapsed = 0.0;
    CheckpointObject* checkpoint = nullptr;
};

struct RecoveryRunState {
    double elapsed = 0.0;
    double automaticCheckpointClock = 0.0;
    double nextRewindSnapshot = 0.0;
    bool dead = false;
    bool assisted = false;
    double rewindTime = 0.0;
    CheckpointObject* rewindCheckpoint = nullptr;
    std::deque<TimedCheckpoint> rewindHistory;
    std::deque<TimedCheckpoint> automaticCheckpoints;
};

std::unordered_map<PlayLayer*, RecoveryRunState> s_runStates;

RecoveryRunState& runState(PlayLayer* layer) {
    return s_runStates[layer];
}

void releaseCheckpoints(std::deque<TimedCheckpoint>& checkpoints) {
    for (auto const& entry : checkpoints) {
        if (entry.checkpoint) {
            entry.checkpoint->release();
        }
    }
    checkpoints.clear();
}

void resetRunState(PlayLayer* layer) {
    auto& state = runState(layer);
    releaseCheckpoints(state.rewindHistory);
    releaseCheckpoints(state.automaticCheckpoints);
    state = RecoveryRunState{};
}

void destroyRunState(PlayLayer* layer) {
    auto found = s_runStates.find(layer);
    if (found == s_runStates.end()) {
        return;
    }
    releaseCheckpoints(found->second.rewindHistory);
    releaseCheckpoints(found->second.automaticCheckpoints);
    s_runStates.erase(found);
}

bool safeModeEnabled() {
    return Mod::get()->getSettingValue<bool>("safe-mode");
}

void notify(char const* message, NotificationIcon icon = NotificationIcon::Info) {
    if (Mod::get()->getSettingValue<bool>("notifications")) {
        Notification::create(message, icon)->show();
    }
}

void keepCheckpoint(
    std::deque<TimedCheckpoint>& checkpoints,
    double time,
    CheckpointObject* checkpoint
) {
    if (!checkpoint) {
        return;
    }
    checkpoint->retain();
    checkpoints.push_back({time, checkpoint});
}

void captureRewindCheckpoint(PlayLayer* layer, RecoveryRunState& state) {
    if (state.elapsed + 1e-8 < state.nextRewindSnapshot) {
        return;
    }

    keepCheckpoint(state.rewindHistory, state.elapsed, layer->createCheckpoint());
    state.nextRewindSnapshot = state.elapsed + kRewindSnapshotInterval;

    while (!state.rewindHistory.empty() &&
           state.rewindHistory.front().elapsed < state.elapsed - 2.0) {
        state.rewindHistory.front().checkpoint->release();
        state.rewindHistory.pop_front();
    }
}

void captureAutomaticCheckpoint(PlayLayer* layer, RecoveryRunState& state) {
    auto* checkpoint = layer->createCheckpoint();
    if (!checkpoint) {
        log::warn("Death Recovery could not capture an automatic checkpoint.");
        return;
    }

    keepCheckpoint(state.automaticCheckpoints, state.elapsed, checkpoint);
    state.automaticCheckpointClock = state.elapsed;
    log::info("Death Recovery saved an automatic checkpoint at {:.2f}s", state.elapsed);
}

void selectRewindCheckpoint(RecoveryRunState& state) {
    state.rewindCheckpoint = nullptr;
    state.rewindTime = 0.0;

    const double targetTime = state.elapsed - 1.0;
    if (targetTime < 0.0) {
        return;
    }

    for (auto const& snapshot : state.rewindHistory) {
        if (snapshot.elapsed <= targetTime) {
            state.rewindCheckpoint = snapshot.checkpoint;
            state.rewindTime = snapshot.elapsed;
        } else {
            break;
        }
    }
}

void markRunDead(RecoveryRunState& state) {
    if (state.dead) {
        return;
    }
    state.dead = true;
    selectRewindCheckpoint(state);
}

TimedCheckpoint recoveryTarget(RecoveryRunState& state) {
    if (Mod::get()->getSettingValue<bool>("prefer-auto-checkpoint") &&
        !state.automaticCheckpoints.empty()) {
        return state.automaticCheckpoints.back();
    }

    if (state.rewindCheckpoint) {
        return {state.rewindTime, state.rewindCheckpoint};
    }

    // Early deaths may happen before a full one-second rewind window exists.
    return state.automaticCheckpoints.empty()
        ? TimedCheckpoint{}
        : state.automaticCheckpoints.back();
}

void pruneRewindHistory(RecoveryRunState& state, double restoredTime) {
    while (!state.rewindHistory.empty() &&
           state.rewindHistory.back().elapsed > restoredTime) {
        state.rewindHistory.back().checkpoint->release();
        state.rewindHistory.pop_back();
    }
}

bool restoreCheckpoint(
    PlayLayer* layer,
    RecoveryRunState& state,
    TimedCheckpoint const& entry
) {
    if (!entry.checkpoint) {
        return false;
    }

    // GD's CheckpointObject stores the full saved game state; this is not a player teleport.
    layer->loadFromCheckpoint(entry.checkpoint);
    state.assisted = true;
    state.dead = false;
    state.elapsed = entry.elapsed;
    state.automaticCheckpointClock = entry.elapsed;
    pruneRewindHistory(state, entry.elapsed);
    return true;
}

class RecoveryCountdown final : public CCLayer {
public:
    static RecoveryCountdown* create(CCNode* overlay) {
        auto* result = new RecoveryCountdown();
        if (result && result->init(overlay)) {
            result->autorelease();
            return result;
        }
        delete result;
        return nullptr;
    }

    ~RecoveryCountdown() override {
        if (m_overlay) {
            m_overlay->release();
        }
    }

    bool init(CCNode* overlay) {
        if (!CCLayer::init()) {
            return false;
        }

        m_overlay = overlay;
        if (m_overlay) {
            m_overlay->retain();
        }

        auto const size = CCDirector::sharedDirector()->getWinSize();
        if (auto* dim = CCLayerColor::create(ccc4(0, 0, 0, 150))) {
            this->addChild(dim, 0);
        }

        m_label = CCLabelBMFont::create("3", "bigFont.fnt");
        if (!m_label) {
            return false;
        }
        m_label->setScale(2.0f);
        m_label->setPosition(ccp(size.width * 0.5f, size.height * 0.5f));
        this->addChild(m_label, 1);
        this->schedule(schedule_selector(RecoveryCountdown::tick), 1.0f);
        return true;
    }

    void tick(float) {
        --m_count;
        if (m_count > 0) {
            m_label->setString(std::to_string(m_count).c_str());
            return;
        }

        this->unschedule(schedule_selector(RecoveryCountdown::tick));
        if (m_overlay) {
            m_overlay->removeFromParentAndCleanup(true);
            m_overlay->release();
            m_overlay = nullptr;
        }

        if (auto* layer = PlayLayer::get()) {
            layer->resumeSchedulerAndActions();
            layer->resume();
        }

        notify("Death Recovery resumed the run", NotificationIcon::Success);
        this->removeFromParentAndCleanup(true);
    }

private:
    int m_count = 3;
    CCLabelBMFont* m_label = nullptr;
    CCNode* m_overlay = nullptr;
};

bool beginRestore(
    PlayLayer* layer,
    RecoveryRunState& state,
    TimedCheckpoint const& checkpoint,
    PauseLayer* pauseLayer
) {
    if (!layer || !pauseLayer || !checkpoint.checkpoint) {
        return false;
    }

    auto* scene = CCDirector::sharedDirector()->getRunningScene();
    if (!scene) {
        return false;
    }

    auto* retryLayer = typeinfo_cast<RetryLevelLayer*>(pauseLayer->getParent());
    CCNode* overlay = retryLayer
        ? static_cast<CCNode*>(retryLayer)
        : static_cast<CCNode*>(pauseLayer);

    auto* countdown = RecoveryCountdown::create(overlay);
    if (!countdown) {
        return false;
    }

    layer->pauseSchedulerAndActions();
    if (!restoreCheckpoint(layer, state, checkpoint)) {
        layer->resumeSchedulerAndActions();
        return false;
    }

    // Loading a checkpoint can touch the game's scheduler state. Keep the restored
    // level frozen until the countdown layer resumes it.
    layer->pauseSchedulerAndActions();
    overlay->setVisible(false);
    scene->addChild(countdown, 100000);
    notify("Run marked assisted after recovery", NotificationIcon::Warning);
    return true;
}
} // namespace

class $modify(DeathRecoveryPlayLayer, PlayLayer) {
    void onEnterTransitionDidFinish() {
        PlayLayer::onEnterTransitionDidFinish();
        resetRunState(this);
    }

    void fullReset() {
        PlayLayer::fullReset();
        resetRunState(this);
    }

    void postUpdate(float dt) {
        auto& state = runState(this);
        if (!state.dead) {
            state.elapsed += std::max(0.0f, dt);
        }

        PlayLayer::postUpdate(dt);
        // destroyPlayer is the main death signal. Checking the player flags after
        // the base update catches deaths caused through alternate game paths too.
        if ((m_player1 && m_player1->m_isDead) || (m_player2 && m_player2->m_isDead)) {
            markRunDead(state);
        }
        if (state.dead) {
            return;
        }

        captureRewindCheckpoint(this, state);

        if (!Mod::get()->getSettingValue<bool>("auto-checkpoints")) {
            return;
        }

        const int interval = std::clamp(
            Mod::get()->getSettingValue<int>("checkpoint-interval"),
            1,
            60
        );

        // Reschedule from the current run time. Re-enabling checkpoints cannot create
        // a burst of stale checkpoints, and changing the interval takes effect in-run.
        if (state.elapsed - state.automaticCheckpointClock >= interval) {
            captureAutomaticCheckpoint(this, state);
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        auto& state = runState(this);
        if (player && (player == m_player1 || player == m_player2)) {
            markRunDead(state);
        }
        PlayLayer::destroyPlayer(player, object);
    }

    void checkForEnd() {
        auto found = s_runStates.find(this);
        if (safeModeEnabled() && found != s_runStates.end() && found->second.assisted) {
            return;
        }
        PlayLayer::checkForEnd();
    }

    void levelComplete() {
        auto found = s_runStates.find(this);
        if (safeModeEnabled() && found != s_runStates.end() && found->second.assisted) {
            notify("Safe Mode blocked completion after recovery", NotificationIcon::Warning);
            return;
        }
        PlayLayer::levelComplete();
    }

    void showNewBest(
        bool newReward,
        int orbs,
        int diamonds,
        bool demonKey,
        bool noRetry,
        bool noTitle
    ) {
        auto found = s_runStates.find(this);
        if (safeModeEnabled() && found != s_runStates.end() && found->second.assisted) {
            notify("Safe Mode blocked a new record after recovery", NotificationIcon::Warning);
            return;
        }
        PlayLayer::showNewBest(newReward, orbs, diamonds, demonKey, noRetry, noTitle);
    }

    void onExit() {
        destroyRunState(this);
        PlayLayer::onExit();
    }
};

class $modify(DeathRecoveryPauseLayer, PauseLayer) {
    struct Fields {
        bool recoveryButtonHeld = false;
        bool longPressTriggered = false;
        float recoveryButtonHoldTime = 0.0f;
    };

    void customSetup() {
        PauseLayer::customSetup();

        auto* layer = PlayLayer::get();
        if (!layer) {
            return;
        }

        auto found = s_runStates.find(layer);
        const bool isDead = found != s_runStates.end() && found->second.dead;

        auto* rewindSprite = CCSprite::create(
            isDead ? "rewind-enabled.png"_spr : "rewind-disabled.png"_spr
        );
        if (rewindSprite) {
            auto const size = CCDirector::sharedDirector()->getWinSize();
            const float targetSize = std::clamp(size.height * 0.075f, 44.0f, 60.0f);
            rewindSprite->setScale(targetSize / rewindSprite->getContentSize().height);

            auto* rewindButton = geode::Button::createWithNode(rewindSprite);
            if (rewindButton) {
                rewindButton->setID("rewind-button"_spr);
                rewindButton->setAnimationType(geode::Button::AnimationType::None);
                rewindButton->setTouchMultiplier(1.5f);
                // Keep touch enabled while alive so a 3-second hold can still open
                // settings. Its supplied gray artwork communicates the disabled state.
                rewindButton->setEnabled(true);
                rewindButton->setPosition(ccp(size.width - 105.0f, size.height * 0.43f));
                rewindButton->setSelectCallback([this](geode::Button*) {
                    m_fields->recoveryButtonHeld = true;
                    m_fields->recoveryButtonHoldTime = 0.0f;
                    m_fields->longPressTriggered = false;
                });
                rewindButton->setUnselectCallback([this](geode::Button*) {
                    m_fields->recoveryButtonHeld = false;
                });
                rewindButton->setActivateCallback([this](geode::Button*) {
                    this->onRecoveryButtonActivated();
                });
                this->addChild(rewindButton, 10000);
            }
        } else {
            log::error("Death Recovery could not load its rewind button image.");
        }

        // Poll on the global scheduler with the pause flag off. A delayed action or
        // node-scheduled timer can stop when Geometry Dash pauses the play layer.
        CCScheduler::get()->scheduleSelector(
            schedule_selector(DeathRecoveryPauseLayer::updateRecoveryHold),
            this,
            0.05f,
            false
        );
    }

    void onExit() {
        CCScheduler::get()->unscheduleSelector(
            schedule_selector(DeathRecoveryPauseLayer::updateRecoveryHold),
            this
        );
        PauseLayer::onExit();
    }

    void updateRecoveryHold(float dt) {
        if (!m_fields->recoveryButtonHeld || m_fields->longPressTriggered) {
            return;
        }
        m_fields->recoveryButtonHoldTime += dt;
        if (m_fields->recoveryButtonHoldTime >= 3.0f) {
            m_fields->longPressTriggered = true;
            m_fields->recoveryButtonHeld = false;
            openSettingsPopup(Mod::get());
        }
    }

    void onRecoveryButtonActivated() {
        if (m_fields->longPressTriggered) {
            m_fields->longPressTriggered = false;
            return;
        }

        auto* layer = PlayLayer::get();
        auto found = layer ? s_runStates.find(layer) : s_runStates.end();
        if (found == s_runStates.end() || !found->second.dead) {
            return;
        }
        auto const checkpoint = recoveryTarget(found->second);
        if (!checkpoint.checkpoint) {
            notify("No saved checkpoint was available for this recovery.", NotificationIcon::Warning);
            return;
        }

        if (beginRestore(layer, found->second, checkpoint, this)) {
            notify("Saved checkpoint restored", NotificationIcon::Success);
        }
    }
};

class $modify(DeathRecoveryRetryLevelLayer, RetryLevelLayer) {
    void customSetup() {
        RetryLevelLayer::customSetup();

        auto* layer = PlayLayer::get();
        auto found = layer ? s_runStates.find(layer) : s_runStates.end();
        if (found == s_runStates.end() || !found->second.dead) {
            return;
        }

        if (auto* pauseLayer = PauseLayer::create(true)) {
            this->addChild(pauseLayer, 10000);
        }
    }
};
#endif

$on_mod(Loaded) {
#if defined(GEODE_IS_WINDOWS)
    log::info("Death Recovery recovery controls loaded for Windows.");
#else
    log::warn("Death Recovery gameplay hooks are currently available on Windows only.");
#endif
}
