#include "pathfinder.hpp"

#include <algorithm>
#include <cmath>

using namespace geode::prelude;

namespace pf {

static constexpr int kSpineEvery = 24; // ticks between snapshots along the best try
static constexpr int kMaxTicks = 240 * 60 * 30; // 30 minutes of level time

Pathfinder& Pathfinder::get() {
    static Pathfinder inst;
    return inst;
}

int Pathfinder::tick(PlayLayer* pl) const {
    return static_cast<int>(pl->m_gameState.m_currentProgress);
}

void Pathfinder::readSettings() {
    auto mod = Mod::get();
    m_window = static_cast<int>(mod->getSettingValue<int64_t>("search_window"));
    m_step = static_cast<int>(mod->getSettingValue<int64_t>("search_step"));
    m_snapEvery = static_cast<int>(mod->getSettingValue<int64_t>("snapshot_interval"));
    m_maxSnaps = static_cast<int>(mod->getSettingValue<int64_t>("max_snapshots"));
    m_budgetMs = static_cast<int>(mod->getSettingValue<int64_t>("frame_budget_ms_v3"));
    m_maxRepairs = static_cast<int>(mod->getSettingValue<int64_t>("max_repairs"));
    m_seed = static_cast<int>(mod->getSettingValue<int64_t>("seed"));
    auto accuracy = mod->getSettingValue<std::string>("accuracy");
    m_exact = accuracy == "Exact";
    m_auto = accuracy == "Auto";
    m_resume = mod->getSettingValue<bool>("resume");
    m_dedupe = mod->getSettingValue<bool>("dedupe_deaths");
    m_strategy = mod->getSettingValue<std::string>("strategy") == "Exhaustive"
        ? Strategy::Exhaustive : Strategy::Lookahead;
    m_laTicks = std::max(60, static_cast<int>(mod->getSettingValue<int64_t>("lookahead_ticks_v3")));
    m_laTries = std::max(1, static_cast<int>(mod->getSettingValue<int64_t>("lookahead_tries_v3")));
    m_laClicks = std::max(1, static_cast<int>(mod->getSettingValue<int64_t>("lookahead_clicks_v3")));
    m_window = std::max(m_window, 2);
    m_step = std::max(m_step, 1);
    m_snapEvery = std::max(m_snapEvery, 1);
    m_maxSnaps = std::max(m_maxSnaps, 16);
    m_budgetMs = std::clamp(m_budgetMs, 1, 200);
}

void Pathfinder::toggle(PlayLayer* pl) {
    if (active()) {
        bool saved = !m_progressKey.empty() && m_strategy == Strategy::Lookahead && m_farthest >= 240;
        auto text = fmt::format("Stopped at {:.1f}%{}", m_bestPercent, saved ? ", progress saved" : "");
        stop(pl, "Stopped.");
        Notification::create(text.c_str(), NotificationIcon::Info)->show();
    } else {
        start(pl);
    }
}

void Pathfinder::start(PlayLayer* pl) {
    if (!pl || active()) return;
    if (m_playing) stopPlayback(pl);

    if (pl->m_isPlatformer) {
        FLAlertLayer::create("Pathfinder", "Platformer levels aren't supported yet (classic mode only).", "OK")->show();
        return;
    }
    if (pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode) {
        Notification::create("2-player level: only player 1's button is searched", NotificationIcon::Warning)->show();
    }
    readSettings();
    m_toggles.clear();
    m_stack.clear();
    m_snaps.clear();
    m_deathSigs.clear();
    m_attempts = 0;
    m_bestTick = 0;
    m_bestPercent = 0.f;
    m_repairs = 0;
    m_lastTick = 0;
    m_stuckLoops = 0;
    m_runKind = RunKind::Root;
    m_bottomDepth = 0;
    m_baseBudget = static_cast<uint64_t>(Mod::get()->getSettingValue<int64_t>("branch_budget"));
    m_budget = m_baseBudget;
    m_budgetPopped = false;
    m_rounds = 1;
    m_lastLogAttempts = 0;
    m_startTime = std::chrono::steady_clock::now();

    m_phase = Phase::Search;
    m_pending = Pending::None;
    m_stopAtTick = -1;
    m_rng.seed(static_cast<uint32_t>(m_seed));
    m_anchor = 0;
    m_try = 0;
    m_stepBest = 0;
    m_stepBestSuffix.clear();
    m_farthest = 0;
    m_backoff = 1;
    m_backoffCap = 1000;
    m_elites.clear();
    m_carry.clear();
    m_spine.clear();
    m_spineEnd = 0;
    m_spineFrom = -1;
    m_farToggles.clear();
    m_wall = 0;
    m_failedSteps = 0;
    m_commitFails = 0;
    m_exactUntil = -1;
    m_lastAudit = 0;
    m_flying = false;
    m_lastSave = m_startTime;
    m_fromCheckpoint = hasCheckpoint(pl);
    saveStats(pl);
    fullReset(pl);
    m_base = m_fromCheckpoint ? tick(pl) : 0;
    m_anchor = m_stepBest = m_farthest = m_bestTick = m_base;
    if (m_strategy == Strategy::Lookahead) {
        if (loadProgress(pl)) laMoveAnchor(pl, m_farthest);
        else laBeginTry();
    }

    auto label = CCLabelBMFont::create("Pathfinder", "bigFont.fnt");
    label->setScale(0.3f);
    label->setAnchorPoint({0.f, 1.f});
    label->setAlignment(kCCTextAlignmentLeft);
    label->setPosition({6.f, CCDirector::get()->getWinSize().height - 6.f});
    label->setOpacity(220);
    pl->addChild(label, 10000);
    m_label = label;
    updateLabel(pl);

    log::info("search started: window {} step {} snapshots every {} ({}), exact {}",
        m_window, m_step, m_snapEvery, m_maxSnaps, m_exact);
}

void Pathfinder::stop(PlayLayer* pl, std::string const& reason) {
    if (!active()) return;
    if (m_bestPercent < 100.f) saveProgress();
    m_phase = Phase::Idle;
    m_pending = Pending::None;
    m_snaps.clear();
    m_spine.clear();
    m_stack.clear();
    m_deathSigs.clear();
    removeLabel();
    // the end animation may already be running; don't let it complete the level
    m_blockComplete = true;
    if (pl) {
        pl->m_player1->releaseAllButtons();
        pl->m_player2->releaseAllButtons();
        resetRun(pl);
    }
    restoreStats();
    if (!reason.empty()) log::info("stopped: {}", reason);
}

void Pathfinder::startPlayback(PlayLayer* pl) {
    if (!pl || active() || pl->m_isPlatformer) return;
    readSettings();
    if (hasCheckpoint(pl)) {
        resetRun(pl);
        if (m_cpLevel == pl->m_level && m_cpTick == tick(pl)) {
            m_toggles = m_cpToggles;
            m_seed = m_cpSeed;
        } else {
            // only a path for the whole level: that has to start at 0%
            if (!loadPath(pl)) {
                Notification::create("That path starts at a different checkpoint", NotificationIcon::Warning)->show();
                return;
            }
            pl->togglePracticeMode(false);
        }
    } else if (!loadPath(pl)) {
        return;
    }
    m_playing = true;
    resetRun(pl); // playbackReset runs from the resetLevel hook
}

void Pathfinder::stopPlayback(PlayLayer* pl) {
    if (!m_playing) return;
    m_playing = false;
    if (pl) {
        pl->m_player1->releaseAllButtons();
        resetRun(pl);
    }
}

void Pathfinder::playbackReset(PlayLayer* pl) {
    if (!m_playing) return;
    pl->m_player1->releaseAllButtons();
    GameToolbox::fast_srand(static_cast<uint64_t>(m_seed));
    m_held = false;
    m_nextToggle = 0;
}

void Pathfinder::playbackStep(PlayLayer* pl) {
    if (m_playing) applyInputsAt(pl, tick(pl));
}

// checkpoints in practice mode; everything then starts from the last one instead of 0%
bool Pathfinder::hasCheckpoint(PlayLayer* pl) const {
    return pl->m_isPracticeMode && pl->m_checkpointArray && pl->m_checkpointArray->count() > 0;
}

void Pathfinder::resetRun(PlayLayer* pl) {
    // resetLevelFromStart would throw the checkpoints away
    if (pl->m_isPracticeMode) pl->resetLevel();
    else pl->resetLevelFromStart();
}

void Pathfinder::fullReset(PlayLayer* pl) {
    resetRun(pl);
    pl->m_player1->releaseAllButtons(); // the checkpoint may have been placed mid-hold
    GameToolbox::fast_srand(static_cast<uint64_t>(m_seed));
    m_held = false;
    m_nextToggle = 0;
    m_died = false;
    m_lastTick = tick(pl);
    FMODAudioEngine::sharedEngine()->stopAllMusic(false);
}

void Pathfinder::takeSnapshot(PlayLayer* pl, int t) {
    Snapshot s = makeSnapshot(pl, t);
    if (!s.checkpoint) return;
    m_snaps[t] = std::move(s);
    thinSnapshots();
}

Snapshot Pathfinder::makeSnapshot(PlayLayer* pl, int t) {
    Snapshot s;
    s.tick = t;
    s.checkpoint = pl->createCheckpoint();
    if (!s.checkpoint) return s;
    s.p1.save(pl->m_player1);
    s.p2.save(pl->m_player2);
    s.seed = GameToolbox::getfast_srand();
    s.extraDelta = pl->m_extraDelta;
    s.currentStep = pl->m_currentStep;
    return s;
}

void Pathfinder::thinSnapshots() {
    if (static_cast<int>(m_snaps.size()) <= m_maxSnaps) return;
    // keep everything near the frontier, keep sparse ones further back
    int frontier = m_snaps.rbegin()->first;
    int keepRecent = frontier - 4 * m_window;
    for (auto it = m_snaps.begin(); it != m_snaps.end() && static_cast<int>(m_snaps.size()) > m_maxSnaps * 3 / 4;) {
        if (it->first != 0 && it->first < keepRecent && it->first % 240 != 0) it = m_snaps.erase(it);
        else ++it;
    }
    // still too many (very long level): drop the oldest sparse ones
    for (auto it = m_snaps.begin(); it != m_snaps.end() && static_cast<int>(m_snaps.size()) > m_maxSnaps;) {
        if (it->first != 0 && it->first < keepRecent) it = m_snaps.erase(it);
        else ++it;
    }
}

void Pathfinder::applyInputsAt(PlayLayer* pl, int t) {
    while (m_nextToggle < m_toggles.size() && m_toggles[m_nextToggle] <= t) {
        if (m_toggles[m_nextToggle] == t) {
            m_held = !m_held;
            m_injecting = true;
            pl->handleButton(m_held, 1, true);
            m_injecting = false;
        }
        ++m_nextToggle;
    }
}

void Pathfinder::restoreTo(PlayLayer* pl, int t) {
    // a snapshot at tick k already has the inputs of tick k in it, so new inputs at t
    // need one from before t; later ones were made on the old path
    m_snaps.erase(m_snaps.lower_bound(t), m_snaps.end());

    if (m_spineFrom >= 0) {
        auto sp = m_spine.find(m_spineFrom);
        m_spineFrom = -1;
        if (sp != m_spine.end()) return loadSnapshot(pl, sp->second);
    }

    auto it = m_snaps.end();
    if (exactAt(t) || it == m_snaps.begin()) {
        m_snaps.clear();
        fullReset(pl);
        return;
    }
    --it;
    loadSnapshot(pl, it->second);
}

void Pathfinder::loadSnapshot(PlayLayer* pl, Snapshot const& s) {
    pl->loadFromCheckpoint(s.checkpoint);
    s.p1.load(pl->m_player1);
    s.p2.load(pl->m_player2);
    GameToolbox::fast_srand(s.seed);
    pl->m_gameState.m_currentProgress = static_cast<unsigned int>(s.tick);
    pl->m_extraDelta = s.extraDelta;
    pl->m_currentStep = s.currentStep;
    pl->m_queuedButtons.clear();
    FMODAudioEngine::sharedEngine()->stopAllMusic(false);

    size_t before = std::upper_bound(m_toggles.begin(), m_toggles.end(), s.tick) - m_toggles.begin();
    m_held = (before % 2) == 1;
    m_nextToggle = before;
    m_died = false;
    m_lastTick = s.tick;
}

// runs in the middle of a tick, where a replay bot presses its buttons
void Pathfinder::afterStep(PlayLayer* pl) {
    if (active() && m_pending == Pending::None && !m_died) applyInputsAt(pl, tick(pl));
}

bool Pathfinder::beginTick(PlayLayer* pl, std::chrono::steady_clock::time_point frameStart) {
    while (active()) {
        auto elapsed = std::chrono::steady_clock::now() - frameStart;
        if (elapsed >= std::chrono::milliseconds(m_budgetMs)) return false;

        Pending p = m_pending;
        m_pending = Pending::None;
        switch (p) {
            case Pending::None: return true;
            case Pending::Died: onDeath(pl, m_restoreTick); break;
            case Pending::Won: onWin(pl, m_restoreTick); break;
            case Pending::Restore: restoreTo(pl, m_restoreTick); break;
            case Pending::Reached: laOnReached(pl, m_restoreTick); break;
        }
    }
    return false;
}

void Pathfinder::afterUpdate(PlayLayer* pl) {
    if (!active() || m_pending != Pending::None) return;
    int t = tick(pl);
    if (m_died) {
        m_pending = Pending::Died;
        m_restoreTick = t;
        return;
    }
    if (pl->m_levelEndAnimationStarted) {
        m_pending = Pending::Won;
        m_restoreTick = t;
        return;
    }
    if (t == m_lastTick) {
        if (++m_stuckLoops > 2000) stop(pl, "simulation stalled");
    } else {
        m_stuckLoops = 0;
    }
    m_lastTick = t;
    if (t > kMaxTicks) return stop(pl, "level too long");

    // Snapshots are only taken here, between two ticks, because that's also where they are
    // loaded. Taking them mid-tick would lose the rest of that tick on every rewind.
    bool search = m_phase == Phase::Search;
    bool reached = m_stopAtTick >= 0 && t >= m_stopAtTick;
    bool snap;
    if (m_strategy == Strategy::Exhaustive || !search) {
        snap = !m_exact && t % m_snapEvery == 0;
    } else {
        // a commit run ends on a snapshot, and leaves a few more so rolling back stays cheap
        snap = m_laRun == LaRun::Commit && !exactAt(t + 1) &&
            (reached || (t % 40 == 0 && t > m_stopAtTick - 1600));
        if (m_laRun == LaRun::Spine && t > m_anchor && t % kSpineEvery == 0)
            if (auto s = makeSnapshot(pl, t); s.checkpoint) m_spine[t] = std::move(s);
    }
    if (snap && !m_snaps.contains(t)) takeSnapshot(pl, t);
    if (reached) {
        m_pending = Pending::Reached;
        m_restoreTick = t;
    }
}

uint64_t Pathfinder::deathSignature(PlayLayer* pl, int d) const {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](int64_t v) {
        h ^= static_cast<uint64_t>(v) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    };
    auto player = [&](PlayerObject* p) {
        mix(std::llround(p->m_positionX * 100.0));
        mix(std::llround(p->m_positionY * 100.0));
        mix(std::llround(p->m_yVelocity * 1000.0));
        int modes = p->m_isShip | p->m_isBird << 1 | p->m_isBall << 2 | p->m_isDart << 3 |
            p->m_isRobot << 4 | p->m_isSpider << 5 | p->m_isSwing << 6 | p->m_isUpsideDown << 7 |
            p->m_isOnGround << 8;
        mix(modes);
    };
    mix(d);
    mix(m_held);
    player(pl->m_player1);
    if (pl->m_gameState.m_isDualMode) player(pl->m_player2);
    return h;
}

