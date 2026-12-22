# Pathfinder

A Geode mod for **Geometry Dash 2.2091 / Geode 6.1.0** (Windows, macOS, Android64)
that searches a classic-mode level for a sequence of clicks that beats it and saves the
result as a **`.gdr`** / **`.gdr2`** macro. Play the macro back with xdBot or any other bot that reads GDR.

MIT licensed. Not for the Geode index: Geode doesn't accept AI-written mods there.

## Use

1. Open a level. In practice mode it searches from your last checkpoint (no macro is saved then, only **Play path**); without checkpoints it searches the whole level.
2. Press **Alt+J**, or pause and press **Pathfind** in the bottom-left corner.
3. Watch the top-left label: best %, tries, search depth. Press Alt+J again to stop.
4. When it beats the level it replays the path from a clean start to check it, then writes `<level>_pathfinder.gdr` and `.gdr2` to the save folder (default `{gd_dir}/macros`). The `.gdr2` is also copied into Mega Hack's or Eclipse's replay folder if one is found.
5. Pause and press **Play path** to watch it. This never counts as a completion.

The search doesn't save deaths, percentages or a completion. Attempts and jumps are put back when it stops.

## How it works

There are two search strategies (setting *Strategy*).

### Lookahead (default)

Started from the same idea as [camila314/pathfinder](https://github.com/camila314/pathfinder) (separate implementation), and runs the real game instead of a physics simulator.

- From the committed point, try up to *tries per step* click patterns over the next *ticks ahead* ticks. Most of them change a good earlier try near where it died; the rest are new random patterns.
- Snapshots along the best try let new tries start close to where they differ.
- Commit the first third of the best try and repeat, starting from what's left of it.
- If no try gets 12+ ticks further, roll back a growing distance. It never gives up.
- **Accuracy: Auto** replays the path from the start every so often, and checks snapshots when stuck. Where they're off, tries start from the beginning (the label says *exact*).

### Exhaustive


Physics runs at a fixed 240 ticks per second, so a path is just a list of ticks where
the jump button flips. The bot runs many ticks per rendered frame (see *Time per frame*).

- **Run** with the current path until the player dies at tick `d`. Deaths are caught in
  `PlayLayer::destroyPlayer` and never happen in the game.
- **Scan**: try one new flip at `d-1, d-2, …` down to `d - window`. Each try rewinds to the
  nearest snapshot and simulates forward. A try that gets past `d` is followed right away.
  The rest are kept and expanded afterwards, furthest death first.
- **Backtrack**: when a window runs out it widens once, then the search goes up a level.
- **Stall budget**: a branch that goes *Stall budget* tries without a new best is abandoned,
  and the level above it gets twice the room. If everything runs out, the search restarts
  with 4× the budget (round 2, 3, …) instead of giving up.
- **Prune**: a try that dies at exactly the same tick and place as one already seen is
  not expanded (*Skip identical deaths*).
- **Snapshots** combine GD's `CheckpointObject` (level state) with a full member-by-member
  copy of both `PlayerObject`s (`src/player_state.hpp`, generated from the bindings).
  GD's own `PlayerCheckpoint` is lossy.
- **Verify**: the found path is replayed from `resetLevelFromStart` with no rewinds. If it
  drifts and dies, the bot searches again from there, using snapshots from that clean
  run (*Max repairs*). *Accuracy: Exact* skips snapshots entirely: every try restarts the level.

Input timing matches GDR playback: an input at `frame` F is sent with `handleButton` right
after the physics step that brings `m_currentProgress` to F. This is the same rule xdBot
uses for non-xdBot macros.

## Settings

| Setting | Default | Notes |
|---|---|---|
| Start / stop | Alt+J | |
| Strategy | Lookahead | Lookahead or Exhaustive |
| Lookahead: ticks ahead / tries per step / flips per try | 1000 / 200 / 30 |                                                     |
| Resume                                                  | on              | Continue the last search on this level              |
| Search window | 60 ticks | How far before a death to try new inputs |
| Tick step | 1 | Try every Nth tick in the window |
| Skip identical deaths | on | Big speedup; turn off if it gives up too early |
| Stall budget | 300 tries | Tries without a new best before a branch is dropped |
| Accuracy | Auto | Auto, Fast or Exact |
| Time per frame | 33 ms | Search speed vs. smoothness |
| Snapshot every N ticks / Max snapshots | 4 / 400 | Memory vs. rewind speed |
| Max repairs | 20 | Verify, then re-search rounds |
| Save location / .gdr.json | macros / off | |
| RNG seed | 1 | Used for random triggers; stored in the .gdr |

## Limitations

- Classic mode only, jump button only. In 2-player levels only player 1 is searched.
  Platformer levels are refused.
- Levels with **random triggers** only replay correctly if your playback bot uses the same
  RNG seed (xdBot's *Seed* option).
- Visuals such as the camera, particles and music are wrong while it searches. Music is muted.
- Start positions work, but the macro then starts from that start position.
- The search is tested in a small stand-in for the game, not in every kind of real level.

## Building

GitHub Actions builds all three platforms on every push to `main` and publishes a `latest`
release. Locally: `geode build`.

`src/player_state.hpp` is generated. When bumping `bindings-ref` in the workflow, run:

```
python3 tools/gen_player_state.py <bindings>/bindings/2.2091/GeometryDash.bro > src/player_state.hpp
```
