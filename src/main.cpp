#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/GameStatsManager.hpp>
#include "pathfinder.hpp"

using namespace geode::prelude;
using pf::Pathfinder;

static bool isThePlayLayer(GJBaseGameLayer* layer) {
    auto pl = PlayLayer::get();
    return pl && static_cast<GJBaseGameLayer*>(pl) == layer;
}

class $modify(PFGameLayer, GJBaseGameLayer) {
    void update(float dt) {
        auto& p = Pathfinder::get();
        if (!p.active() || p.inDriver() || !isThePlayLayer(this))
            return GJBaseGameLayer::update(dt);

        auto pl = PlayLayer::get();
        auto frameStart = std::chrono::steady_clock::now();
        // run as many 240 TPS ticks as fit in this frame's time budget
        while (p.beginTick(pl, frameStart)) {
            p.setInDriver(true);
            GJBaseGameLayer::update(Pathfinder::tickDt());
            p.setInDriver(false);
            p.afterUpdate(pl);
        }
        if (p.active()) p.updateLabel(pl);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        auto& p = Pathfinder::get();
        if (p.active() && p.inDriver() && isThePlayLayer(this))
            p.afterStep(PlayLayer::get());
        else if (p.playing() && isThePlayLayer(this))
            p.playbackStep(PlayLayer::get());
    }

    void handleButton(bool down, int button, bool isPlayer1) {
        // your own clicks would throw the search or the playback off
        if (Pathfinder::get().ignoreInput() && isThePlayLayer(this)) return;
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }
};

class $modify(PFPlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        auto& p = Pathfinder::get();
        if (p.playing()) {
            // like a start position: nothing about this run gets saved
            bool test = m_isTestMode;
            m_isTestMode = true;
            PlayLayer::destroyPlayer(player, object);
            m_isTestMode = test;
            return;
        }
        if (!p.active() || object == m_anticheatSpike || (player != m_player1 && player != m_player2))
            return PlayLayer::destroyPlayer(player, object);
        // while searching a death only marks the run as failed; it gets rewound
        p.onPlayerDestroyed();
    }

    void levelComplete() {
        auto& p = Pathfinder::get();
        if (p.blockLevelComplete()) return;
        // the end screen shows, but a played back path never counts as a completion;
        // stays in test mode until the level restarts, the end screen saves too
        if (p.playing()) m_isTestMode = m_fields->m_forcedTest = true;
        PlayLayer::levelComplete();
    }

    struct Fields {
        bool m_forcedTest = false;
    };

    void resetLevel() {
        if (m_fields->m_forcedTest) m_isTestMode = m_fields->m_forcedTest = false;
        PlayLayer::resetLevel();
        auto& p = Pathfinder::get();
        p.playbackReset(this);
        if (!p.active()) p.clearCompleteBlock();
    }

    void onQuit() {
        auto& p = Pathfinder::get();
        if (p.active()) p.stop(nullptr);
        p.stopPlayback(nullptr);
        p.clearCompleteBlock();
        PlayLayer::onQuit();
    }
};

class $modify(PFPlayer, PlayerObject) {
    // auto-checkpoints would move the start of the search
    void tryPlaceCheckpoint() {
        auto& p = Pathfinder::get();
        if (p.active() || p.playing()) return;
        PlayerObject::tryPlaceCheckpoint();
    }
};

class $modify(PFStats, GameStatsManager) {
    void incrementStat(char const* key, int amount) {
        // 1 = jumps, 2 = attempts: don't count the search's
        auto& p = Pathfinder::get();
        if ((p.active() || p.playing()) && key && (std::string_view(key) == "1" || std::string_view(key) == "2")) return;
        GameStatsManager::incrementStat(key, amount);
    }
};

class $modify(PFPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        bool running = Pathfinder::get().active();
        auto spr = ButtonSprite::create(running ? "Stop Pathfinder" : "Pathfind", "goldFont.fnt", "GJ_button_01.png", 0.7f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(PFPauseLayer::onPathfinder));

        auto menu = CCMenu::create();
        menu->addChild(btn);
        menu->setPosition({spr->getScaledContentSize().width / 2.f + 10.f, 24.f});

        bool playing = Pathfinder::get().playing();
        if (playing || (!running && Pathfinder::get().hasPath(PlayLayer::get()))) {
            auto playSpr = ButtonSprite::create(playing ? "Stop playback" : "Play path", "goldFont.fnt", "GJ_button_02.png", 0.7f);
            auto play = CCMenuItemSpriteExtra::create(playSpr, this, menu_selector(PFPauseLayer::onPlayPath));
            play->setPosition({(playSpr->getScaledContentSize().width - spr->getScaledContentSize().width) / 2.f, 32.f});
            menu->addChild(play);
        }
        menu->setID("pathfinder-menu"_spr);
        this->addChild(menu, 10);
    }

    void onPlayPath(CCObject*) {
        auto pl = PlayLayer::get();
        if (!pl) return;
        auto& p = Pathfinder::get();
        bool playing = p.playing();
        this->onResume(nullptr);
        if (playing) p.stopPlayback(pl);
        else p.startPlayback(pl);
    }

    void onPathfinder(CCObject*) {
        auto pl = PlayLayer::get();
        if (!pl) return;
        Pathfinder::get().toggle(pl);
        this->onResume(nullptr);
    }
};

$execute {
    geode::listenForKeybindSettingPresses("toggle_pathfinder", [](Keybind const&, bool down, bool repeat, double) {
        if (!down || repeat) return;
        if (auto pl = PlayLayer::get()) Pathfinder::get().toggle(pl);
    });
}