float Pathfinder::percentOf(PlayLayer* pl) const {
    if (pl->m_levelLength <= 0.f) return 0.f;
    return std::clamp(pl->m_player1->getPositionX() / pl->m_levelLength * 100.f, 0.f, 100.f);
}

void Pathfinder::pushFrame(int d) {
    if (m_stack.empty()) m_bottomDepth = m_toggles.size();
    Frame f;
    f.depth = m_toggles.size();
    f.base = m_toggles.empty() ? m_base : m_toggles.back();
    f.death = d;
    f.nextT = d - 1;
    f.low = std::max({f.base + 1, d - m_window, 1});
    f.budget = m_budget;
    m_stack.push_back(std::move(f));
}

void Pathfinder::runToggle(size_t depth, int t, RunKind kind) {
    m_toggles.resize(depth);
    m_toggles.push_back(t);
    m_runToggle = t;
    m_runKind = kind;
    m_restoreTick = t;
    m_pending = Pending::Restore;
}

void Pathfinder::onDeath(PlayLayer* pl, int d) {
    ++m_attempts;
    for (auto& f : m_stack) ++f.spent;

    if (d > m_bestTick) {
        m_bestTick = d;
        m_bestPercent = std::max(m_bestPercent, percentOf(pl));
        // progress: every open branch gets a fresh allowance
        for (auto& f : m_stack) { f.spent = 0; f.budget = m_budget; }
    }

    if (m_attempts - m_lastLogAttempts >= 1000) {
        m_lastLogAttempts = m_attempts;
        auto secs = std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - m_startTime).count());
        log::info("{} tries ({}/s), best {:.2f}% (tick {}), depth {}, round {}, budget {}",
            m_attempts, m_attempts / secs, m_bestPercent, m_bestTick, m_stack.size(), m_rounds, m_budget);
    }

    if (m_strategy == Strategy::Lookahead) {
        m_flying = pl->m_player1->m_isShip || pl->m_player1->m_isBird ||
            pl->m_player1->m_isDart || pl->m_player1->m_isSwing;
        if (m_phase == Phase::Search) {
            if (m_laRun == LaRun::Commit) return laCommitDied(pl, d);
            return laEndTry(pl, d);
        }
        // drifted on the clean replay: keep what worked and plan again from a bit before
        ++m_repairs;
        log::info("verify died at tick {}, repair {}", d, m_repairs);
        m_phase = Phase::Search;
        m_bestPercent = percentOf(pl);
        if (m_repairs > m_maxRepairs) m_exact = true; // slow, but can't drift
        return laCommitDied(pl, d);
    }

    if (m_phase == Phase::Verify) {
        // the path drifted when replayed from the start; search again from where it died,
        // using the snapshots the clean run just made
        if (++m_repairs > m_maxRepairs) {
            stop(pl);
            FLAlertLayer::create("Pathfinder",
                fmt::format("The found path didn't survive a clean replay after {} repairs. "
                    "Set <cy>Accuracy</c> to Exact in the mod settings.", m_maxRepairs), "OK")->show();
            return;
        }
        log::info("verify died at tick {}, repair {}", d, m_repairs);
        m_phase = Phase::Search;
        m_toggles.erase(std::lower_bound(m_toggles.begin(), m_toggles.end(), d), m_toggles.end());
        m_stack.clear();
        m_deathSigs.insert(deathSignature(pl, d));
        pushFrame(d);
    } else {
        uint64_t sig = deathSignature(pl, d);
        bool seen = !m_deathSigs.insert(sig).second;

        switch (m_runKind) {
            case RunKind::Root:
                pushFrame(d);
                break;
            case RunKind::Scan: {
                // the same death as a run already seen: this toggle changed nothing
                if (m_dedupe && seen) break;
                Frame& f = m_stack.back();
                if (d > f.death) pushFrame(d); // got further than the parent: dive now
                else f.deferred.push_back({m_runToggle, d});
                break;
            }
            case RunKind::Expand:
                pushFrame(d);
                break;
        }
    }

    if (!advance()) {
        stop(pl);
        FLAlertLayer::create("Pathfinder",
            fmt::format("No path found (best {:.1f}%). Try a bigger <cy>Search window</c> in the mod settings.",
                m_bestPercent), "OK")->show();
    }
}

