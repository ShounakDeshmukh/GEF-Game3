#include "components.hpp"
#include "modes.hpp"

#include <engine/engine.hpp>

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

constexpr float sparkLife = 0.5f; // seconds
constexpr glm::vec2 sparkSize{6.f, 6.f};
constexpr engine::Color sparkColor{255, 170, 60, 255};

constexpr glm::vec2 brickSize{150.f, 70.f};
constexpr glm::vec2 brickSpacing{170.f, 82.f};
constexpr float wallTop = 120.f;
constexpr std::array<int, brickRows> rowPoints{50, 30, 25, 20, 15, 10};
constexpr std::array<const char *, brickRows> rowTextureFiles{
    "tileBlack_02.png", "tileRed_02.png",   "tileOrange_02.png",
    "tileYellow_02.png", "tileGreen_02.png", "tileBlue_02.png"};

constexpr glm::vec2 paddleSize{200.f, 54.f};
constexpr float paddleY = windowHeight - 100.f;
constexpr float paddleSpeed = 900.f;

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
                       {.points = rowPoints[static_cast<std::size_t>(row)]});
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

  engine::Timeline realTime;
  engine::Timeline gameTime(realTime, ticksPerSecond);

  // Everything below is captured by onTick and belongs to the sim thread once
  // it starts.
  // Held move keys per direction: A and Left both count as left.
  int leftHeld = 0;
  int rightHeld = 0;
  bool firePressed = false; // this tick
  std::vector<engine::EntityId> spent; // reused every tick
  Hud hud;
  SparkAllocator sparkPool(maxSparks);
  std::vector<Spark *> sparks;
  sparks.reserve(maxSparks);
  // sim -> main
  engine::threading::LatestValue<Hud> hudSlot;

  ev::eventManager events;
  ev::inputMapper keys;

  events.subscribe<ev::inputEvent>([&](const ev::inputEvent &e, engine::Scene &) {
    const int change = e.pressed ? 1 : -1;
    switch (e.key) {
    case SC::SDL_SCANCODE_A:
    case SC::SDL_SCANCODE_LEFT:
      leftHeld += change;
      break;
    case SC::SDL_SCANCODE_D:
    case SC::SDL_SCANCODE_RIGHT:
      rightHeld += change;
      break;
    case SC::SDL_SCANCODE_SPACE:
      firePressed = firePressed || e.pressed;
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
  events.subscribe<restartGame>([&](const restartGame &, engine::Scene &scene) {
    destroyAll<Brick>(scene, spent);
    buildWall(scene, rowTextures);
    scene.transform(paddle).position = paddleStart;
    hud = Hud{};
    releaseSparks(sparkPool, sparks);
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
      firePressed = false;
      hudSlot.publish(hud);
      return;
    }

    float &x = scene.transform(paddle).position.x;
    x += static_cast<float>((rightHeld > 0) - (leftHeld > 0)) * paddleSpeed *
         ctx.dt;
    x = std::clamp(x, 0.f, windowWidth - paddleSize.x);

    firePressed = false;
    hudSlot.publish(hud);
  };

  engine::SimulationThread sim(std::move(scene), gameTime, onTick);
  sim.start();
  engine::log::info("A/D or arrows to move, R restart, P pause, 1/2/3 speed "
                    "0.5x/1x/2x, F scaling mode");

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
