#include "components.hpp"
#include "modes.hpp"

#include <engine/engine.hpp>
#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace ev = engine::events;
namespace SC = engine::SC;

constexpr int windowWidth = 1920;
constexpr int windowHeight = 1080;
constexpr std::int64_t ticksPerSecond = 60;

// Pool sizes: the most of each object ever live at once. Every Scene pool and
// the entity pool is reserved from these before anything is created.
constexpr int brickRows = 6;
constexpr int brickColumns = 10;
constexpr std::size_t maxBricks = brickRows * brickColumns;
constexpr std::size_t maxBalls = 1;
constexpr std::size_t maxEntities = maxBricks + maxBalls + 1; // + the paddle
// Explosion particles, on the game's own objectAllocator.
constexpr std::size_t maxSparks = 128;

constexpr int sparksPerBurst = 12;
constexpr float sparkSpeed = 260.f;
constexpr float sparkLife = 0.5f; // seconds
constexpr glm::vec2 sparkSize{6.f, 6.f};
constexpr engine::Color sparkColor{255, 170, 60, 255};

constexpr glm::vec2 brickSize{150.f, 70.f};
constexpr glm::vec2 brickSpacing{170.f, 82.f};
constexpr float wallTop = 120.f;
// The top row takes two hits and turns grey after the first.
constexpr int topRowHits = 2;
constexpr std::array<int, brickRows> rowPoints{50, 30, 25, 20, 15, 10};
constexpr std::array<const char *, brickRows> rowTextureFiles{
    "tileBlack_02.png", "tileRed_02.png",   "tileOrange_02.png",
    "tileYellow_02.png", "tileGreen_02.png", "tileBlue_02.png"};

constexpr glm::vec2 paddleSize{200.f, 54.f};
constexpr float paddleY = windowHeight - 100.f;
constexpr float paddleSpeed = 900.f;

constexpr glm::vec2 ballSize{28.f, 28.f};
constexpr float ballSpeed = 650.f;
// The serve leaves the paddle this far off vertical, in radians.
constexpr float launchAngle = 0.35f;
// A hit at the paddle's edge sends the ball this far off vertical (about 60
// degrees); the middle sends it straight up.
constexpr float maxBounceAngle = 1.05f;
// The ball moves at most this far per substep, half its size, so it can't
// pass through a brick or the paddle between collision checks.
constexpr float maxSubstep = ballSize.x / 2.f;

// Left+Right (or A+D) within launchChordTicks, with the ball on the paddle,
// launches it straight up at chordLaunchBoost times the normal speed.
constexpr std::int64_t launchChordTicks = 4;
constexpr float chordLaunchBoost = 1.5f;

constexpr int startLives = 3;

// Drawn by main outside the Scene, so they need text-cache ids no entity uses.
constexpr engine::EntityId hudTextId =
    std::numeric_limits<engine::EntityId>::max();
constexpr engine::EntityId bannerTextId = hudTextId - 1;
constexpr glm::vec2 hudPosition{24.f, 24.f};
constexpr float hudFontSize = 40.f;
constexpr float bannerFontSize = 80.f;
// The renderer can't measure text, so banners are centered on a per-character
// width measured offline for SuperBouncer.
constexpr float bannerCharWidth = 0.5f * bannerFontSize;
constexpr float bannerY = 0.65f * windowHeight;
constexpr engine::Color hudColor{230, 230, 255, 255};
constexpr engine::Color hudAlertColor{255, 90, 90, 255};

constexpr std::array<std::pair<SC::SDL_Scancode, float>, 3> speedKeys{{
    {SC::SDL_SCANCODE_1, 0.5f},
    {SC::SDL_SCANCODE_2, 1.f},
    {SC::SDL_SCANCODE_3, 2.f},
}};

using RowTextures = std::array<engine::TextureId, brickRows>;

enum class Phase { playing, won, lost };

// sim -> main, once per tick. Sparks aren't Scene entities, so they don't ride
// in the RenderFrame.
struct Hud {
  int score = 0;
  int lives = startLives;
  Phase phase = Phase::playing;
  std::vector<glm::vec2> sparks;
};

// An explosion particle: game-owned, so it lives on an objectAllocator rather
// than in the Scene.
struct Spark {
  glm::vec2 position;
  glm::vec2 velocity;
  float life = sparkLife;
};