bool Pathfinder::advance() {
    while (true) {
        if (m_stack.empty()) {
            m_toggles.resize(std::min(m_toggles.size(), m_bottomDepth));
            if (m_toggles.empty()) {
                if (!m_budgetPopped) return false; // really exhausted
                // every branch ran out of budget: start over with a bigger one
                m_budgetPopped = false;
                m_budget *= 4;
                ++m_rounds;
                m_deathSigs.clear();
                log::info("round {}: budget {} tries per branch", m_rounds, m_budget);
                m_runKind = RunKind::Root;
                m_restoreTick = 0;
                m_pending = Pending::Restore;
                return true;
            }
            // after a repair the stack only covers the newest segment; to go further back,
            // reopen the decision that placed the last toggle
            int last = m_toggles.back();
            m_toggles.pop_back();
            pushFrame(last + 1);
            m_stack.back().nextT = last - 1;
            continue;
        }

        Frame& f = m_stack.back();
        if (f.spent > f.budget) {
            // stuck in this branch: give it up, and give the parent more room
            uint64_t spent = f.spent;
            m_stack.pop_back();
            m_budgetPopped = true;
            if (!m_stack.empty()) {
                auto& parent = m_stack.back();
                parent.budget = std::max(parent.budget, spent + f.budget * 2);
            }
            continue;
        }

        if (f.scanning) {
            if (f.nextT >= f.low) {
                int t = f.nextT;
                f.nextT -= m_step;
                runToggle(f.depth, t, RunKind::Scan);
                return true;
            }
            if (!f.widened && f.low > f.base + 1) {
                f.widened = true;
                f.nextT = f.low - 1;
                f.low = std::max(f.base + 1, f.low - 3 * m_window);
                continue;
            }
            f.scanning = false;
            // expand the toggles that got furthest first
            std::stable_sort(f.deferred.begin(), f.deferred.end(),
                [](Candidate const& a, Candidate const& b) { return a.death > b.death; });
        }

        if (f.expandIdx < f.deferred.size()) {
            auto c = f.deferred[f.expandIdx++];
            runToggle(f.depth, c.t, RunKind::Expand);
            return true;
        }
        m_stack.pop_back();
    }
}


