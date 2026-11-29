#include <Geode/Geode.hpp>
#include <algorithm>

using namespace geode::prelude;

#if defined(GEODE_IS_WINDOWS)

#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/RetryLevelLayer.hpp>

#include <deque>
#include <unordered_map>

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
    std::deque<TimedCheckpoint> rewindHistory;
    std::deque<TimedCheckpoint> automaticCheckpoints;
};

std::unordered_map<PlayLayer*, RecoveryRunState> s_runStates;

RecoveryRunState& runState(PlayLayer* layer) {
    return s_runStates[layer];
}

void releaseCheckpoints(std::deque<TimedCheckpoint>& checkpoints) {
    for (auto const& checkpoint : checkpoints) {
        if (checkpoint.checkpoint) {
            checkpoint.checkpoint->release();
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

void keepCheckpoint(std::deque<TimedCheckpoint>& checkpoints, double time, CheckpointObject* checkpoint) {
    if (!checkpoint) {
        return;
    }
    checkpoint->retain();
    checkpoints.push_back({time, checkpoint});
}

void captureRewindCheckpoint(PlayLayer* layer, RecoveryRunState& state) {
    auto* checkpoint = layer->createCheckpoint();
    keepCheckpoint(state.rewindHistory, state.elapsed, checkpoint);

    while (!state.rewindHistory.empty() &&
           state.rewindHistory.front().elapsed < state.elapsed - 2.0) {
        state.rewindHistory.front().checkpoint->release();
        state.rewindHistory.pop_front();
    }
}

void captureAutomaticCheckpoint(PlayLayer* layer, RecoveryRunState& state) {
    auto* checkpoint = layer->createCheckpoint();
    keepCheckpoint(state.automaticCheckpoints, state.elapsed, checkpoint);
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
        }
        else {
            break;
        }
    }
}

bool restoreBeforeDeath(PlayLayer* layer) {
    auto found = s_runStates.find(layer);
    if (found == s_runStates.end()) {
        return false;
    }

    auto& state = found->second;
    if (!state.dead || !state.rewindCheckpoint) {
        return false;
    }

    auto* checkpoint = state.rewindCheckpoint;
    const double rewindTime = state.rewindTime;

    // Use Geometry Dash's full CheckpointObject state, not a player teleport.
    layer->loadFromCheckpoint(checkpoint);
    state.assisted = true;
    state.dead = false;
    state.elapsed = rewindTime;
    state.nextAutomaticCheckpoint =
        rewindTime + std::max(1, Mod::get()->getSettingValue<int>("checkpoint-interval"));

    while (!state.rewindHistory.empty() &&
           state.rewindHistory.back().elapsed > rewindTime) {
        state.rewindHistory.back().checkpoint->release();
        state.rewindHistory.pop_back();
    }

    return true;
}

class RecoveryCountdown final : public CCLayer {
public:
    static RecoveryCountdown* create(RetryLevelLayer* retryLayer) {
        auto* result = new RecoveryCountdown();
        if (result && result->init(retryLayer)) {
            result->autorelease();
            return result;
        }
        delete result;
        return nullptr;
    }

    bool init(RetryLevelLayer* retryLayer) {
        if (!CCLayer::init()) {
            return false;
        }

        m_retryLayer = retryLayer;
        if (m_retryLayer) {
            m_retryLayer->retain();
        }

        auto const size = CCDirector::sharedDirector()->getWinSize();
        m_label = CCLabelBMFont::create("3", "bigFont.fnt");
        if (!m_label) {
            return false;
        }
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
        if (m_retryLayer) {
            m_retryLayer->removeFromParentAndCleanup(true);
            m_retryLayer->release();
            m_retryLayer = nullptr;
        }

        if (auto* layer = PlayLayer::get()) {
            layer->resumeSchedulerAndActions();
            layer->resume();
        }

        Notification::create("Death Recovery resumed the run", NotificationIcon::Success)->show();
        this->removeFromParentAndCleanup(true);
    }

private:
    int m_count = 3;
    CCLabelBMFont* m_label = nullptr;
    RetryLevelLayer* m_retryLayer = nullptr;
};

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

        const int interval = std::max(1, Mod::get()->getSettingValue<int>("checkpoint-interval"));
        if (state.elapsed >= state.nextAutomaticCheckpoint) {
            captureAutomaticCheckpoint(this, state);
            state.nextAutomaticCheckpoint = state.elapsed + interval;
            log::info("Death Recovery saved a reusable automatic checkpoint at {:.2f}s", state.elapsed);
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        PlayLayer::destroyPlayer(player, object);

        auto& state = runState(this);
        if (state.dead) {
            return;
        }

        state.dead = true;
        selectRewindCheckpoint(state);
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
            Notification::create("Safe Mode blocked completion after recovery", NotificationIcon::Warning)->show();
            return;
        }
        PlayLayer::levelComplete();
    }

    void showNewBest(bool newReward, int orbs, int diamonds, bool demonKey, bool noRetry, bool noTitle) {
        auto found = s_runStates.find(this);
        if (safeModeEnabled() && found != s_runStates.end() && found->second.assisted) {
            Notification::create("Safe Mode blocked a new record after recovery", NotificationIcon::Warning)->show();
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
    void customSetup() {
        PauseLayer::customSetup();

        auto* layer = PlayLayer::get();
        if (!layer) {
            return;
        }

        auto found = s_runStates.find(layer);
        const bool canRewind =
            found != s_runStates.end() &&
            found->second.dead &&
            found->second.rewindCheckpoint;

        auto* label = CCLabelBMFont::create("Rewind", "bigFont.fnt");
        if (!label) {
            return;
        }
        if (!canRewind) {
            label->setColor(ccc3(145, 145, 145));
        }

        auto* button = CCMenuItemSpriteExtra::create(
            label, this, menu_selector(DeathRecoveryPauseLayer::onDeathRecoveryRewind)
        );
        button->setEnabled(canRewind);

        auto* menu = CCMenu::create();
        menu->setPosition(CCPointZero);
        menu->addChild(button);

        auto const size = CCDirector::sharedDirector()->getWinSize();
        button->setPosition(ccp(size.width * 0.5f, size.height * 0.16f));
        this->addChild(menu, 10000);
    }

    void onDeathRecoveryRewind(CCObject*) {
        auto* layer = PlayLayer::get();
        auto* retryLayer = typeinfo_cast<RetryLevelLayer*>(this->getParent());
        auto* scene = CCDirector::sharedDirector()->getRunningScene();
        if (!layer || !retryLayer || !scene || !restoreBeforeDeath(layer)) {
            return;
        }

        retryLayer->setVisible(false);
        layer->pauseSchedulerAndActions();

        auto* countdown = RecoveryCountdown::create(retryLayer);
        if (!countdown) {
            layer->resumeSchedulerAndActions();
            retryLayer->setVisible(true);
            return;
        }

        scene->addChild(countdown, 100000);
        Notification::create("Safe Mode marked this run as assisted", NotificationIcon::Warning)->show();
    }
};

class $modify(DeathRecoveryRetryLevelLayer, RetryLevelLayer) {
    void customSetup() {
        RetryLevelLayer::customSetup();

        auto* layer = PlayLayer::get();
        auto found = layer ? s_runStates.find(layer) : s_runStates.end();
        if (found == s_runStates.end() ||
            !found->second.dead ||
            !found->second.rewindCheckpoint) {
            return;
        }

        // Keep the recovery control inside PauseLayer and show that menu over retry.
        if (auto* pauseLayer = PauseLayer::create(true)) {
            this->addChild(pauseLayer, 10000);
        }
    }
};

#endif

$on_mod(Loaded) {
#if defined(GEODE_IS_WINDOWS)
    log::info("Death Recovery full-state rewind hooks loaded for Windows.");
#else
    log::warn("Death Recovery recovery hooks are currently available on Windows only.");
#endif
}