using SparkAllocator = engine::memory::objectAllocator<Spark>;

// A ring of sparks around center. Skips the rest once the pool is full.
void burst(SparkAllocator &pool, std::vector<Spark *> &sparks,
           glm::vec2 center) {
  for (int i = 0; i < sparksPerBurst && !pool.full(); ++i) {
    const float angle = 6.2831853f * static_cast<float>(i) / sparksPerBurst;
    sparks.push_back(pool.create(Spark{
        center, sparkSpeed * glm::vec2{std::cos(angle), std::sin(angle)}}));
  }
}

void releaseSparks(SparkAllocator &pool, std::vector<Spark *> &sparks) {
  for (Spark *spark : sparks) {
    pool.destroy(spark);
  }
  sparks.clear();
}

// R: clear the board and start over.
struct restartGame : engine::events::simpleEvent {};

// Destroys every entity with a T. scratch is reused storage.
template <class T>
void destroyAll(engine::Scene &scene, std::vector<engine::EntityId> &scratch) {
  scratch.clear();
  for (const auto &[entity, component] : scene.all<T>()) {
    scratch.push_back(entity);
  }
  for (const engine::EntityId entity : scratch) {
    scene.destroyEntity(entity);
  }
}

glm::vec2 centerOf(engine::Scene &scene, engine::EntityId entity) {
  return scene.transform(entity).position +
         scene.getCollider(entity)->size / 2.f;
}

// Where the ball sits on a paddle whose left edge is at paddleX.
glm::vec2 restingBall(float paddleX) {
  return {paddleX + (paddleSize.x - ballSize.x) / 2.f, paddleY - ballSize.y};
}

// The window's side and top edges are the walls.
void bounceOffWalls(glm::vec2 &position, glm::vec2 &velocity) {
  if (position.x < 0.f) {
    position.x = 0.f;
    velocity.x = std::abs(velocity.x);
  }
  if (position.x + ballSize.x > windowWidth) {
    position.x = windowWidth - ballSize.x;
    velocity.x = -std::abs(velocity.x);
  }
  if (position.y < 0.f) {
    position.y = 0.f;
    velocity.y = std::abs(velocity.y);
  }
}

// Sends the ball back up at an angle set by where it hit the paddle.
void bounceOffPaddle(engine::Scene &scene, engine::EntityId ball,
                     engine::EntityId paddle) {
  const float offset = std::clamp((centerOf(scene, ball).x -
                                   centerOf(scene, paddle).x) /
                                      (paddleSize.x / 2.f),
                                  -1.f, 1.f);
  const float angle = offset * maxBounceAngle;
  glm::vec2 &velocity = scene.getRigidBody(ball)->velocity;
  scene.transform(ball).position.y = paddleY - ballSize.y;
  velocity = glm::length(velocity) * glm::vec2{std::sin(angle), -std::cos(angle)};
}

// Pushes the ball out of brick along the axis of least overlap and reflects it
// on that axis. False if they only touch, which is no hit.
bool reflectOffBrick(engine::Scene &scene, const engine::PhysicsSystem &physics,
                     engine::EntityId ball, engine::EntityId brick) {
  const engine::Rect overlap = physics.GetCollisionOverlap(scene, ball, brick);
  if (overlap.size.x <= 0.f || overlap.size.y <= 0.f) {
    return false;
  }
  glm::vec2 &position = scene.transform(ball).position;
  glm::vec2 &velocity = scene.getRigidBody(ball)->velocity;
  const glm::vec2 away =
      glm::sign(centerOf(scene, ball) - centerOf(scene, brick));
  if (overlap.size.x < overlap.size.y) {
    position.x += away.x * overlap.size.x;
    velocity.x = away.x * std::abs(velocity.x);
  } else {
    position.y += away.y * overlap.size.y;
    velocity.y = away.y * std::abs(velocity.y);
  }
  return true;
}