// ---------------------------------------------------------------------------
// Lookahead. From the committed point, try sets of button flips and keep the
// ones that survive longest. Most tries change the end of a good earlier try,
// close to where it died; the rest are fresh random rhythms. Commit the first
// third of the best and go again, starting from what's left of it. If a step
// gets no further than the last one, roll back a growing distance.

// append a random rhythm from `from` to the end of the lookahead
void Pathfinder::laTail(std::vector<int>& out, int from, bool held) {
    int end = m_anchor + m_laTicks;
    int t = from;
    if (rnd(0, 99) < 60) {
        // plain random flips, on average m_laClicks per lookahead
        int gap = std::max(4, 2 * m_laTicks / std::max(1, m_laClicks));
        while ((t += rnd(1, gap)) < end) out.push_back(t);
        return;
    }
    while (t < end) {
        // the style changes every so often within one try
        int until = t + rnd(60, 400);
        int roll = rnd(0, 99);
        int style = m_flying ? (roll < 55 ? 0 : roll < 75 ? 1 : roll < 90 ? 2 : 3)
                             : (roll < 12 ? 0 : roll < 55 ? 1 : roll < 80 ? 2 : 3);
        while (t < until && t < end) {
            switch (style) {
                case 0: t += rnd(1, 16); break;                      // quick flutter
                case 1: t += held ? rnd(1, 10) : rnd(6, 90); break;  // taps
                case 2: t += rnd(8, 60); break;                      // medium holds
                default: t += rnd(10, std::max(20, 5 * m_laTicks / std::max(1, m_laClicks))); break;
            }
            if (t >= end) return;
            out.push_back(t);
            held = !held;
        }
    }
}

