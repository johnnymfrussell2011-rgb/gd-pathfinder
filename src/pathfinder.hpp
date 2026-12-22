#pragma once
#include <Geode/Geode.hpp>
#include <map>
#include <unordered_set>
#include <vector>
#include <chrono>
#include <random>
#include "state.hpp"

namespace pf {

enum class Phase {
    Idle,
    Search, // depth-first search over input toggles, rewinding with snapshots
    Verify, // replay the found path from a clean start, no rewinds
};

// What the update loop has to do before it can simulate the next tick.
enum class Pending {
    None,
    Restore, // rewind to m_restoreTick (snapshot or full reset)
    Died,
    Won,
    Reached, // the run hit m_stopAtTick alive
};

enum class Strategy {
    Lookahead,  // random lookahead: try random click sets ahead, keep the best, commit a third
    Exhaustive, // depth-first over single click timings
};

class Pathfinder {
public:
    static Pathfinder& get();

    bool active() const { return m_phase != Phase::Idle; }
    Phase phase() const { return m_phase; }

    void start(PlayLayer* pl);
    void stop(PlayLayer* pl, std::string const& reason = "");
    void toggle(PlayLayer* pl);

    // Called from the hooks.
    // GJBaseGameLayer::update runs: while (beginTick()) { original update(1/240); afterUpdate(); }
    bool beginTick(PlayLayer* pl, std::chrono::steady_clock::time_point frameStart);
    void afterUpdate(PlayLayer* pl);
    void afterStep(PlayLayer* pl);                    // GJBaseGameLayer::processCommands
    void onPlayerDestroyed() { m_died = true; }       // PlayLayer::destroyPlayer
    void updateLabel(PlayLayer* pl);

    // Playback of the last path found on this level, at normal speed. Never counts as a completion.
    bool playing() const { return m_playing; }
    bool hasPath(PlayLayer* pl);
    void startPlayback(PlayLayer* pl);
    void stopPlayback(PlayLayer* pl);
    void playbackReset(PlayLayer* pl);  // after PlayLayer::resetLevel
    void playbackStep(PlayLayer* pl);   // after each physics step
    bool ignoreInput() const { return (active() || m_playing) && !m_injecting; }

    void setInDriver(bool v) { m_inDriver = v; }
    bool inDriver() const { return m_inDriver; }
    bool blockLevelComplete() const { return active() || m_blockComplete; }
    void clearCompleteBlock() { m_blockComplete = false; }
    static constexpr float tickDt() { return 1.f / 240.f; }

private:
    struct Candidate {
        int t;     // toggle tick
        int death; // where that toggle's run died
    };

    struct Frame {
        size_t depth; // toggles[0..depth) is this node's path
        int base;     // tick of the node's last toggle (0 for the root)
        int death;    // tick the node's path dies at with no further toggles
        int nextT;    // next toggle tick to scan (counts down)
        int low;      // lowest toggle tick in the current window
        bool widened = false;
        bool scanning = true;            // still scanning the window
        std::vector<Candidate> deferred; // scanned, no progress yet; expanded best-first later
        size_t expandIdx = 0;
        uint64_t spent = 0;  // tries in this subtree since the last new best
        uint64_t budget = 0; // pop the frame once spent passes this
    };

    enum class RunKind { Root, Scan, Expand };

    // --- random lookahead ---
    enum class LaRun { Try, Commit, Check, Spine };
    Strategy m_strategy = Strategy::Lookahead;
    int m_laTicks = 1000;    // how far ahead each try plans
    int m_laTries = 300;     // tries per step
    int m_laClicks = 30;     // button flips per try
    std::mt19937 m_rng;
    LaRun m_laRun = LaRun::Try;
    int m_stopAtTick = -1;   // end the run alive at this tick (-1 = run until death)
    int m_anchor = 0;        // committed point; a snapshot exists here (or it's 0)
    int m_try = 0;
    int m_stepBest = 0;      // furthest tick reached by a try this step
    std::vector<int> m_stepBestSuffix;
    struct Elite { int death; std::vector<int> suffix; };
    std::vector<Elite> m_elites;  // best tries of this step, furthest first; new tries mutate them
    std::vector<int> m_carry;     // flips from the last best try, tried first in the next step
    std::map<int, Snapshot> m_spine;  // snapshots along the best try of this step
    std::vector<int> m_spineSuffix;
    int m_spineEnd = 0;
    int m_spineFrom = -1;         // spine snapshot the next run starts from (-1 = none)
    int m_wall = 0;               // furthest any try got; a step only counts if it beats this
    int m_failedSteps = 0;        // steps in a row that didn't
    int m_commitFails = 0;
    int m_checkTarget = 0;        // where to go after a snapshot check
    int m_exactUntil = -1;        // before this tick, replay from the start instead of using snapshots
    int m_lastAudit = 0;          // farthest point when the path was last replayed cleanly
    bool m_auto = true;
    bool m_flying = false;        // gamemode at the last death

