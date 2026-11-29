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
constexpr double kRewindSnapshotInterval = 1.0 / 30.0;
constexpr int kSettingsHoldActionTag = 76139;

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
    size_t selectedAutomaticCheckpoint = 0;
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
    state.selectedAutomaticCheckpoint = state.automaticCheckpoints.size() - 1;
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
        if (!state.dead) {
            state.dead = true;
            selectRewindCheckpoint(state);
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
        CCLabelBMFont* checkpointLabel = nullptr;
        bool longPressTriggered = false;
    };

    static std::string checkpointButtonText(RecoveryRunState const& state) {
        if (state.automaticCheckpoints.empty()) {
            return "CP: none";
        }

        auto const index = std::min(
            state.selectedAutomaticCheckpoint,
            state.automaticCheckpoints.size() - 1
        );
        return "CP " + std::to_string(index + 1) + "/" +
            std::to_string(state.automaticCheckpoints.size());
    }

    void customSetup() {
        PauseLayer::customSetup();

        auto* layer = PlayLayer::get();
        if (!layer) {
            return;
        }

        auto found = s_runStates.find(layer);
        const bool isDead = found != s_runStates.end() && found->second.dead;
        auto* menu = CCMenu::create();
        if (!menu) {
            return;
        }
        menu->setPosition(CCPointZero);
        menu->setID("death-recovery-menu"_spr);

        auto* rewindSprite = CCSprite::create(
            isDead ? "rewind-enabled.png"_spr : "rewind-disabled.png"_spr
        );
        if (rewindSprite) {
            auto const size = CCDirector::sharedDirector()->getWinSize();
            const float targetSize = std::clamp(size.height * 0.09f, 20.0f, 32.0f);
            rewindSprite->setScale(targetSize / rewindSprite->getContentSize().height);

            auto* rewindButton = geode::Button::createWithNode(rewindSprite);
            if (rewindButton) {
                rewindButton->setID("rewind-button"_spr);
                rewindButton->setAnimationType(geode::Button::AnimationType::None);
                rewindButton->setTouchMultiplier(1.6f);
                rewindButton->setEnabled(true);
                rewindButton->setPosition(ccp(size.width - targetSize * 0.85f, size.height * 0.43f));
                rewindButton->setSelectCallback([this](geode::Button*) {
                    this->onRecoveryButtonSelected();
                });
                rewindButton->setUnselectCallback([this](geode::Button*) {
                    this->stopActionByTag(kSettingsHoldActionTag);
                });
                rewindButton->setActivateCallback([this](geode::Button*) {
                    this->onRecoveryButtonActivated();
                });
                this->addChild(rewindButton, 10000);
            }
        } else {
            log::error("Death Recovery could not load its rewind button image.");
        }

        auto* checkpointLabel = CCLabelBMFont::create(
            found == s_runStates.end()
                ? "CP: none"
                : checkpointButtonText(found->second).c_str(),
            "bigFont.fnt"
        );
        if (!checkpointLabel) {
            return;
        }
        checkpointLabel->setScale(0.55f);
        m_fields->checkpointLabel = checkpointLabel;

        auto* chooseButton = CCMenuItemSpriteExtra::create(
            checkpointLabel,
            this,
            menu_selector(DeathRecoveryPauseLayer::onChooseCheckpoint)
        );
        const bool hasCheckpoints =
            found != s_runStates.end() &&
            !found->second.automaticCheckpoints.empty();
        chooseButton->setEnabled(hasCheckpoints);
        chooseButton->setPosition(ccp(
            CCDirector::sharedDirector()->getWinSize().width - 43.0f,
            CCDirector::sharedDirector()->getWinSize().height * 0.30f
        ));
        menu->addChild(chooseButton);

        auto* restoreLabel = CCLabelBMFont::create("Restore", "bigFont.fnt");
        if (!restoreLabel) {
            return;
        }
        restoreLabel->setScale(0.55f);
        auto* restoreButton = CCMenuItemSpriteExtra::create(
            restoreLabel,
            this,
            menu_selector(DeathRecoveryPauseLayer::onRestoreCheckpoint)
        );
        restoreButton->setEnabled(hasCheckpoints);
        restoreButton->setPosition(ccp(
            CCDirector::sharedDirector()->getWinSize()->width - 43.0f,
            CCDirector::sharedDirector()->getWinSize()->height * 0.21f
        ));
        menu->addChild(restoreButton);

        this->addChild(menu, 10001);
    }

    void onRecoveryButtonSelected() {
        m_fields->longPressTriggered = false;
        this->stopActionByTag(kSettingsHoldActionTag);

        auto* holdAction = CCSequence::create(
            CCDelayTime::create(3.0f),
            CCCallFunc::create(
                this,
                callfunc_selector(DeathRecoveryPauseLayer::onRecoveryHoldComplete)
            ),
            nullptr
        );
        if (!holdAction) {
            return;
        }
        holdAction->setTag(kSettingsHoldActionTag);
        this->runAction(holdAction);
    }

    void onRecoveryHoldComplete() {
        m_fields->longPressTriggered = true;
        openSettingsPopup(Mod::get());
    }

    void onRecoveryButtonActivated() {
        this->stopActionByTag(kSettingsHoldActionTag);
        if (m_fields->longPressTriggered) {
            m_fields->longPressTriggered = false;
            return;
        }

        auto* layer = PlayLayer::get();
        auto found = layer ? s_runStates.find(layer) : s_runStates.end();
        if (found == s_runStates.end() || !found->second.dead) {
            return;
        }
        if (!found->second.rewindCheckpoint) {
            notify("No one-second rewind snapshot was available for this death.", NotificationIcon::Warning);
            return;
        }

        TimedCheckpoint entry{
            found->second.rewindTime,
            found->second.rewindCheckpoint
        };
        if (beginRestore(layer, found->second, entry, this)) {
            notify("Rewound to the saved state before death", NotificationIcon::Success);
        }
    }

    void onChooseCheckpoint(CCObject*) {
        auto* layer = PlayLayer::get();
        auto found = layer ? s_runStates.find(layer) : s_runStates.end();
        if (found == s_runStates.end() || found->second.automaticCheckpoints.empty()) {
            return;
        }

        auto& state = found->second;
        state.selectedAutomaticCheckpoint =
            (state.selectedAutomaticCheckpoint + 1) % state.automaticCheckpoints.size();
        m_fields->checkpointLabel->setString(checkpointButtonText(state).c_str());
    }

    void onRestoreCheckpoint(CCObject*) {
        auto* layer = PlayLayer::get();
        auto found = layer ? s_runStates.find(layer) : s_runStates.end();
        if (found == s_runStates.end() || found->second.automaticCheckpoints.empty()) {
            return;
        }

        auto& state = found->second;
        state.selectedAutomaticCheckpoint = std::min(
            state.selectedAutomaticCheckpoint,
            state.automaticCheckpoints.size() - 1
        );
        auto const checkpoint = state.automaticCheckpoints[state.selectedAutomaticCheckpoint];
        if (beginRestore(layer, state, checkpoint, this)) {
            notify("Automatic checkpoint restored", NotificationIcon::Success);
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