void Pathfinder::laMutate(std::vector<int>& out) {
    int n = static_cast<int>(m_elites.size());
    Elite const& e = m_elites[std::min(rnd(0, n - 1), rnd(0, n - 1))];
    bool heldAtAnchor = m_toggles.size() % 2 == 1; // m_toggles is only the committed part here

    // how far before the death to change things: small distances are most likely
    int span = std::max(2, e.death - m_anchor);
    double r = static_cast<double>(m_rng()) / static_cast<double>(m_rng.max());
    int w = std::clamp(static_cast<int>(std::exp(r * std::log(static_cast<double>(span) + 1.0))) + 1, 2, span);
    int cut = std::max(m_anchor, e.death - w);

    int op = rnd(0, 3);
    if (op <= 1) {
        for (int t : e.suffix) if (t < cut) out.push_back(t);
        laTail(out, cut, heldAtAnchor != (out.size() % 2 == 1));
        return;
    }
    for (int t : e.suffix) if (t < e.death) out.push_back(t);
    if (op == 2) {
        // nudge the flips near the death
        for (int& t : out) if (t >= cut) t = std::max(m_anchor, t + rnd(-4, 4));
    } else {
        // add or remove one short press
        size_t first = std::lower_bound(out.begin(), out.end(), cut) - out.begin();
        if (first < out.size() && rnd(0, 1)) {
            out.erase(out.begin() + first + rnd(0, static_cast<int>(out.size() - first) - 1));
        } else {
            int t = rnd(cut, e.death - 1);
            out.push_back(t);
            if (rnd(0, 1)) out.push_back(t + rnd(1, 20));
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    laTail(out, std::max(e.death, out.empty() ? 0 : out.back()), heldAtAnchor != (out.size() % 2 == 1));
}

void Pathfinder::laBeginTry() {
    size_t committed = std::lower_bound(m_toggles.begin(), m_toggles.end(), m_anchor) - m_toggles.begin();
    m_toggles.resize(committed);
    std::vector<int> suffix;
    if (m_try == 0) suffix = m_carry; // what's left of the last best try
    else if (m_try == 1) {}           // no flips at all
    else if (!m_elites.empty() && rnd(0, 4) != 0) laMutate(suffix);
    else laTail(suffix, m_anchor, committed % 2 == 1);
    m_toggles.insert(m_toggles.end(), suffix.begin(), suffix.end());

    m_laRun = LaRun::Try;
    m_stopAtTick = m_anchor + m_laTicks;
    m_restoreTick = m_anchor;
    m_pending = Pending::Restore;

    // where it matches the best try, start from a snapshot along that instead of the anchor
    if (!m_spine.empty()) {
        auto [a, b] = std::mismatch(suffix.begin(), suffix.end(), m_spineSuffix.begin(), m_spineSuffix.end());
        int diff = std::min(a == suffix.end() ? kMaxTicks : *a, b == m_spineSuffix.end() ? kMaxTicks : *b);
        auto it = m_spine.lower_bound(diff);
        if (it != m_spine.begin()) m_spineFrom = std::prev(it)->first;
    }
}

// run the best try once more, taking snapshots along the way
void Pathfinder::laBeginSpine() {
    size_t committed = std::lower_bound(m_toggles.begin(), m_toggles.end(), m_anchor) - m_toggles.begin();
    m_toggles.resize(committed);
    m_toggles.insert(m_toggles.end(), m_stepBestSuffix.begin(), m_stepBestSuffix.end());
    m_spine.clear();
    m_spineSuffix = m_stepBestSuffix;
    m_spineEnd = m_stepBest;
    m_laRun = LaRun::Spine;
    m_stopAtTick = std::max(m_anchor + 1, m_stepBest - 1);
    m_restoreTick = m_anchor;
    m_pending = Pending::Restore;
}

void Pathfinder::laEndTry(PlayLayer* pl, int end) {
    if (m_laRun == LaRun::Spine) return laBeginTry();
    if (m_laRun == LaRun::Check) {
        // the same inputs from a clean start should die at the same place
        if (std::abs(end - m_stepBest) > 2) {
            m_exactUntil = std::max({m_farthest, m_stepBest, end}) + 480;
            m_snaps.clear();
            log::info("snapshots are off here ({} vs {}), exact until tick {}", m_stepBest, end, m_exactUntil);
        }
        m_wall = std::min(m_wall, std::max(end, m_checkTarget));
        laMoveAnchor(pl, m_checkTarget);
        dropCarry();
        return;
    }

    size_t committed = std::lower_bound(m_toggles.begin(), m_toggles.end(), m_anchor) - m_toggles.begin();
    std::vector<int> suffix(m_toggles.begin() + committed, m_toggles.end());
    if (end > m_stepBest) {
        m_stepBest = end;
        m_stepBestSuffix = suffix;
    }
    // keep a small pool of good tries that died in different places
    static constexpr size_t kElites = 12;
    auto same = std::find_if(m_elites.begin(), m_elites.end(), [&](Elite const& e) { return e.death == end; });
    if (same != m_elites.end()) {
        if (rnd(0, 1)) same->suffix = std::move(suffix);
    } else if (m_elites.size() < kElites || end > m_elites.back().death) {
        auto at = std::find_if(m_elites.begin(), m_elites.end(), [&](Elite const& e) { return e.death < end; });
        m_elites.insert(at, Elite{end, std::move(suffix)});
        if (m_elites.size() > kElites) m_elites.pop_back();
    }

    ++m_try;
    bool goodEnough = m_stepBest - m_anchor >= m_laTicks / 2 && m_backoff < 1000;
    if (goodEnough || m_try >= m_laTries) laFinishStep(pl);
    else if (!exactAt(m_anchor) && m_try > 2 && m_stepBest - m_anchor > 3 * kSpineEvery && m_stepBest > m_spineEnd)
        laBeginSpine();
    else laBeginTry();
}

void Pathfinder::laFinishStep(PlayLayer* pl) {
    size_t committed = std::lower_bound(m_toggles.begin(), m_toggles.end(), m_anchor) - m_toggles.begin();
    m_toggles.resize(committed);
    m_toggles.insert(m_toggles.end(), m_stepBestSuffix.begin(), m_stepBestSuffix.end());

    static constexpr int kMinProgress = 12; // ticks; less than this counts as stuck
    if (m_stepBest - m_anchor >= kMinProgress) {
        if (m_stepBest > m_wall) {
            m_wall = m_stepBest;
            m_failedSteps = 0;
        }
        int commit = m_anchor + std::max(1, (m_stepBest - m_anchor) / 3);
        // every so often replay the whole path from the start, so rewind errors can't pile up
        if (!m_exact && commit - m_lastAudit > 1200) {
            m_lastAudit = commit;
            m_snaps.clear();
        }
        return laMoveAnchor(pl, commit);
    }
    laRollback(pl);
}

void Pathfinder::laRollback(PlayLayer* pl) {
    ++m_failedSteps;
    int target = std::max({m_anchor - m_backoff, m_farthest - m_backoffCap, m_base});
    m_backoff += m_backoff > 100 ? 55 : 8;
    if (m_backoff > m_backoffCap + 1000) {
        m_backoffCap += 1000;
        m_backoff = 1;
        if (m_backoffCap > 10000) {
            // nothing works from anywhere nearby: start over
            m_backoffCap = 1000;
            m_farthest = m_base;
            m_wall = 0;
            m_lastAudit = 0;
            m_exactUntil = -1;
            m_toggles.clear();
            target = m_base;
            ++m_rounds;
            log::info("round {}: restarting from the beginning", m_rounds);
        }
    }
    if (m_auto && !exactAt(m_anchor) && m_stepBest > m_anchor && m_stepBest < m_anchor + m_laTicks &&
        m_failedSteps % 4 == 2) {
        // stuck: make sure the snapshots aren't the reason
        m_checkTarget = target;
        m_laRun = LaRun::Check;
        m_stopAtTick = m_stepBest + 60;
        m_snaps.clear();
        m_restoreTick = 0;
        m_pending = Pending::Restore;
        return;
    }
    laMoveAnchor(pl, target);
    dropCarry(); // what came after led to a dead end
}

// a path that should have survived didn't: the snapshots had drifted
void Pathfinder::laCommitDied(PlayLayer* pl, int d) {
    ++m_commitFails;
    m_snaps.clear();
    if (m_auto) m_exactUntil = std::max(m_exactUntil, d + 240);
    int target = std::max(m_base, d - 60 * m_commitFails);
    log::info("committed path died at tick {}, going back to {}", d, target);
    m_farthest = std::min(m_farthest, target);
    m_lastAudit = std::min(m_lastAudit, target);
    m_wall = target;
    m_failedSteps = 0;
    m_backoff = 1;
    m_backoffCap = 1000;
    laMoveAnchor(pl, target);
}

// forget the rest of the last best try (the next step may already have been set up with it)
void Pathfinder::dropCarry() {
    m_carry.clear();
    if (m_laRun == LaRun::Try)
        m_toggles.erase(std::lower_bound(m_toggles.begin(), m_toggles.end(), m_anchor), m_toggles.end());
}

void Pathfinder::laMoveAnchor(PlayLayer* pl, int target) {
    if (target < m_base + 2) target = m_base;
    // toggles from target on aren't committed, but the next step starts by trying them
    auto from = std::lower_bound(m_toggles.begin(), m_toggles.end(), target);
    m_carry.assign(from, m_toggles.end());
    m_toggles.erase(from, m_toggles.end());
    m_elites.clear();
    m_stepBestSuffix.clear();
    m_spine.clear();
    m_spineEnd = 0;
    m_spineFrom = -1;
    if (target == m_base || (!exactAt(target) && m_snaps.contains(target - 1))) {
        m_snaps.erase(m_snaps.lower_bound(target), m_snaps.end());
        m_anchor = target;
        m_try = 0;
        m_stepBest = m_anchor;
        return laBeginTry();
    }
    // replay the committed toggles up to target, snapshot right before it
    m_laRun = LaRun::Commit;
    m_stopAtTick = target - 1;
    m_restoreTick = target;
    m_pending = Pending::Restore;
}

void Pathfinder::laOnReached(PlayLayer* pl, int t) {
    if (m_laRun == LaRun::Spine) return laBeginTry();
    if (m_laRun != LaRun::Commit) {
        // survived the whole lookahead
        ++m_attempts;
        if (t > m_bestTick) {
            m_bestTick = t;
            m_bestPercent = std::max(m_bestPercent, percentOf(pl));
        }
        return laEndTry(pl, t);
    }
    m_anchor = t + 1;
    if (m_anchor > m_farthest) {
        m_farthest = m_anchor;
        m_farToggles = m_toggles;
        m_commitFails = 0;
        m_backoff = 1;
        m_backoffCap = 1000;
        auto now = std::chrono::steady_clock::now();
        if (now - m_lastSave > std::chrono::seconds(30)) {
            m_lastSave = now;
            saveProgress();
        }
    }
    m_try = 0;
    m_stepBest = m_anchor;
    laBeginTry();
}

void Pathfinder::onWin(PlayLayer* pl, int t) {
    ++m_attempts;
    m_bestTick = std::max(m_bestTick, t);
    m_bestPercent = 100.f;

    if (m_phase == Phase::Search && !m_exact) {
        log::info("path found at tick {} ({} toggles), verifying", t, m_toggles.size());
        m_phase = Phase::Verify;
        m_stack.clear();
        m_snaps.clear(); // search snapshots came from rewound runs
        m_runKind = RunKind::Root;
        m_stopAtTick = -1;
        fullReset(pl);
        return;
    }

    clearProgress();
    exportReplay(pl, t);
}

void Pathfinder::updateLabel(PlayLayer* pl) {
    if (!m_label) return;
    char const* what = m_phase == Phase::Verify ? "verifying" : "searching";
    auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - m_startTime).count();
    if (m_strategy == Strategy::Lookahead && m_phase == Phase::Search) {
        m_label->setString(fmt::format(
            "Pathfinder: {} for {}:{:02}\nbest {:.2f}%  now {:.2f}%\ntries {} ({}/s)  step {}/{}  back {}{}",
            m_failedSteps > 3 ? "stuck, going back" : "searching", secs / 60, secs % 60, m_bestPercent, percentOf(pl), m_attempts, m_attempts / std::max<int64_t>(1, secs),
            m_try, m_laTries, m_backoff, exactAt(m_anchor) ? "  exact" : "").c_str());
        return;
    }
    m_label->setString(fmt::format(
        "Pathfinder: {} ({}s, round {})\nbest {:.2f}%  now {:.2f}%\ntries {} ({}/s)  depth {}  inputs {}  snaps {}",
        what, secs, m_rounds, m_bestPercent, percentOf(pl), m_attempts, m_attempts / std::max<int64_t>(1, secs), m_stack.size(), m_toggles.size(), m_snaps.size()).c_str());
}

void Pathfinder::removeLabel() {
    if (m_label) m_label->removeFromParent();
    m_label = nullptr;
}

} // namespace pf