    bool m_playing = false;
    bool m_injecting = false;     // the button press comes from the path, not the player

    // practice mode
    bool m_fromCheckpoint = false;
    int m_base = 0;               // tick the search starts at (0, or the last checkpoint's)
    geode::Ref<GJGameLevel> m_cpLevel; // the last path found from a checkpoint
    int m_cpTick = 0;
    int m_cpSeed = 1;
    std::vector<int> m_cpToggles;

    // resuming
    bool m_resume = true;
    std::vector<int> m_farToggles;
    std::string m_progressKey; // empty = don't save progress
    std::string m_pathKey;
    std::chrono::steady_clock::time_point m_lastSave;

    // stats put back when the search ends
    geode::Ref<GJGameLevel> m_statLevel;
    int m_statAttempts = 0, m_statJumps = 0, m_statClicks = 0;
    int m_farthest = 0;      // furthest committed point so far
    int m_backoff = 1;       // how far to roll back after a failed step
    int m_backoffCap = 1000; // never roll back further than m_farthest - this

    Phase m_phase = Phase::Idle;
    Pending m_pending = Pending::None;
    bool m_inDriver = false;
    bool m_died = false;
    bool m_blockComplete = false;
    RunKind m_runKind = RunKind::Root;
    int m_runToggle = 0;       // toggle tick tried by the current Scan run
    size_t m_bottomDepth = 0;  // depth of the bottom frame on the stack
    uint64_t m_budget = 300;   // current per-branch stall budget
    uint64_t m_baseBudget = 300;
    bool m_budgetPopped = false; // a frame was abandoned this round
    int m_rounds = 1;
    uint64_t m_lastLogAttempts = 0;

    // settings (read at start)
    int m_window = 60;
    int m_step = 1;
    int m_snapEvery = 4;
    int m_maxSnaps = 400;
    int m_budgetMs = 14;
    int m_maxRepairs = 20;
    int m_seed = 1;
    bool m_exact = false;
    bool m_dedupe = true;

    // current path: ascending ticks at which the jump button flips
    std::vector<int> m_toggles;
    size_t m_nextToggle = 0;
    bool m_held = false;

    std::vector<Frame> m_stack;
    std::map<int, Snapshot> m_snaps;
    std::unordered_set<uint64_t> m_deathSigs;
    int m_restoreTick = 0;

    // stats
    uint64_t m_attempts = 0;
    int m_bestTick = 0;
    float m_bestPercent = 0.f;
    int m_repairs = 0;
    int m_lastTick = 0;
    int m_stuckLoops = 0;
    std::chrono::steady_clock::time_point m_startTime;

    geode::Ref<cocos2d::CCLabelBMFont> m_label;

    int tick(PlayLayer* pl) const;
    void readSettings();
    void fullReset(PlayLayer* pl);
    void resetRun(PlayLayer* pl);
    bool hasCheckpoint(PlayLayer* pl) const;
    void takeSnapshot(PlayLayer* pl, int t);
    void thinSnapshots();
    void restoreTo(PlayLayer* pl, int t);
    void applyInputsAt(PlayLayer* pl, int t);
    void onDeath(PlayLayer* pl, int d);
    void onWin(PlayLayer* pl, int t);
    bool advance(); // pick the next run; false = search exhausted
    void pushFrame(int d);
    bool exactAt(int t) const { return m_exact || t < m_exactUntil; }
    int rnd(int lo, int hi) { return hi <= lo ? lo : lo + static_cast<int>(m_rng() % static_cast<uint32_t>(hi - lo + 1)); }
    void laTail(std::vector<int>& out, int from, bool held);
    void laMutate(std::vector<int>& out);
    void dropCarry();
    void laBeginSpine();
    Snapshot makeSnapshot(PlayLayer* pl, int t);
    void loadSnapshot(PlayLayer* pl, Snapshot const& s);
    void laRollback(PlayLayer* pl);
    void laCommitDied(PlayLayer* pl, int d);
    void saveStats(PlayLayer* pl);
    void restoreStats();
    bool loadProgress(PlayLayer* pl);
    void saveProgress();
    void clearProgress();
    std::string levelKey(PlayLayer* pl) const;
    void savePath(int endTick);
    bool loadPath(PlayLayer* pl);
    void laBeginTry();
    void laEndTry(PlayLayer* pl, int end);
    void laFinishStep(PlayLayer* pl);
    void laMoveAnchor(PlayLayer* pl, int target); // committed toggles < target are kept
    void laOnReached(PlayLayer* pl, int t);
    void runToggle(size_t depth, int t, RunKind kind);
    uint64_t deathSignature(PlayLayer* pl, int d) const;
    float percentOf(PlayLayer* pl) const;
    void exportReplay(PlayLayer* pl, int endTick);
    void removeLabel();
};

} // namespace pf
