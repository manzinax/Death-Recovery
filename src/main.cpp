#include <Geode/Geode.hpp>
#include <Geode/ui/GeodeUI.hpp>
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
struct TimedCheckpoint {
    double elapsed = 0.0;
    CheckpointObject* checkpoint = nullptr;
};

struct RecoveryRunState {
    double elapsed = 0.0;
    double nextAutomaticCheckpoint = 5.0;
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
        if (entry.checkpoint) entry.checkpoint->release();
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
    if (found == s_runStates.end()) return;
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

void keepCheckpoint(std::deque<TimedCheckpoint>& checkpoints, double time, CheckpointObject* checkpoint) {
    if (!checkpoint) return;
    checkpoint->retain();
    checkpoints.push_back({time, checkpoint});
}

void captureRewindCheckpoint(PlayLayer* layer, RecoveryRunState& state) {
    keepCheckpoint(state.rewindHistory, state.elapsed, layer->createCheckpoint());
    while (!state.rewindHistory.empty() &&
           state.rewindHistory.front().elapsed < state.elapsed - 2.0) {
        state.rewindHistory.front().checkpoint->release();
        state.rewindHistory.pop_front();
    }
}

void captureAutomaticCheckpoint(PlayLayer* layer, RecoveryRunState& state) {
    auto* checkpoint = layer->createCheckpoint();
    if (!checkpoint) return;
    keepCheckpoint(state.automaticCheckpoints, state.elapsed, checkpoint);
    state.selectedAutomaticCheckpoint = state.automaticCheckpoints.size() - 1;
}

void selectRewindCheckpoint(RecoveryRunState& state) {
    state.rewindCheckpoint = nullptr;
    state.rewindTime = 0.0;
    const double targetTime = state.elapsed - 1.0;
    if (targetTime < 0.0) return;
    for (auto const& snapshot : state.rewindHistory) {
        if (snapshot.elapsed <= targetTime) {
            state.rewindCheckpoint = snapshot.checkpoint;
            state.rewindTime = snapshot.elapsed;
        } else break;
    }
}

void pruneRewindHistory(RecoveryRunState& state, double restoredTime) {
    while (!state.rewindHistory.empty() &&
           state.rewindHistory.back().elapsed > restoredTime) {
        state.rewindHistory.back().checkpoint->release();
        state.rewindHistory.pop_back();
    }
}

bool restoreCheckpoint(PlayLayer* layer, RecoveryRunState& state, TimedCheckpoint const& entry) {
    if (!entry.checkpoint) return false;
    // GD's CheckpointObject contains the saved game state; this is not a player teleport.
    layer->loadFromCheckpoint(entry.checkpoint);
    state.assisted = true;
    state.dead = false;
    state.elapsed = entry.elapsed;
    state.nextAutomaticCheckpoint = entry.elapsed +
        std::max(1, Mod::get()->getSettingValue<int>("checkpoint-interval"));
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

    bool init(CCNode* overlay) {
        if (!CCLayer::init()) return false;
        m_overlay = overlay;
        if (m_overlay) m_overlay->retain();
        auto const size = CCDirector::sharedDirector()->getWinSize();
        m_label = CCLabelBMFont::create("3", "bigFont.fnt");
        if (!m_label) return false;
        m_label->setScale(1.5f);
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

bool beginRestore(PlayLayer* layer, RecoveryRunState& state,
                  TimedCheckpoint const& checkpoint, PauseLayer* pauseLayer) {
    if (!layer || !pauseLayer || !checkpoint.checkpoint) return false;
    auto* scene = CCDirector::sharedDirector()->getRunningScene();
    if (!scene) return false;
    auto* retryLayer = typeinfo_cast<RetryLevelLayer*>(pauseLayer->getParent());
    CCNode* overlay = retryLayer ? static_cast<CCNode*>(retryLayer) : static_cast<CCNode*>(pauseLayer);
    auto* countdown = RecoveryCountdown::create(overlay);
    if (!countdown || !restoreCheckpoint(layer, state, checkpoint)) return false;
    overlay->setVisible(false);
    layer->pauseSchedulerAndActions();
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
        if (!state.dead) state.elapsed += std::max(0.0f, dt);
        PlayLayer::postUpdate(dt);
        if (state.dead) return;
        captureRewindCheckpoint(this, state);
        if (!Mod::get()->getSettingValue<bool>("auto-checkpoints")) return;
        const int interval = std::max(1, Mod::get()->getSettingValue<int>("checkpoint-interval"));
        if (state.elapsed >= state.nextAutomaticCheckpoint) {
            captureAutomaticCheckpoint(this, state);
            state.nextAutomaticCheckpoint += interval;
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
        if (safeModeEnabled() && found != s_runStates.end() && found->second.assisted) return;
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

    void showNewBest(bool newReward, int orbs, int diamonds, bool demonKey, bool noRetry, bool noTitle) {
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
    };

    static std::string checkpointButtonText(RecoveryRunState const& state) {
        if (state.automaticCheckpoints.empty()) return "Checkpoint: none";
        auto const index = std::min(state.selectedAutomaticCheckpoint, state.automaticCheckpoints.size() - 1);
        auto const seconds = static_cast<int>(state.automaticCheckpoints[index].elapsed);
        return "Checkpoint " + std::to_string(index + 1) + "/" +
            std::to_string(state.automaticCheckpoints.size()) + " (" +
            std::to_string(seconds) + "s)";
    }

    void customSetup() {
        PauseLayer::customSetup();
        auto* layer = PlayLayer::get();
        if (!layer) return;
        auto found = s_runStates.find(layer);
        const bool canRewind = found != s_runStates.end() &&
            found->second.dead && found->second.rewindCheckpoint;
        auto* menu = CCMenu::create();
        if (!menu) return;
        menu->setPosition(CCPointZero);

        auto* rewindLabel = CCLabelBMFont::create("Rewind", "bigFont.fnt");
        if (!rewindLabel) return;
        if (!canRewind) rewindLabel->setColor(ccc3(145, 145, 145));
        auto* rewindButton = CCMenuItemSpriteExtra::create(
            rewindLabel, this, menu_selector(DeathRecoveryPauseLayer::onDeathRecoveryRewind));
        rewindButton->setEnabled(canRewind);
        rewindButton->setPosition(ccp(0, 112));
        menu->addChild(rewindButton);

        auto* checkpointLabel = CCLabelBMFont::create(
            found == s_runStates.end() ? "Checkpoint: none" : checkpointButtonText(found->second).c_str(),
            "bigFont.fnt");
        if (!checkpointLabel) return;
        m_fields->checkpointLabel = checkpointLabel;
        auto* chooseButton = CCMenuItemSpriteExtra::create(
            checkpointLabel, this, menu_selector(DeathRecoveryPauseLayer::onChooseCheckpoint));
        chooseButton->setEnabled(found != s_runStates.end() && !found->second.automaticCheckpoints.empty());
        chooseButton->setPosition(ccp(0, 72));
        menu->addChild(chooseButton);

        auto* restoreLabel = CCLabelBMFont::create("Restore Checkpoint", "bigFont.fnt");
        auto* restoreButton = CCMenuItemSpriteExtra::create(
            restoreLabel, this, menu_selector(DeathRecoveryPauseLayer::onRestoreCheckpoint));
        restoreButton->setEnabled(found != s_runStates.end() && !found->second.automaticCheckpoints.empty());
        restoreButton->setPosition(ccp(0, 32));
        menu->addChild(restoreButton);

        auto* optionsLabel = CCLabelBMFont::create("Options", "bigFont.fnt");
        auto* optionsButton = CCMenuItemSpriteExtra::create(
            optionsLabel, this, menu_selector(DeathRecoveryPauseLayer::onDeathRecoveryOptions));
        optionsButton->setPosition(ccp(0, -8));
        menu->addChild(optionsButton);
        this->addChild(menu, 10000);
    }

    void onChooseCheckpoint(CCObject*) {
        auto* layer = PlayLayer::get();
        auto found = layer ? s_runStates.find(layer) : s_runStates.end();
        if (found == s_runStates.end() || found->second.automaticCheckpoints.empty()) return;
        auto& state = found->second;
        state.selectedAutomaticCheckpoint =
            (state.selectedAutomaticCheckpoint + 1) % state.automaticCheckpoints.size();
        m_fields->checkpointLabel->setString(checkpointButtonText(state).c_str());
    }

    void onRestoreCheckpoint(CCObject*) {
        auto* layer = PlayLayer::get();
        auto found = layer ? s_runStates.find(layer) : s_runStates.end();
        if (found == s_runStates.end() || found->second.automaticCheckpoints.empty()) return;
        auto& state = found->second;
        state.selectedAutomaticCheckpoint =
            std::min(state.selectedAutomaticCheckpoint, state.automaticCheckpoints.size() - 1);
        if (beginRestore(layer, state, state.automaticCheckpoints[state.selectedAutomaticCheckpoint], this)) {
            notify("Automatic checkpoint restored", NotificationIcon::Success);
        }
    }

    void onDeathRecoveryRewind(CCObject*) {
        auto* layer = PlayLayer::get();
        auto found = layer ? s_runStates.find(layer) : s_runStates.end();
        if (found == s_runStates.end() || !found->second.dead || !found->second.rewindCheckpoint) return;
        TimedCheckpoint entry{found->second.rewindTime, found->second.rewindCheckpoint};
        if (beginRestore(layer, found->second, entry, this)) {
            notify("Rewound to one second before death", NotificationIcon::Success);
        }
    }

    void onDeathRecoveryOptions(CCObject*) {
        openSettingsPopup(Mod::get());
    }
};

class $modify(DeathRecoveryRetryLevelLayer, RetryLevelLayer) {
    void customSetup() {
        RetryLevelLayer::customSetup();
        auto* layer = PlayLayer::get();
        auto found = layer ? s_runStates.find(layer) : s_runStates.end();
        if (found == s_runStates.end() || !found->second.dead ||
            (!found->second.rewindCheckpoint && found->second.automaticCheckpoints.empty())) return;
        if (auto* pauseLayer = PauseLayer::create(true)) this->addChild(pauseLayer, 10000);
    }
};
#endif

$on_mod(Loaded) {
#if defined(GEODE_IS_WINDOWS)
    log::info("Death Recovery hooks loaded for Windows.");
#else
    log::warn("Death Recovery gameplay hooks are currently available on Windows only.");
#endif
}
