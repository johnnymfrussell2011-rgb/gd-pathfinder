# v0.6.0
- Works in practice mode. With checkpoints it searches from the last one to the end, and Play path plays that part; without any it searches the whole level. Practice mode and your checkpoints stay as they are.
- Auto-checkpoints are paused during a search or playback.

# v0.5.0
- Fixed the search getting stuck, most of all in ship parts and on long levels: snapshots were taken in the middle of a tick but loaded between ticks, so every rewind lost part of a tick and the search drifted away from the real level. They are now taken and loaded at the same point.
- Snapshots also keep the leftover frame time and the player's last position.

# v0.4.0
- **Play path** button in the pause menu: watch the last path found on a level at normal speed, no other bot needed. It never counts as a completion.
- Your own clicks are ignored while it searches or plays back.
- Finds Mega Hack's and Eclipse's replay folders by name, wherever they are inside the bot's own folders.
- Says how far it got, and whether progress was saved, when you stop it.
- Clearer label while searching.

# v0.3.0
- For Geode 6.1.0.
- Lookahead learns from its best tries instead of only guessing at random, keeps what's left of a good try, and starts tries from snapshots close to where they change.
- New **Accuracy** setting (replaces Exact mode). Auto checks the snapshots and replays from the start where they drift.
- A committed path that dies on replay is rolled back properly.
- Resume: stop a long search and continue later.
- Also saves `.gdr2`, and copies it to Mega Hack's or Eclipse's replay folder if it finds one.
- Tries no longer count towards attempts and jumps.

# v0.2.0
- New default **Lookahead** strategy (same approach as camila314/pathfinder, separate implementation, running the real game): random click patterns ahead, commit the best third, roll back further when stuck, restart instead of giving up. The old search is still there as **Exhaustive**.
- Exhaustive: fix it getting stuck: it scans every timing in the window first and expands the ones that got furthest first, instead of diving into the first one that survived.
- Branches that go too many tries without a new best are abandoned (new *Stall budget* setting). If all of them run out, the search restarts with a 4x bigger budget instead of giving up.
- Label shows tries per second and the round; progress is logged every 1000 tries.

# v0.1.0
- First version: depth-first search over jump timings with snapshot rewinds, clean-start verification, GDR (.gdr / .gdr.json) export.
