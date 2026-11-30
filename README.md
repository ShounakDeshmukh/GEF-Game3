Art: [Kenney Puzzle Pack 2](https://kenney.nl/assets/puzzle-pack-2) (CC0).

Single-player Brick Breaker on GEF_engine v0.5.0, for CSC 581 Milestone 5.

```sh
cmake --preset debug        # or: release
cmake --build --preset debug
./build/debug/game
```

## The game

A wall of 60 bricks (6 rows x 10) sits under the HUD. The black top row takes two hits and turns
grey after the first; every other brick breaks in one. Higher rows score more (50 down to 10).
The ball bounces off the side and top edges of the window, the paddle and the bricks. Where it
lands on the paddle sets the angle it leaves at: straight up from the middle, about 60 degrees
outward from the edges. Losing the ball past the paddle costs one of 3 lives and puts a new ball
on the paddle. Clearing the wall wins; running out of lives loses.

## Controls

- Move the paddle: `A`/`D` or the left/right arrow keys
- Launch the ball: `Space`
- Fast straight launch (chord): `Left`+`Right` or `A`+`D`, within 4 ticks of each other, while
  the ball is on the paddle. It goes straight up at 1.5x speed.
- Restart: `R`
- Pause / unpause: `P`
- Speed 0.5x / 1x / 2x: `1` / `2` / `3`
- Toggle scaling mode: `F`

Each key of the chord already moves the paddle on its own. The `inputMapper` flags the press that
completed the chord as `chorded`, and the move handler skips it, so the chord doesn't also move
the paddle.

## Memory pools

Every pool is reserved once, up front, from the named constants at the top of `src/game.cpp`. A
full pool never throws: sparks check `full()` before each create and skip the rest of a burst.
The Scene pools are sized to the exact number of objects the game ever has, so they can't fill.

| Type | Capacity | Allocator |
|---|---|---|
| Entities (their Transforms) | `maxEntities` = 62 (60 bricks, ball, paddle) | Scene pool, `reserveEntities` |
| `Brick` | `maxBricks` = 60 | Scene pool, `reservePool<Brick>` |
| `Ball` | `maxBalls` = 1 | Scene pool, `reservePool<Ball>` |
| `engine::RigidBody` | `maxBalls` = 1 (only the ball moves by physics) | Scene pool, `reservePool<RigidBody>` |
| `engine::Shape`, `engine::Collider` | `maxEntities` = 62 | Scene pool, `reservePool<T>` |
| `Spark` (brick-break particle) | `maxSparks` = 128 | game-owned `engine::memory::objectAllocator<Spark>` |

## Events

Gameplay runs on the engine's `eventManager` (engine v0.5.0), on the sim thread.

| Event | Raised by | Handled by |
|---|---|---|
| `inputEvent` | `inputMapper`, from each tick's keyboard | move (skipping chorded presses), launch, restart |
| `inputChordEvent` | `inputMapper`, for Left+Right and A+D | launches the resting ball straight up at 1.5x speed |
| `collisionEvent` | `raiseCollisions`, once per ball substep | ball x paddle: angled bounce; ball x brick: reflect, count the hit, `deathEvent` if it breaks |
| `deathEvent` | collision handler (brick broken), or the ball falling past the bottom | brick: score, sparks, destroyed; ball: lose a life, then `spawnEvent` or game over |
| `spawnEvent` | after a lost ball, and on restart | puts the ball back on the paddle, at rest |
| `restartGame` | `R` | rebuilds the wall, recenters the paddle, resets score, lives and sparks, raises `spawnEvent` |

## Why the bounce is resolved game-side

The engine's collision detection answers one question: do these two boxes overlap
(`raiseCollisions`, `PhysicsSystem::isCollision`). What happens next depends on the game, as it
did in Game1 (push the player out of terrain) and Game2 (a bullet kills an invader).
- A brick reflects the ball on the axis of least overlap, from `GetCollisionOverlap`.
- The paddle ignores that and picks an angle from where the ball hit, which is the player's only
  real control over the ball.
- A brick also counts the hit, swaps the top row's texture, and may break.

None of that belongs in an engine that also runs a platformer and a shooter. The engine's
`PhysicsSystem::step` only integrates velocity, so to stop tunneling the game substeps the ball:
each tick it moves at most half the ball's size per substep, running `raiseCollisions` and
`events.run` after each one. Even the 1.5x chord launch can't skip through the 70 px bricks or
the paddle.