// The wall's starting grid, centered under the HUD.
void buildWall(engine::Scene &scene, const RowTextures &textures) {
  const float left = (windowWidth - brickColumns * brickSpacing.x +
                      brickSpacing.x - brickSize.x) /
                     2.f;
  for (int row = 0; row < brickRows; ++row) {
    for (int column = 0; column < brickColumns; ++column) {
      const engine::EntityId brick = scene.createEntity();
      scene.transform(brick).position = {
          left + static_cast<float>(column) * brickSpacing.x,
          wallTop + static_cast<float>(row) * brickSpacing.y};
      scene.addShape(brick,
                     {.size = brickSize,
                      .texture = textures[static_cast<std::size_t>(row)]});
      scene.addCollider(brick, {.size = brickSize});
      scene.add<Brick>(brick,
                       {.hits = row == 0 ? topRowHits : 1,
                        .points = rowPoints[static_cast<std::size_t>(row)]});
    }
  }
}

} // namespace

int runGame() {
  engine::Window window("Brick Breaker", windowWidth, windowHeight);
  engine::Renderer renderer(window);
  engine::InputHandler input;
  engine::PhysicsSystem physics(0.f);

  const std::string assetDir = GAME_ASSET_DIR;
  const engine::FontId hudFont =
      renderer.loadFont(assetDir + "fonts/SuperBouncer.ttf", hudFontSize);
  const engine::FontId bannerFont =
      renderer.loadFont(assetDir + "fonts/SuperBouncer.ttf", bannerFontSize);
  const engine::TextureId paddleTexture =
      renderer.loadTexture(assetDir + "png/paddle_01.png");
  const engine::TextureId crackedTexture =
      renderer.loadTexture(assetDir + "png/tileGrey_02.png");
  const engine::TextureId ballTexture =
      renderer.loadTexture(assetDir + "png/ballBlue_01.png");
  RowTextures rowTextures{};
  std::ranges::transform(rowTextureFiles, rowTextures.begin(),
                         [&](const char *file) {
                           return renderer.loadTexture(assetDir + "png/" + file);
                         });

  engine::Scene scene;
  // Pools first: they can only be reserved while the Scene is empty.
  scene.reserveEntities(maxEntities);
  scene.reservePool<Brick>(maxBricks);
  scene.reservePool<Ball>(maxBalls);
  scene.reservePool<engine::RigidBody>(maxBalls);
  scene.reservePool<engine::Shape>(maxEntities);
  scene.reservePool<engine::Collider>(maxEntities);

  buildWall(scene, rowTextures);
  constexpr glm::vec2 paddleStart{(windowWidth - paddleSize.x) / 2.f, paddleY};
  const engine::EntityId paddle = scene.createEntity();
  scene.transform(paddle).position = paddleStart;
  scene.addShape(paddle, {.size = paddleSize, .texture = paddleTexture});
  scene.addCollider(paddle, {.size = paddleSize});
  const engine::EntityId ball = scene.createEntity();
  scene.transform(ball).position = restingBall(paddleStart.x);
  scene.addShape(ball, {.size = ballSize, .texture = ballTexture});
  scene.addCollider(ball, {.size = ballSize});
  scene.addRigidBody(ball);
  scene.add<Ball>(ball);

  engine::Timeline realTime;
  engine::Timeline gameTime(realTime, ticksPerSecond);

  // Everything below is captured by onTick and belongs to the sim thread once
  // it starts.
  // Held move keys per direction: A and Left both count as left.
  int leftHeld = 0;
  int rightHeld = 0;
  bool launchPressed = false; // this tick
  bool ballOnPaddle = true;
  std::vector<engine::EntityId> spent; // reused every tick
  Hud hud;
  SparkAllocator sparkPool(maxSparks);
  std::vector<Spark *> sparks;
  sparks.reserve(maxSparks);
  // sim -> main
  engine::threading::LatestValue<Hud> hudSlot;

  ev::eventManager events;
  ev::inputMapper keys;
  // Both keys already move the paddle alone; together they launch instead.
  keys.addChord({SC::SDL_SCANCODE_LEFT, SC::SDL_SCANCODE_RIGHT},
                launchChordTicks);
  keys.addChord({SC::SDL_SCANCODE_A, SC::SDL_SCANCODE_D}, launchChordTicks);

  events.subscribe<ev::inputEvent>([&](const ev::inputEvent &e, engine::Scene &) {
    const int change = e.pressed ? 1 : -1;
    switch (e.key) {
    // The key that completed a launch chord doesn't also move the paddle.
    case SC::SDL_SCANCODE_A:
    case SC::SDL_SCANCODE_LEFT:
      if (!e.chorded) {
        leftHeld += change;
      }
      break;
    case SC::SDL_SCANCODE_D:
    case SC::SDL_SCANCODE_RIGHT:
      if (!e.chorded) {
        rightHeld += change;
      }
      break;
    case SC::SDL_SCANCODE_SPACE:
      launchPressed = launchPressed || e.pressed;
      break;
    case SC::SDL_SCANCODE_R:
      if (e.pressed) {
        events.raise(restartGame{}, events.now());
      }
      break;
    default:
      break;
    }
  });
  events.subscribe<ev::inputChordEvent>(
      [&](const ev::inputChordEvent &e, engine::Scene &scene) {
        if (!e.pressed || !ballOnPaddle || hud.phase != Phase::playing) {
          return;
        }
        ballOnPaddle = false;
        scene.getRigidBody(ball)->velocity = {0.f,
                                              -chordLaunchBoost * ballSpeed};
      });
  // The engine detects the overlap (raiseCollisions); the bounce is game rules,
  // so it is resolved here, as in Game1 and Game2.
  events.subscribe<ev::collisionEvent>(
      [&](const ev::collisionEvent &e, engine::Scene &scene) {
        if (e.a != ball && e.b != ball) {
          return;
        }
        const engine::EntityId other = e.a == ball ? e.b : e.a;
        // Only a falling ball bounces, so it can't stick inside the paddle.
        if (other == paddle) {
          if (scene.getRigidBody(ball)->velocity.y > 0.f) {
            bounceOffPaddle(scene, ball, paddle);
          }
          return;
        }
        // An earlier bounce this substep may have pushed the ball clear.
        Brick *brick = scene.get<Brick>(other);
        if (brick == nullptr || !reflectOffBrick(scene, physics, ball, other)) {
          return;
        }
        if (--brick->hits > 0) {
          scene.getShape(other)->texture = crackedTexture;
        } else {
          events.raise(ev::deathEvent{{}, other, ball}, events.now());
        }
      });
  events.subscribe<ev::deathEvent>(
      [&](const ev::deathEvent &e, engine::Scene &scene) {
        if (const Brick *brick = scene.get<Brick>(e.entity)) {
          hud.score += brick->points;
          burst(sparkPool, sparks, centerOf(scene, e.entity));
          scene.destroyEntity(e.entity);
          return;
        }
        if (e.entity != ball) {
          return;
        }
        --hud.lives;
        if (hud.lives > 0) {
          events.raise(
              ev::spawnEvent{{}, ball, engine::kServerId,
                             restingBall(scene.transform(paddle).position.x)},
              events.now());
        } else {
          hud.phase = Phase::lost;
        }
      });
  // The ball comes back resting on the paddle, waiting for a launch.
  events.subscribe<ev::spawnEvent>(
      [&](const ev::spawnEvent &e, engine::Scene &scene) {
        scene.transform(e.entity).position = e.position;
        scene.getRigidBody(e.entity)->velocity = {0.f, 0.f};
        ballOnPaddle = true;
      });
  events.subscribe<restartGame>([&](const restartGame &, engine::Scene &scene) {
    destroyAll<Brick>(scene, spent);
    buildWall(scene, rowTextures);
    scene.transform(paddle).position = paddleStart;
    hud = Hud{};
    releaseSparks(sparkPool, sparks);
    events.raise(ev::spawnEvent{{}, ball, engine::kServerId,
                                restingBall(paddleStart.x)},
                 events.now());
  });

  auto onTick = [&](const engine::TickContext &ctx) {
    engine::Scene &scene = ctx.scene;
    keys.raise(events, ctx.keyboard, ctx.previousKeyboard, ctx.tick);
    events.run(scene, ctx.tick);

    // Sparks keep flying while the board is frozen; dead ones go back to the
    // pool.
    for (Spark *&spark : sparks) {
      spark->position += spark->velocity * ctx.dt;
      spark->life -= ctx.dt;
      if (spark->life <= 0.f) {
        sparkPool.destroy(spark);
        spark = nullptr;
      }
    }
    std::erase(sparks, nullptr);
    hud.sparks.clear();
    for (const Spark *spark : sparks) {
      hud.sparks.push_back(spark->position);
    }

    // The board freezes once the game is decided.
    if (hud.phase != Phase::playing) {
      launchPressed = false;
      hudSlot.publish(hud);
      return;
    }

    float &x = scene.transform(paddle).position.x;
    x += static_cast<float>((rightHeld > 0) - (leftHeld > 0)) * paddleSpeed *
         ctx.dt;
    x = std::clamp(x, 0.f, windowWidth - paddleSize.x);

    if (launchPressed && ballOnPaddle) {
      ballOnPaddle = false;
      scene.getRigidBody(ball)->velocity =
          ballSpeed * glm::vec2{std::sin(launchAngle), -std::cos(launchAngle)};
    }
    launchPressed = false;
    if (ballOnPaddle) {
      scene.transform(ball).position = restingBall(x);
    } else {
      const float distance =
          glm::length(scene.getRigidBody(ball)->velocity) * ctx.dt;
      const int substeps =
          std::max(1, static_cast<int>(std::ceil(distance / maxSubstep)));
      const float stepSeconds = ctx.dt / static_cast<float>(substeps);
      for (int step = 0; step < substeps; ++step) {
        physics.step(scene, stepSeconds);
        bounceOffWalls(scene.transform(ball).position,
                       scene.getRigidBody(ball)->velocity);
        ev::raiseCollisions(events, physics, scene, ctx.tick);
        events.run(scene, ctx.tick);
      }
      // Raised for the next tick, so its run() respawns the ball before it
      // moves again.
      if (scene.transform(ball).position.y > windowHeight) {
        events.raise(ev::deathEvent{{}, ball, 0}, ctx.tick + 1);
      }
    }

    if (scene.all<Brick>().size() == 0) {
      hud.phase = Phase::won;
    }
    hudSlot.publish(hud);
  };

  engine::SimulationThread sim(std::move(scene), gameTime, onTick);
  sim.start();
  engine::log::info("A/D or arrows to move, Space to launch, Left+Right or "
                    "A+D for a fast straight launch, R restart, P pause, "
                    "1/2/3 speed 0.5x/1x/2x, F scaling mode");

  // main thread: input capture, time control requests and rendering.
  std::optional<engine::RenderFrame> frame;
  Hud shownHud;
  engine::KeyboardState previous;
  while (!window.shouldClose()) {
    window.pollEvents();
    const engine::KeyboardState keyboard =
        engine::KeyboardState::capture(input);
    sim.submitKeyboard(keyboard);

    if (keyboard.justPressed(SC::SDL_SCANCODE_P, previous)) {
      sim.togglePause();
    }
    for (const auto &[key, speed] : speedKeys) {
      if (keyboard.justPressed(key, previous)) {
        sim.setSpeed(speed);
      }
    }
    if (keyboard.justPressed(SC::SDL_SCANCODE_F, previous)) {
      renderer.toggleScalingMode();
    }
    previous = keyboard;

    if (auto next = sim.takeRenderFrame()) {
      frame = std::move(next);
    }
    if (auto next = hudSlot.take()) {
      shownHud = *next;
    }
    if (sim.failure()) {
      engine::log::error("simulation failed; exiting");
      break;
    }

    renderer.clear({0, 0, 0, 255});
    if (frame) {
      renderer.drawEntities(frame->scene);
      for (const glm::vec2 spark : shownHud.sparks) {
        renderer.fillRect(spark, sparkSize, sparkColor);
      }
      const engine::SimStatus &status = frame->status;
      const std::string hud = fmt::format(
          "SCORE {}  |  LIVES {}  |  {}", shownHud.score, shownHud.lives,
          status.paused ? std::string("PAUSED")
                        : fmt::format("{:.1f}x", status.speed));
      renderer.drawText(hudTextId,
                        {.val = hud,
                         .font = hudFont,
                         .color = status.paused ? hudAlertColor : hudColor},
                        hudPosition);
      if (shownHud.phase != Phase::playing) {
        const std::string banner = shownHud.phase == Phase::won
                                       ? "YOU WIN - R TO RESTART"
                                       : "GAME OVER - R TO RESTART";
        renderer.drawText(
            bannerTextId,
            {.val = banner, .font = bannerFont, .color = hudAlertColor},
            {(windowWidth -
              static_cast<float>(banner.size()) * bannerCharWidth) /
                 2.f,
             bannerY});
      }
    }
    renderer.present();
  }

  sim.stop();
  // Every spark goes back before its allocator is destroyed.
  releaseSparks(sparkPool, sparks);
  return sim.failure() ? 1 : 0;
}
