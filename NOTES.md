# Notes for the Milestone 5 writeup

## Engine systems used

- `Window`, `Renderer` (textures, `fillRect`, `drawText`, `toggleScalingMode`), `InputHandler`,
  `KeyboardState`
- `Timeline` and `SimulationThread`: a fixed 60 Hz sim thread, `RenderFrame`s to the main thread,
  pause and speed
- `Scene` with game components (`Brick`, `Ball`) and the built-in Transform, Shape, Collider and
  RigidBody
- Pooled storage: `Scene::reserveEntities`, `Scene::reservePool<T>`
- `engine::memory::objectAllocator<Spark>` for game-owned particles
- `PhysicsSystem`: `step` (zero gravity) moves the ball, and `GetCollisionOverlap` gives the
  least-overlap axis
- `events::raiseCollisions`, `events::eventManager` and `events::inputMapper` with two chords
- `threading::LatestValue` for the HUD and sparks, sim -> main

Not used: networking, replay, sprite animation, the camera.

## Engine friction specific to this game

- **No continuous collision.** `PhysicsSystem::step` only integrates velocity
  (`src/physics.cpp:28`), so a fast ball could pass through a brick between checks. The game
  substeps the ball by hand: up to half its size per substep, calling `physics.step`,
  `raiseCollisions` and `events.run` each time. That `events.run` runs more than once per tick on
  the same tick number. It works, but nothing in the engine says it's supported.
- **Collisions carry no contact information.** `collisionEvent` has only the two ids
  (`include/engine/events/commonEvents.hpp:60`): no normal, no overlap, no side. The handler calls
  `GetCollisionOverlap` (`include/engine/physics.hpp:26`) again to pick the reflection axis, and
  has to ignore zero-area (touching only) overlaps, or a ball resting against a brick would flip
  direction.
- **`raiseCollisions` checks every pair, every substep** (`src/events/commonEvents.cpp:176`). 62
  colliders is about 1,900 pair checks per call, and the game calls it 1-2 times a tick. Almost
  all of them are brick x brick pairs that can never collide, since nothing in the wall moves.
  Something like "test this entity against everything" would cut that to 61.
- Carried over from Game2: `RenderFrame` carries only the Scene, so sparks ride the
  `LatestValue<Hud>`. The banners are centered with `Renderer::measureText`, added to the engine
  after Game2 had to guess text widths.

## Size

`cloc src/`: 472 lines of code in 4 files (464 C++, 8 header).

## Reuse

The history starts at `chore: scaffold from GEF-Game2`: Game2 copied, then stripped of the
invaders, turret, bullets, dodge and death cam. That's the baseline commit for the diff.

Diff against Game2 (`git diff --no-index --numstat`, each file against the same-named Game2
file):

| Game3 file | Lines | Kept from Game2 | New |
|---|---|---|---|
| `src/game.cpp` | 546 | 333 | 213 |
| `src/main.cpp` | 15 | 15 | 0 |
| `src/components.hpp` | 13 | 8 | 5 |
| `src/modes.hpp` | 4 | 3 | 1 |
| **Total** | **578** | **359 (62%)** | **219 (38%)** |

Against Game1 the same way (`client.cpp` -> `game.cpp`): 209 of 578 lines kept (36%).

What carried over from Game2 unchanged:
- `src/main.cpp` (the whole file), `CMakePresets.json`, `.gitignore`, and `CMakeLists.txt` apart
  from the project name;
- the HUD handoff: `Hud`, `Phase`, `LatestValue<Hud>`, the HUD line and the win/lose banner;
- the spark system: `Spark`, `SparkAllocator`, `burst`, `releaseSparks`, and the per-tick spark
  aging loop;
- `restartGame` and `destroyAll<T>`;
- the grid builder pattern (`buildFleet` became `buildWall`, same loop, plus a gap term to center
  the wall);
- the left/right held-key counters with the `chorded` skip, and the two `addChord` calls;
- the pool reservation block, before any entity is created;
- the `onTick` skeleton (input, `events.run`, sparks, freeze when decided, publish) and the main
  loop with P / 1-2-3 / F.

New for Brick Breaker: the ball (substepped movement, walls, paddle angle, least-overlap brick
reflection), the two-hit top row, lives by lost ball, and the chord launch.

The engine needed no changes for Game3.
