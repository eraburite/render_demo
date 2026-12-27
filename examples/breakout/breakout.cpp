// breakout: the Breakout game from LearnOpenGL 7.in_practice/3.2d_game,
// migrated onto the render_demo framework.
//
// The reference is ~2300 lines of GL across ten translation units (game,
// level, ball, sprite renderer, particle generator, post processor, text
// renderer, resource manager, shader).  Everything it does that touches the
// GPU maps onto one of four passes here:
//
//   scene pass (offscreen, 1x or MSAA+resolve)
//     one instanced draw per *texture*: background, solid bricks, bricks,
//     paddle, six power-up kinds, ball
//     one instanced draw for the fireball particles (additive)
//   screen pass (swapchain)
//     full-screen triangle: the post-processor (none / edge-detect / invert /
//     blur + vertex shake)
//     instanced glyph quads: the HUD and the menu/win text
//
// What the migration had to change, and why:
//
//   * Per-sprite draws are impossible-ish here: a descriptor set is written
//     once when the pipeline is built (DESIGN.md 20.6), so "bind a different
//     texture" means "another pipeline".  The reference's ~50 draws therefore
//     collapse to one draw per texture via an instance buffer, in the same
//     spirit as 26.3.
//   * The reference's post-processor renders into a 4x multisampled render
//     buffer and blits it into a texture.  Vulkan has no blit-resolve here:
//     the same thing is expressed as a resolve attachment, which is why the
//     scene detail below carries two colour attachments (27.2).
//   * Audio (irrklang) is dropped -- there is no audio in the framework, and a
//     silent game is a smaller lie than a stubbed one (27.7).
//   * `rand()` is replaced by std::mt19937 with a fixed default seed so that
//     two runs produce byte-identical dumps (27.6).
//
// The whole game simulation is plain CPU code with no Vulkan in it; the only
// coupling is "build the instance buffers from the game state each frame".
// Reusable 2D pieces live in extensions/gameplay/ (collision geometry, fixed
// capacity particle pool, deterministic Rng, integer tile-grid reader); the
// Breakout rules (power-ups, level colour table, state machine, scoring,
// rendering, HUD/menu) stay in this file (DESIGN.md 24.1).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "Camera.h"
#include "FontAtlas.h"
#include "GLFWwindow.h"
#include "Collision2D.h"
#include "ParticlePool.h"
#include "Rng.h"
#include "StateMachine.h"
#include "TileMap.h"
#include "ImageDump.h"
#include "TextureLoader.h"

#include "AttachmentDetailConfig.h"
#include "DescriptorLayoutConfig.h"
#include "VertexInputStateConfig.h"

#include "CmdOpDrawFrame.h"
#include "CmdSyncDevice.h"
#include "IRenderPass.h"
#include "LoopSequence.h"
#include "OnceSequence.h"
#include "RenderManager.h"
#include "TextureSamplerCombine.h"

#include "root_directory.h"

#include "shader/particle_frag.hpp"
#include "shader/particle_vert.hpp"
#include "shader/post_frag.hpp"
#include "shader/post_vert.hpp"
#include "shader/sprite_frag.hpp"
#include "shader/sprite_vert.hpp"
#include "shader/text2d_frag.hpp"
#include "shader/text2d_vert.hpp"
#include "CommandLine.h"
#include "VerifyContext.h"

#include "harness/AppHost.h"
#include "harness/Example.h"
#include "harness/Run.h"

namespace {

// ---------------------------------------------------------------------------
// Reference constants (game.h / power_up.h / particle_generator.h)
// ---------------------------------------------------------------------------
constexpr uint32_t kDefaultWidth = 1280;
constexpr uint32_t kDefaultHeight = 720;
constexpr float kPlayerVelocity = 500.0f;
constexpr float kBallRadius = 12.5f;
constexpr uint32_t kParticleCount = 500;
constexpr uint32_t kSeedDefault = 20221127; // fixed so dumps are reproducible

const glm::vec2 kPlayerSize(100.0f, 20.0f);
const glm::vec2 kPowerUpSize(60.0f, 20.0f);
const glm::vec2 kPowerUpVelocity(0.0f, 150.0f);
const glm::vec2 kInitialBallVelocity(100.0f, -350.0f);

// Instance-buffer capacities.  The largest level is 13x9 = 117 bricks; the
// reference has no cap on power-ups at all (every destroyed brick may spawn up
// to six), so this is a real limit worth reporting rather than discovering as
// a clipped buffer.
constexpr uint32_t kMaxBricks = 256;
constexpr uint32_t kMaxPowerUps = 64;
constexpr uint32_t kMaxGlyphQuads = 128;
constexpr uint32_t kMaxParticleInstances = kParticleCount;
constexpr uint32_t kSpriteVertexCount = 6;

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
std::string assetPath(const char *relative)
{
    return std::string(PROJECT_ROOT_PATH) + "/" + relative;
}

// 通用 2D 件来自 extensions/gameplay/（见该目录头注释与 DESIGN.md 24.1）。
using gameplay::Direction;
using gameplay::Particle;
using gameplay::Rng;
using ParticlePool = gameplay::ParticlePool<kParticleCount>;

// ---------------------------------------------------------------------------
// Game state (a straight port of game.h/game.cpp; no Vulkan types here)
// ---------------------------------------------------------------------------
enum class GameState { eMenu, eActive, eWin };

struct GameObject {
    glm::vec2 position{0.0f};
    glm::vec2 size{0.0f};
    glm::vec2 velocity{0.0f};
    glm::vec3 color{1.0f};
    bool solid = false;
    bool destroyed = false;

    gameplay::Aabb aabb() const
    {
        return gameplay::Aabb{position, size};
    }
};

struct Ball {
    glm::vec2 position{0.0f};
    glm::vec2 size{0.0f};
    glm::vec2 velocity{0.0f};
    glm::vec3 color{1.0f};
    float radius = kBallRadius;
    bool stuck = true;
    bool sticky = false;
    bool passThrough = false;

    // 碰撞几何用圆心（position 是包围盒左上角，圆心偏移一个半径）。
    gameplay::Circle circle() const
    {
        return gameplay::Circle{position + glm::vec2(radius), radius};
    }

    // BallObject::Move -- keeps the ball inside the window on three sides.
    void move(float dt, float windowWidth)
    {
        if (stuck) {
            return;
        }
        position += velocity * dt;
        if (position.x <= 0.0f) {
            velocity.x = -velocity.x;
            position.x = 0.0f;
        } else if (position.x + size.x >= windowWidth) {
            velocity.x = -velocity.x;
            position.x = windowWidth - size.x;
        }
        if (position.y <= 0.0f) {
            velocity.y = -velocity.y;
            position.y = 0.0f;
        }
    }

    void reset(glm::vec2 newPosition, glm::vec2 newVelocity)
    {
        position = newPosition;
        velocity = newVelocity;
        stuck = true;
        sticky = false;
        passThrough = false;
    }
};

struct PowerUp {
    std::string type;
    float duration = 0.0f;
    bool activated = false;
    GameObject body;
};

struct Level {
    std::string sourcePath;
    std::vector<GameObject> bricks;

    // 网格解析与像素矩形换算交给 extensions/gameplay/TileMap；这里只保留
    // Breakout 自己的映射规则：code 1 是不可破坏砖，2..5 与 default 是配色。
    // GameLevel::Load + init, with one deliberate difference: a missing or
    // empty level file throws.  The reference silently leaves `Bricks` empty,
    // and an empty level reports "completed", so a wrong path turns into an
    // instant win instead of an error (see DESIGN.md 24.7).
    void load(const std::string &path, float levelWidth, float levelHeight)
    {
        sourcePath = path;
        bricks.clear();

        for (const gameplay::TileCell &tile : gameplay::loadTileGrid(path, levelWidth, levelHeight, "breakout")) {
            GameObject brick;
            brick.position = tile.position;
            brick.size = tile.size;
            if (tile.code == 1) {
                brick.solid = true;
                brick.color = glm::vec3(0.8f, 0.8f, 0.7f);
            } else {
                switch (tile.code) {
                    case 2: brick.color = glm::vec3(0.2f, 0.6f, 1.0f); break;
                    case 3: brick.color = glm::vec3(0.0f, 0.7f, 0.0f); break;
                    case 4: brick.color = glm::vec3(0.8f, 0.8f, 0.4f); break;
                    case 5: brick.color = glm::vec3(1.0f, 0.5f, 0.0f); break;
                    default: brick.color = glm::vec3(1.0f); break;
                }
            }
            bricks.push_back(brick);
        }
    }

    bool completed() const
    {
        for (const GameObject &brick : bricks) {
            if (!brick.solid && !brick.destroyed) {
                return false;
            }
        }
        return true;
    }

    uint32_t aliveCount() const
    {
        uint32_t alive = 0;
        for (const GameObject &brick : bricks) {
            alive += brick.destroyed ? 0u : 1u;
        }
        return alive;
    }
};

struct Input {
    bool left = false;
    bool right = false;
    bool space = false;
    bool enter = false;
    bool up = false;
    bool down = false;
};

struct Game;

// 三个状态都不持有 Game 指针，也不保存在 Game 内部：stateForPointer() 返回
// 函数内静态对象，Game 只保存当前状态指针，因此 Game 仍可按值复制（自测需要）。
struct MenuState final : IState<Game, Input> {
    void onUpdate(Game &game, float dt, const Input &input) override;
};
struct ActiveState final : IState<Game, Input> {
    void onUpdate(Game &game, float dt, const Input &input) override;
};
struct WinState final : IState<Game, Input> {
    void onUpdate(Game &game, float dt, const Input &input) override;
};

IState<Game, Input> *stateForPointer(GameState state);

// 碰撞几何（aabbOverlap / circleCollision / vectorDirection）已上移到
// extensions/gameplay/Collision2D.h；示例侧用 GameObject::aabb() 与
// Ball::circle() 适配成 Aabb / Circle 再调用 gameplay::overlaps / intersect。

struct Game {
    GameState state = GameState::eMenu;
    float width = static_cast<float>(kDefaultWidth);
    float height = static_cast<float>(kDefaultHeight);
    std::vector<Level> levels;
    std::vector<PowerUp> powerUps;
    ParticlePool particles;
    uint32_t level = 0;
    uint32_t lives = 3;
    GameObject player;
    Ball ball;
    Rng rng{kSeedDefault};

    // Post-processing flags (the reference's PostProcessor::Confuse/Chaos/Shake).
    bool confuse = false;
    bool chaos = false;
    bool shake = false;
    float shakeTime = 0.0f;

    // Counters for --stats; the reference has no such thing, but they are the
    // only way to see from a log that a frame-by-frame simulation did what the
    // pixels claim.
    uint32_t bricksDestroyed = 0;
    uint32_t powerUpsSpawned = 0;
    uint32_t powerUpsCollected = 0;
    uint32_t livesLost = 0;
    uint32_t levelsCleared = 0;

    Input previousInput;
    StateMachine<Game, Input> m_stateMachine;

    void initialise(std::vector<Level> loadedLevels, uint32_t startLevel)
    {
        levels = std::move(loadedLevels);
        level = std::min(startLevel, static_cast<uint32_t>(levels.size() - 1));

        const glm::vec2 playerPos(width / 2.0f - kPlayerSize.x / 2.0f, height - kPlayerSize.y);
        player.position = playerPos;
        player.size = kPlayerSize;
        player.color = glm::vec3(1.0f);

        ball.radius = kBallRadius;
        ball.size = glm::vec2(ball.radius * 2.0f, ball.radius * 2.0f);
        ball.color = glm::vec3(1.0f);
        ball.reset(playerPos + glm::vec2(kPlayerSize.x / 2.0f - kBallRadius, -kBallRadius * 2.0f),
                   kInitialBallVelocity);
        previousInput = Input{};
        setState(GameState::eMenu);
    }

    // 活动状态下的划板/发球逻辑；MenuState 在 ENTER 切换后的同一帧也会调用它，
    // 复刻迁移前“processInput + 条件 update”的帧内顺序。
    void applyActiveInput(float dt, const Input &input)
    {
        const float velocity = kPlayerVelocity * dt;
        if (input.left && player.position.x >= 0.0f) {
            player.position.x -= velocity;
            if (ball.stuck) {
                ball.position.x -= velocity;
            }
        }
        if (input.right && player.position.x <= width - player.size.x) {
            player.position.x += velocity;
            if (ball.stuck) {
                ball.position.x += velocity;
            }
        }
        if (input.space) {
            ball.stuck = false;
        }
    }

    void setState(GameState next)
    {
        state = next;
        m_stateMachine.transition(*this, stateForPointer(next));
    }

    void tick(float dt, const Input &input)
    {
        m_stateMachine.update(*this, dt, input);
    }

    // --- simulation --------------------------------------------------------
    void update(float dt)
    {
        ball.move(dt, width);
        doCollisions();
        particles.update(dt, ball.position, ball.velocity, 2, glm::vec2(ball.radius / 2.0f), rng);
        updatePowerUps(dt);

        if (shakeTime > 0.0f) {
            shakeTime -= dt;
            if (shakeTime <= 0.0f) {
                shake = false;
            }
        }

        if (ball.position.y >= height) {
            --lives;
            ++livesLost;
            if (lives == 0) {
                resetLevel();
                setState(GameState::eMenu);
            }
            resetPlayer();
        }

        if (state == GameState::eActive && levels[level].completed()) {
            resetLevel();
            resetPlayer();
            chaos = true;
            setState(GameState::eWin);
            ++levelsCleared;
        }
    }

    void doCollisions()
    {
        for (GameObject &box : levels[level].bricks) {
            if (box.destroyed) {
                continue;
            }
            const gameplay::CollisionInfo collision = gameplay::intersect(ball.circle(), box.aabb());
            if (!collision.hit) {
                continue;
            }
            if (!box.solid) {
                box.destroyed = true;
                ++bricksDestroyed;
                spawnPowerUps(box);
            } else {
                shakeTime = 0.05f;
                shake = true;
            }
            if (ball.passThrough && !box.solid) {
                continue;
            }
            if (collision.direction == Direction::eLeft || collision.direction == Direction::eRight) {
                ball.velocity.x = -ball.velocity.x;
                const float penetration = ball.radius - std::abs(collision.difference.x);
                ball.position.x += collision.direction == Direction::eLeft ? penetration : -penetration;
            } else {
                ball.velocity.y = -ball.velocity.y;
                const float penetration = ball.radius - std::abs(collision.difference.y);
                ball.position.y += collision.direction == Direction::eUp ? -penetration : penetration;
            }
        }

        for (PowerUp &powerUp : powerUps) {
            if (powerUp.body.destroyed) {
                continue;
            }
            if (powerUp.body.position.y >= height) {
                powerUp.body.destroyed = true;
            }
            if (gameplay::overlaps(player.aabb(), powerUp.body.aabb())) {
                activatePowerUp(powerUp);
                powerUp.body.destroyed = true;
                powerUp.activated = true;
                ++powerUpsCollected;
            }
        }

        const gameplay::CollisionInfo result = gameplay::intersect(ball.circle(), player.aabb());
        if (!ball.stuck && result.hit) {
            const float centerBoard = player.position.x + player.size.x / 2.0f;
            const float distance = (ball.position.x + ball.radius) - centerBoard;
            const float percentage = distance / (player.size.x / 2.0f);
            const float strength = 2.0f;
            const glm::vec2 oldVelocity = ball.velocity;
            ball.velocity.x = kInitialBallVelocity.x * percentage * strength;
            // Keep the total speed: the angle changes, the magnitude does not.
            ball.velocity = glm::normalize(ball.velocity) * glm::length(oldVelocity);
            ball.velocity.y = -1.0f * std::abs(ball.velocity.y);
            // A sticky paddle catches the ball again after the bounce.
            ball.stuck = ball.sticky;
        }
    }

    void spawnPowerUps(const GameObject &block)
    {
        struct SpawnSpec {
            const char *type;
            glm::vec3 color;
            float duration;
            uint32_t chance;
        };
        // Order and chances are the reference's; negative power-ups are more
        // likely on purpose (1/15 vs 1/75).
        static const SpawnSpec specs[] = {
            {"speed", glm::vec3(0.5f, 0.5f, 1.0f), 0.0f, 75},
            {"sticky", glm::vec3(1.0f, 0.5f, 1.0f), 20.0f, 75},
            {"pass-through", glm::vec3(0.5f, 1.0f, 0.5f), 10.0f, 75},
            {"pad-size-increase", glm::vec3(1.0f, 0.6f, 0.4f), 0.0f, 75},
            {"confuse", glm::vec3(1.0f, 0.3f, 0.3f), 15.0f, 15},
            {"chaos", glm::vec3(0.9f, 0.25f, 0.25f), 15.0f, 15},
        };
        for (const SpawnSpec &spec : specs) {
            if (!rng.hit(spec.chance)) {
                continue;
            }
            if (powerUps.size() >= kMaxPowerUps) {
                // Drop instead of overflowing the instance buffer; the reference
                // has no bound at all.
                return;
            }
            PowerUp powerUp;
            powerUp.type = spec.type;
            powerUp.duration = spec.duration;
            powerUp.body.position = block.position;
            powerUp.body.size = kPowerUpSize;
            powerUp.body.velocity = kPowerUpVelocity;
            powerUp.body.color = spec.color;
            powerUps.push_back(powerUp);
            ++powerUpsSpawned;
        }
    }

    bool otherPowerUpActive(const std::string &type) const
    {
        for (const PowerUp &powerUp : powerUps) {
            if (powerUp.activated && powerUp.type == type) {
                return true;
            }
        }
        return false;
    }

    void activatePowerUp(PowerUp &powerUp)
    {
        if (powerUp.type == "speed") {
            ball.velocity *= 1.2f;
        } else if (powerUp.type == "sticky") {
            ball.sticky = true;
            player.color = glm::vec3(1.0f, 0.5f, 1.0f);
        } else if (powerUp.type == "pass-through") {
            ball.passThrough = true;
            ball.color = glm::vec3(1.0f, 0.5f, 0.5f);
        } else if (powerUp.type == "pad-size-increase") {
            player.size.x += 50.0f;
        } else if (powerUp.type == "confuse") {
            if (!chaos) {
                confuse = true;
            }
        } else if (powerUp.type == "chaos") {
            if (!confuse) {
                chaos = true;
            }
        }
    }

    void updatePowerUps(float dt)
    {
        for (PowerUp &powerUp : powerUps) {
            powerUp.body.position += powerUp.body.velocity * dt;
            if (!powerUp.activated) {
                continue;
            }
            powerUp.duration -= dt;
            if (powerUp.duration > 0.0f) {
                continue;
            }
            powerUp.activated = false;
            // Only switch the effect off when no other power-up of the same
            // type is still running.
            if (powerUp.type == "sticky" && !otherPowerUpActive("sticky")) {
                ball.sticky = false;
                player.color = glm::vec3(1.0f);
            } else if (powerUp.type == "pass-through" && !otherPowerUpActive("pass-through")) {
                ball.passThrough = false;
                ball.color = glm::vec3(1.0f);
            } else if (powerUp.type == "confuse" && !otherPowerUpActive("confuse")) {
                confuse = false;
            } else if (powerUp.type == "chaos" && !otherPowerUpActive("chaos")) {
                chaos = false;
            }
        }
        powerUps.erase(
            std::remove_if(powerUps.begin(), powerUps.end(),
                           [](const PowerUp &powerUp) { return powerUp.body.destroyed && !powerUp.activated; }),
            powerUps.end());
    }

    void resetLevel()
    {
        // The reference calls `Levels[i].Load("levels/one.lvl", ...)` here --
        // no `resources/` prefix, so from the build directory the open fails,
        // the level ends up empty, and the game instantly "wins".  Using the
        // stored absolute path removes that trap.
        if (level < levels.size()) {
            levels[level].load(levels[level].sourcePath, width, height / 2.0f);
        }
        lives = 3;
    }

    void resetPlayer()
    {
        player.size = kPlayerSize;
        player.position = glm::vec2(width / 2.0f - kPlayerSize.x / 2.0f, height - kPlayerSize.y);
        ball.reset(player.position + glm::vec2(kPlayerSize.x / 2.0f - kBallRadius, -kBallRadius * 2.0f),
                   kInitialBallVelocity);
        chaos = confuse = false;
        ball.passThrough = ball.sticky = false;
        player.color = glm::vec3(1.0f);
        ball.color = glm::vec3(1.0f);
    }

    void advanceLevel()
    {
        level = (level + 1) % static_cast<uint32_t>(levels.size());
        resetLevel();
        resetPlayer();
        chaos = false;
        setState(GameState::eActive);
    }
};

// ---------------------------------------------------------------------------
// 状态机实现：状态对象无成员，Game 只保存当前 IState 指针，因此 Game 可复制。
// ---------------------------------------------------------------------------
void MenuState::onUpdate(Game &game, float dt, const Input &input)
{
    const auto pressed = [&](bool now, bool before) { return now && !before; };
    const bool wasMenu = game.state == GameState::eMenu;

    if (wasMenu && pressed(input.enter, game.previousInput.enter)) {
        game.setState(GameState::eActive);
    }
    if (wasMenu && pressed(input.up, game.previousInput.up)) {
        game.level = (game.level + 1) % static_cast<uint32_t>(game.levels.size());
    }
    if (wasMenu && pressed(input.down, game.previousInput.down)) {
        game.level = game.level > 0 ? game.level - 1 : static_cast<uint32_t>(game.levels.size() - 1);
    }

    game.previousInput = input;
    // 迁移前 processInput 在同一帧把 state 改成 eActive 后，主循环还会执行
    // 活动输入与 update；这里复刻这一帧内顺序，保证 demo dump 逐字节一致。
    if (wasMenu && game.state == GameState::eActive) {
        game.applyActiveInput(dt, input);
        game.update(dt);
    }
}

void ActiveState::onUpdate(Game &game, float dt, const Input &input)
{
    game.applyActiveInput(dt, input);
    game.previousInput = input;
    game.update(dt);
}

void WinState::onUpdate(Game &game, float, const Input &input)
{
    if (input.enter) {
        game.chaos = false;
        game.setState(GameState::eMenu);
    }
    game.previousInput = input;
}

IState<Game, Input> *stateForPointer(GameState state)
{
    static MenuState menu;
    static ActiveState active;
    static WinState win;
    switch (state) {
        case GameState::eMenu: return &menu;
        case GameState::eActive: return &active;
        case GameState::eWin: return &win;
    }
    return &menu;
}

// ---------------------------------------------------------------------------
// Sprite kinds: one pipeline (and therefore one draw) per texture
// ---------------------------------------------------------------------------
enum class Sprite : uint32_t {
    eBackground,
    eBlockSolid,
    eBlock,
    ePaddle,
    ePowerUpSpeed,
    ePowerUpSticky,
    ePowerUpPassThrough,
    ePowerUpIncrease,
    ePowerUpConfuse,
    ePowerUpChaos,
    eBall, // must stay last: the ball is drawn after the particles
    eCount
};

struct SpriteKindSpec {
    const char *name;
    const char *texture;
    uint32_t capacity;
};

constexpr SpriteKindSpec kSpriteKinds[] = {
    {"background", "assets/textures/breakout/background.jpg", 1},
    {"block_solid", "assets/textures/breakout/block_solid.png", kMaxBricks},
    {"block", "assets/textures/breakout/block.png", kMaxBricks},
    {"paddle", "assets/textures/breakout/paddle.png", 1},
    {"powerup_speed", "assets/textures/breakout/powerup_speed.png", kMaxPowerUps},
    {"powerup_sticky", "assets/textures/breakout/powerup_sticky.png", kMaxPowerUps},
    {"powerup_passthrough", "assets/textures/breakout/powerup_passthrough.png", kMaxPowerUps},
    {"powerup_increase", "assets/textures/breakout/powerup_increase.png", kMaxPowerUps},
    {"powerup_confuse", "assets/textures/breakout/powerup_confuse.png", kMaxPowerUps},
    {"powerup_chaos", "assets/textures/breakout/powerup_chaos.png", kMaxPowerUps},
    {"ball", "assets/textures/breakout/awesomeface.png", 1},
};
static_assert(std::size(kSpriteKinds) == static_cast<size_t>(Sprite::eCount), "sprite table and enum disagree");

Sprite powerUpSprite(const std::string &type)
{
    if (type == "speed") return Sprite::ePowerUpSpeed;
    if (type == "sticky") return Sprite::ePowerUpSticky;
    if (type == "pass-through") return Sprite::ePowerUpPassThrough;
    if (type == "pad-size-increase") return Sprite::ePowerUpIncrease;
    if (type == "confuse") return Sprite::ePowerUpConfuse;
    return Sprite::ePowerUpChaos;
}

// ---------------------------------------------------------------------------
// GPU-side data
// ---------------------------------------------------------------------------
struct CameraBlock {
    alignas(16) glm::mat4 projection{1.0f};
};
static_assert(sizeof(CameraBlock) == 64, "CameraBlock must match the std140 block");

struct SpriteInstance {
    glm::vec2 position{0.0f};
    glm::vec2 size{0.0f};
    alignas(16) glm::vec4 color{1.0f};
};
static_assert(sizeof(SpriteInstance) == 32, "SpriteInstance must be position+size(16) + color(16)");

struct ParticleInstance {
    glm::vec2 position{0.0f};
    alignas(16) glm::vec4 color{1.0f};
};
static_assert(sizeof(ParticleInstance) == 32, "ParticleInstance must be vec2 + padded vec4");

struct PostBlock {
    // x = time, y = confuse, z = chaos, w = shake
    alignas(16) glm::vec4 params{0.0f};
};
static_assert(sizeof(PostBlock) == 16, "PostBlock must match the std140 block");

struct GlyphQuad {
    alignas(16) glm::vec4 rect{0.0f};  // x0, y0 (top-left), x1, y1; +y down
    alignas(16) glm::vec4 uv{0.0f};    // u0, v0, u1, v1
    alignas(16) glm::vec4 color{1.0f}; // rgb = text colour
};
static_assert(sizeof(GlyphQuad) == 48, "GlyphQuad must be rect(16) + uv(16) + color(16)");

enum class SpriteComponent { eCamera, eInstances, eTexture };
using SpriteConfig = DescriptorComponentSpec<SpriteComponent>;
inline constexpr auto SpriteComponentTable = std::make_tuple(
    SpriteConfig{SpriteComponent::eCamera, vk::DescriptorType::eUniformBuffer, 1, vk::ShaderStageFlagBits::eVertex},
    SpriteConfig{SpriteComponent::eInstances, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eVertex},
    SpriteConfig{SpriteComponent::eTexture, vk::DescriptorType::eCombinedImageSampler, 1,
                 vk::ShaderStageFlagBits::eFragment});

enum class PostComponent { eParams, eScene };
using PostConfig = DescriptorComponentSpec<PostComponent>;
inline constexpr auto PostComponentTable =
    std::make_tuple(PostConfig{PostComponent::eParams, vk::DescriptorType::eUniformBuffer, 1,
                               vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment},
                    PostConfig{PostComponent::eScene, vk::DescriptorType::eCombinedImageSampler, 1,
                               vk::ShaderStageFlagBits::eFragment});

enum class TextComponent { eScreen, eAtlas, eQuads };
using TextConfig = DescriptorComponentSpec<TextComponent>;
inline constexpr auto TextComponentTable = std::make_tuple(
    TextConfig{TextComponent::eScreen, vk::DescriptorType::eUniformBuffer, 1, vk::ShaderStageFlagBits::eVertex},
    TextConfig{TextComponent::eAtlas, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eFragment},
    TextConfig{TextComponent::eQuads, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eVertex});

// ---------------------------------------------------------------------------
// Scene attachment: fixed-size colour target, optionally 4x MSAA + resolve
// ---------------------------------------------------------------------------
// The reference's PostProcessor owns a 4x multisampled renderbuffer (MSFBO) and
// blits it into an FBO texture before the post-process shader samples it.
// Vulkan's equivalent is a resolve attachment, which needs *two* colour
// attachments in the same subpass.  Neither SimpleAttachmentDetail::eMSAA (a
// swapchain-sized pass that presents) nor ::eOffscreen (single-sample) can
// express that, hence this detail.
//
// It is deliberately fixed-size: a swapchain-sized pass allocates one set of
// attachments shared by all in-flight frames, and this image is read by the
// next pass, so frame N+1's write would race frame N's read.  Fixed size gives
// one image per in-flight frame, at the price of not following a resize (the
// reference's FBO does not follow it either -- see DESIGN.md 27.2).
class SceneAttachmentDetail final : public IAttachmentDetail {
public:
    SceneAttachmentDetail(vk::Format colorFormat, uint32_t width, uint32_t height, vk::SampleCountFlagBits samples) :
        m_colorFormat(colorFormat), m_width(width), m_height(height), m_samples(samples)
    {
    }

    bool isSwapChainSized() const override
    {
        return false;
    }

    RenderPassBlueprint build(uint32_t, uint32_t, vk::SampleCountFlagBits) const override
    {
        const bool resolve = m_samples != vk::SampleCountFlagBits::e1;

        RenderPassBlueprint bp;
        bp.sampleCount = m_samples;
        bp.swapChainSized = false;
        bp.colorAttachmentCount = 1;
        bp.framebufferCount = 2; // RenderManager overwrites with framesInFlight

        vk::AttachmentDescription color{};
        color.format = m_colorFormat;
        color.samples = m_samples;
        color.loadOp = vk::AttachmentLoadOp::eClear;
        color.stencilLoadOp = vk::AttachmentLoadOp::eDontCare;
        color.stencilStoreOp = vk::AttachmentStoreOp::eDontCare;
        // The multisampled image is throwaway once resolved.
        color.storeOp = resolve ? vk::AttachmentStoreOp::eDontCare : vk::AttachmentStoreOp::eStore;
        color.initialLayout = vk::ImageLayout::eUndefined;
        color.finalLayout =
            resolve ? vk::ImageLayout::eColorAttachmentOptimal : vk::ImageLayout::eShaderReadOnlyOptimal;
        bp.attachments.push_back(color);
        bp.clearValues.push_back(vk::ClearValue(vk::ClearColorValue(std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f})));

        SubpassBlueprint subpass;
        subpass.colorAttachments.push_back(vk::AttachmentReference(0, vk::ImageLayout::eColorAttachmentOptimal));

        if (resolve) {
            vk::AttachmentDescription resolved{};
            resolved.format = m_colorFormat;
            resolved.samples = vk::SampleCountFlagBits::e1;
            resolved.loadOp = vk::AttachmentLoadOp::eDontCare;
            resolved.stencilLoadOp = vk::AttachmentLoadOp::eDontCare;
            resolved.stencilStoreOp = vk::AttachmentStoreOp::eDontCare;
            resolved.storeOp = vk::AttachmentStoreOp::eStore;
            resolved.initialLayout = vk::ImageLayout::eUndefined;
            resolved.finalLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
            bp.attachments.push_back(resolved);
            bp.clearValues.push_back(vk::ClearValue(vk::ClearColorValue(std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f})));
            subpass.resolveAttachments.push_back(vk::AttachmentReference(1, vk::ImageLayout::eColorAttachmentOptimal));
        }

        bp.subpasses.push_back(subpass);
        // Offscreen preset: releases the colour write to FRAGMENT_SHADER /
        // SHADER_READ, which is the consumer (the post-process pass).
        bp.dependencies = makeDependencies(DependencyPreset::eOffscreen);

        OffscreenTargetSpec target;
        target.attachmentIndex = 0;
        target.format = m_colorFormat;
        target.fixedSize = true;
        target.width = m_width;
        target.height = m_height;
        bp.offscreenTargets.push_back(target);

        if (resolve) {
            // The resolve target needs a spec *of its own*.  Without one
            // BasicRenderPass gives it only COLOR_ATTACHMENT | TRANSFER_SRC, so
            // it can be copied to host memory (the image dump keeps working --
            // TRANSFER_SRC is added unconditionally) but a shader sampling it
            // reads black.  The spec's default extraUsage is eSampled, which is
            // exactly what the post-process pass needs.
            OffscreenTargetSpec resolvedTarget = target;
            resolvedTarget.attachmentIndex = 1;
            bp.offscreenTargets.push_back(resolvedTarget);
        }
        return bp;
    }

private:
    vk::Format m_colorFormat;
    uint32_t m_width;
    uint32_t m_height;
    vk::SampleCountFlagBits m_samples;
};

// ---------------------------------------------------------------------------
// Options
// ---------------------------------------------------------------------------
enum class ForcedEffect { eNone, eShake, eConfuse, eChaos };

struct Options {
    bool demo = false;
    bool selfTest = false;
    bool blend = true;
    uint32_t msaa = 4;
    uint32_t startLevel = 0;
    ForcedEffect effect = ForcedEffect::eNone;
};

// ---------------------------------------------------------------------------
// Collision self-test: the one part of the game that a dump cannot verify
// ---------------------------------------------------------------------------
int selfTestFailures = 0;

void check(bool condition, const std::string &what)
{
    std::cout << (condition ? "[ok]   " : "[FAIL] ") << what << "\n";
    if (!condition) {
        ++selfTestFailures;
    }
}

void runSelfTests()
{
    // A brick at (100,100), 50x20, so its centre is (125,110).  The ball centre
    // is position + radius, and the collision test measures the vector from the
    // ball centre to the *closest point on the brick*.
    //
    // Note the direction names: they are the reference's GL compass, where +y is
    // up.  This port draws with +y down, so `eUp` means "the closest point is
    // further down the screen than the ball", i.e. the brick is below it.  The
    // physics is identical, only the spelling is inherited (DESIGN.md 27.5).
    GameObject brick;
    brick.position = glm::vec2(100.0f, 100.0f);
    brick.size = glm::vec2(50.0f, 20.0f);

    Ball ball;
    ball.radius = kBallRadius;
    ball.size = glm::vec2(kBallRadius * 2.0f);
    ball.velocity = kInitialBallVelocity;

    // Centre (125, 92): 8 px above the brick's top edge, so it is inside the
    // radius but the centre is still outside the box.
    ball.position = glm::vec2(125.0f, 92.0f - kBallRadius);
    gameplay::CollisionInfo info = gameplay::intersect(ball.circle(), brick.aabb());
    check(info.hit && info.direction == Direction::eUp,
          "ball above the brick: closest point is below the centre (eUp)");
    check(std::abs(info.difference.y - 8.0f) < 1e-4f && std::abs(info.difference.x) < 1e-4f,
          "centre-to-closest vector is (0, 8)");
    {
        // The response for eUp moves the ball up by (radius - |difference|) and
        // flips the vertical velocity -- 12.5 - 8 = 4.5 px.
        const float penetration = ball.radius - std::abs(info.difference.y);
        check(std::abs(penetration - 4.5f) < 1e-4f, "penetration is 4.5 px");
    }

    // Centre (95, 110): 5 px left of the brick's left edge.
    ball.position = glm::vec2(95.0f - kBallRadius, 110.0f - kBallRadius);
    info = gameplay::intersect(ball.circle(), brick.aabb());
    check(info.hit && info.direction == Direction::eRight,
          "ball left of the brick: closest point is to the right (eRight)");
    check(std::abs(info.difference.x - 5.0f) < 1e-4f, "centre-to-closest vector is (5, 0)");

    // Centre (125, 87.5): exactly one radius above the top edge.  Strictly less
    // than the radius is required, otherwise the state the response leaves the
    // ball in re-triggers on the next frame.
    ball.position = glm::vec2(125.0f, 87.5f - kBallRadius);
    info = gameplay::intersect(ball.circle(), brick.aabb());
    check(!info.hit, "a ball exactly one radius away does not count as a hit");

    // A ball whose centre is *inside* the brick has a zero separation vector;
    // the reference gets `eUp` from max-dot == 0 and resolves with a 12.5 px
    // push.  Worth pinning down: it is what makes a fast ball escape a brick it
    // tunnelled into.
    ball.position = glm::vec2(125.0f - kBallRadius, 110.0f - kBallRadius);
    info = gameplay::intersect(ball.circle(), brick.aabb());
    check(info.hit && glm::length(info.difference) < 1e-4f,
          "a centre inside the brick reports a hit with a zero separation vector");

    GameObject paddle;
    paddle.position = glm::vec2(600.0f, 700.0f);
    paddle.size = kPlayerSize;
    check(gameplay::overlaps(paddle.aabb(), paddle.aabb()), "a box overlaps itself");
    GameObject shifted = paddle;
    shifted.position.x += kPlayerSize.x + 1.0f;
    check(!gameplay::overlaps(paddle.aabb(), shifted.aabb()), "boxes one pixel apart do not overlap");
    shifted.position.x = paddle.position.x + kPlayerSize.x;
    check(gameplay::overlaps(paddle.aabb(), shifted.aabb()), "touching boxes overlap (>=, not >)");

    // A level whose file is missing must throw instead of silently becoming an
    // empty (already completed) level.
    bool threw = false;
    try {
        Level level;
        level.load(assetPath("assets/levels/does-not-exist.lvl"), 1280.0f, 360.0f);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "a missing level file throws instead of producing an empty level");

    Level one;
    one.load(assetPath("assets/levels/one.lvl"), 1280.0f, 360.0f);
    check(!one.bricks.empty() && !one.completed(), "one.lvl loads bricks and is not already completed");

    // 15x8 grid at 1280x360: bricks are 85.33 x 45 px, all inside the playfield.
    const float unitWidth = 1280.0f / 15.0f;
    check(std::abs(one.bricks.front().size.x - unitWidth) < 1e-3f, "bricks are level-width / columns wide");
    check(one.bricks.back().position.y + one.bricks.back().size.y <= 360.0f + 1e-3f,
          "no brick hangs below the brick field");

    // --- state machine: the win screen, the life counter, and solid bricks ---
    // These are pure Game transitions, so they are checked here rather than by
    // watching a dump: a dump cannot tell a cleared level from a paused one.
    {
        auto makeGame = [](bool brickDestroyed) {
            Level level;
            // resetLevel() reloads from sourcePath, so this must be an absolute
            // path (the same one assetPath() gives the real level loader).
            level.sourcePath = assetPath("assets/levels/one.lvl");
            GameObject brick;
            brick.position = glm::vec2(10.0f, 10.0f);
            brick.size = glm::vec2(50.0f, 20.0f);
            brick.destroyed = brickDestroyed;
            level.bricks.push_back(brick);
            Game game;
            game.initialise({level}, 0);
            game.setState(GameState::eActive);
            game.ball.stuck = false;
            return game;
        };

        // The last breakable brick gone -> win screen, chaos forced on after
        // resetPlayer() clears it, and the level reloaded from disk behind it.
        Game won = makeGame(true);
        won.update(1.0f / 60.0f);
        check(won.state == GameState::eWin && won.levelsCleared == 1,
              "clearing the last breakable brick enters the win state");
        check(won.chaos, "the win state turns the chaos post effect on");
        check(!won.levels[0].completed(), "the win state resets the level from disk");

        // The reference's IsCompleted() ignores solid tiles, so a level with
        // only indestructible bricks left is finished, not stuck active.
        Level solidOnly;
        GameObject solidBrick;
        solidBrick.solid = true;
        solidOnly.bricks.push_back(solidBrick);
        check(solidOnly.completed(), "indestructible bricks do not block level completion");

        // Ball below the floor -> one life lost and the ball parked on the
        // paddle again.  Put it well below so the upward velocity cannot bring
        // it back inside during the same update().
        Game lost = makeGame(false);
        lost.ball.position.y = lost.height + 100.0f;
        lost.update(1.0f / 60.0f);
        check(lost.lives == 2 && lost.livesLost == 1, "the ball falling past the floor costs one life");
        check(lost.ball.stuck && lost.ball.position.y < lost.height, "a lost ball is parked back on the paddle");

        // StateMachine：菜单 ENTER 切活动、W 选关、胜利 ENTER 回菜单。
        Level second;
        second.load(assetPath("assets/levels/one.lvl"), 1280.0f, 360.0f);
        Game menuGame;
        menuGame.initialise({one, second}, 0);
        Input enterInput;
        enterInput.enter = true;
        menuGame.tick(1.0f / 60.0f, enterInput);
        check(menuGame.state == GameState::eActive, "ENTER in menu enters active state");

        Game menuSelect;
        menuSelect.initialise({one, second}, 0);
        Input upInput;
        upInput.up = true;
        menuSelect.tick(1.0f / 60.0f, upInput);
        check(menuSelect.level == 1, "W in menu selects the next level");

        Game winRetry = makeGame(true);
        winRetry.update(1.0f / 60.0f);
        Input retryInput;
        retryInput.enter = true;
        winRetry.tick(1.0f / 60.0f, retryInput);
        check(winRetry.state == GameState::eMenu && !winRetry.chaos, "ENTER on win screen returns to menu");
    }

    std::cout << (selfTestFailures == 0 ? "[self-test] all checks passed\n" : "[self-test] FAILURES: ")
              << (selfTestFailures == 0 ? "" : std::to_string(selfTestFailures) + "\n");
    if (selfTestFailures != 0) {
        throw std::runtime_error("breakout: collision self-test failed");
    }
}

// ---------------------------------------------------------------------------
// Text layout (reference: TextRenderer::RenderText, pixel space, +y down)
// ---------------------------------------------------------------------------
void layoutRun(const FontAtlas &atlas, const std::string &text, float x, float y, float scale, glm::vec3 color,
               std::vector<GlyphQuad> &out)
{
    const GlyphMetrics *reference = atlas.find('H');
    const float capHeight = reference ? reference->bearing.y : 0.0f;
    float penX = x;
    for (char character : text) {
        const GlyphMetrics *glyph = atlas.find(static_cast<uint32_t>(static_cast<unsigned char>(character)));
        if (glyph == nullptr) {
            continue;
        }
        if (glyph->size.x > 0.0f && glyph->size.y > 0.0f) {
            const float xpos = penX + glyph->bearing.x * scale;
            const float ypos = y + (capHeight - glyph->bearing.y) * scale;
            GlyphQuad quad;
            quad.rect = glm::vec4(xpos, ypos, xpos + glyph->size.x * scale, ypos + glyph->size.y * scale);
            quad.uv = glyph->uv;
            quad.color = glm::vec4(color, 1.0f);
            out.push_back(quad);
        }
        penX += glyph->advance * scale;
    }
}

// ---------------------------------------------------------------------------
// Resources owned by one sprite kind
// ---------------------------------------------------------------------------
struct SpriteKind {
    std::shared_ptr<ShaderAssetGroup> asset;
    std::shared_ptr<GraphicsPipeline> pipeline;
    std::shared_ptr<CmdOpDrawFrame> draw;
    std::shared_ptr<CmdSyncDevice> sync;
    std::vector<SpriteInstance> instances;
    uint32_t capacity = 0;
};

uint32_t sampleCountFor(vk::SampleCountFlagBits maxUsable, uint32_t requested)
{
    if (requested <= 1 || maxUsable == vk::SampleCountFlagBits::e1) {
        return 1;
    }
    const uint32_t usable = static_cast<uint32_t>(maxUsable);
    uint32_t samples = 1;
    while (samples * 2 <= requested && samples * 2 <= usable) {
        samples *= 2;
    }
    return samples;
}

} // namespace

// Class-based example: Breakout owns the game state, the fixed-size scene /
// swapchain passes, one sprite pipeline per texture, particles, post-process
// and text; AppHost / FrameRunner / DumpService / Run<Breakout> drive the
// frame loop, captures and exit codes.
class Breakout final : public examples::Example {
public:
    bool cpuOnly() const override
    {
        return m_cli.selfTest;
    }

    // 2D 游戏没有第一人称相机：不覆盖 camera()（返回空，AppHost 用默认相机
    // 占位，投影仍是逐帧构建的像素空间 ortho，不读相机）。
    void defineOptions(examples::CommandLine &cli) override
    {
        cli.onFlag("--demo", [this]() { m_cli.demo = true; }, "自动演示模式（确定性输入）");
        cli.onFlag("--self-test", [this]() { m_cli.selfTest = true; }, "运行纯 CPU 自检后退出");
        cli.onFlag("--no-blend", [this]() { m_cli.blend = false; }, "关闭 alpha 混合");
        cli.onOption(
            "--msaa", [this](const std::string &value) { m_cli.msaa = examples::ParseU32("--msaa", value, 1, 64); },
            "MSAA 采样数（默认 4）", "N");
        cli.onOption(
            "--level",
            [this](const std::string &value) { m_cli.startLevel = examples::ParseU32("--level", value, 0, 3); },
            "起始关卡 0..3（默认 0）", "N");
        cli.onOption(
            "--effect",
            [this](const std::string &value) {
                if (value == "none") {
                    m_cli.effect = ForcedEffect::eNone;
                } else if (value == "shake") {
                    m_cli.effect = ForcedEffect::eShake;
                } else if (value == "confuse") {
                    m_cli.effect = ForcedEffect::eConfuse;
                } else if (value == "chaos") {
                    m_cli.effect = ForcedEffect::eChaos;
                } else {
                    throw examples::UsageError("--effect expects none|shake|confuse|chaos");
                }
            },
            "强制特效 none|shake|confuse|chaos", "NAME");
    }

    void configure(examples::RunOptions &run) override
    {
        // 保留示例原默认值：1280x720、固定种子、demo 600 帧、demo dump 在第 120 帧。
        if (!run.widthSet) {
            run.width = kDefaultWidth;
        }
        if (!run.heightSet) {
            run.height = kDefaultHeight;
        }
        if (!run.seedSet) {
            run.seed = kSeedDefault;
        }
        if (run.dump && !run.dumpAfterSet) {
            run.dumpAfter = 120;
        }
        if (m_cli.demo && run.frames == 0) {
            run.frames = 600;
        }
    }

    void setup(examples::AppHost &host) override
    {
        RenderManager &mgr = host.manager();
        const examples::RunOptions &run = host.options();

        const vk::Extent2D extent = host.extent();
        m_extent = extent;
        const float gameWidth = static_cast<float>(extent.width);
        const float gameHeight = static_cast<float>(extent.height);
        m_gameWidth = gameWidth;
        m_gameHeight = gameHeight;

        // ----- game state -------------------------------------------------------
        std::vector<Level> levels(4);
        static const char *levelFiles[] = {"one.lvl", "two.lvl", "three.lvl", "four.lvl"};
        for (size_t i = 0; i < levels.size(); ++i) {
            levels[i].load(assetPath((std::string("assets/levels/") + levelFiles[i]).c_str()), gameWidth,
                           gameHeight / 2.0f);
        }

        m_game.width = gameWidth;
        m_game.height = gameHeight;
        m_game.rng = Rng(run.seed);
        m_game.initialise(levels, m_cli.startLevel);

        m_atlas = FontAtlas::load(assetPath("assets/fonts/Antonio-Bold.ttf"), 24, 32, 126, 0);

        // ----- passes -----------------------------------------------------------
        const vk::SampleCountFlagBits maxSamples = mgr.getMaxUsableSampleCount();
        uint32_t samples = sampleCountFor(maxSamples, m_cli.msaa);
        m_sceneFormat = vk::Format::eR8G8B8A8Unorm;
        m_swapFormat = *mgr.getSwapChain()->getImageFormat();

        if (samples > 1) {
            // Cheap sanity check on the format/sample-count pair.  R8G8B8A8_UNORM is
            // the safest multi-sampled colour format (it is what every driver
            // advertises) but the scene target is *not* the swapchain, so nothing
            // guarantees it -- if the format refuses, fall back instead of letting
            // validation complain about every frame.
            vk::ImageFormatProperties formatProperties{};
            const vk::Result queryResult = mgr.getPhysicalDevice()->getImageFormatProperties(
                m_sceneFormat, vk::ImageType::e2D, vk::ImageTiling::eOptimal, vk::ImageUsageFlagBits::eColorAttachment,
                vk::ImageCreateFlags{}, &formatProperties);
            if (queryResult != vk::Result::eSuccess
                || !(formatProperties.sampleCounts & static_cast<vk::SampleCountFlags>(samples))) {
                std::cout << "[breakout] " << samples << "x MSAA unsupported for " << vk::to_string(m_sceneFormat)
                          << ", falling back to 1x\n";
                samples = 1;
            }
        }

        m_scenePass = mgr.CreateRenderPass(std::make_shared<SceneAttachmentDetail>(
            m_sceneFormat, extent.width, extent.height, static_cast<vk::SampleCountFlagBits>(samples)));
        m_scenePass->createFramebuffers({}, m_scenePass->extent());
        // With a resolve, only the single-sampled image is registered.
        if (m_scenePass->offscreenColorCountPerSet() != 1) {
            throw std::runtime_error("breakout: the scene pass must expose exactly one sampled colour target");
        }

        m_screenPass = mgr.CreateRenderPass(std::make_shared<SimpleAttachmentDetail>(
            SimpleAttachmentDetail::Mode::eDirect, m_swapFormat, vk::Format::eUndefined));

        // ----- sprite pipelines: one per texture ---------------------------------
        // The reference's Texture2D leaves the default Wrap_S/Wrap_T of GL_REPEAT, which matters for
        // the post-processor: its 3x3 kernels read uv +-1/300, so with clamp the samples outside the
        // quad smear the edge texel inwards while the reference wraps around to the opposite side.
        const vk::SamplerCreateInfo samplerInfo = []() {
            vk::SamplerCreateInfo info{};
            info.magFilter = vk::Filter::eLinear;
            info.minFilter = vk::Filter::eLinear;
            info.mipmapMode = vk::SamplerMipmapMode::eLinear;
            info.addressModeU = vk::SamplerAddressMode::eRepeat;
            info.addressModeV = vk::SamplerAddressMode::eRepeat;
            info.addressModeW = vk::SamplerAddressMode::eRepeat;
            info.maxLod = VK_LOD_CLAMP_NONE;
            return info;
        }();
        // vk::Sampler is a non-owning handle: a plain shared_ptr would leave the
        // VkSampler alive past vkDestroyDevice (VUID-vkDestroyDevice-device-05137),
        // so destroy it explicitly in the deleter like the other examples do.
        // 采样器挂在成员上：TextureSamplerCombine 只保存裸 VkSampler，必须活过整个帧循环。
        const std::shared_ptr<vk::Device> device = mgr.getLogicalDevice();
        m_sampler = std::shared_ptr<vk::Sampler>(new vk::Sampler(device->createSampler(samplerInfo)),
                                                 [device](vk::Sampler *pointer) {
                                                     if (pointer) {
                                                         device->destroySampler(*pointer);
                                                     }
                                                     delete pointer;
                                                 });

        for (uint32_t kind = 0; kind < static_cast<uint32_t>(Sprite::eCount); ++kind) {
            const SpriteKindSpec &spec = kSpriteKinds[kind];
            SpriteKind &target = m_spriteKinds[kind];
            target.capacity = spec.capacity;
            target.instances.reserve(spec.capacity);

            const LoadedTexture texture = loadTexture(assetPath(spec.texture).c_str());

            auto layout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
            auto cameraSet = DescriptorLayoutAtlas::makeSet<SpriteComponent, SpriteComponentTable>(
                0, {SpriteComponent::eCamera}, UpdateFrequency::eEachFrame, false);
            cameraSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(CameraBlock)), DataTypes::eCustom};

            auto instanceSet = DescriptorLayoutAtlas::makeSet<SpriteComponent, SpriteComponentTable>(
                1, {SpriteComponent::eInstances}, UpdateFrequency::eEachFrame, false);
            instanceSet.specs[0] =
                GBufferSpec{spec.capacity, static_cast<uint32_t>(sizeof(SpriteInstance)), DataTypes::eCustom};

            auto textureSet = DescriptorLayoutAtlas::makeSet<SpriteComponent, SpriteComponentTable>(
                2, {SpriteComponent::eTexture}, UpdateFrequency::eStatic, true);
            TextureImageSpec textureSpec;
            textureSpec.width = static_cast<uint32_t>(texture.width);
            textureSpec.height = static_cast<uint32_t>(texture.height);
            textureSpec.channels = static_cast<uint32_t>(texture.channels);
            textureSpec.miplevels = texture.mipLevels;
            // sRGB: the pngs are authored in sRGB, the scene target is UNORM, and the
            // swapchain is sRGB, so exactly one decode and one encode happen.
            textureSpec.format = vk::Format::eR8G8B8A8Srgb;
            textureSet.specs[0] = textureSpec;

            layout->setDetails({cameraSet, instanceSet, textureSet});

            target.asset = mgr.CreateShaderAssetGroup(layout);
            target.asset->addShaderSpirvCode(
                "vert", std::vector<uint32_t>(shader::SPRITE_VERT_SPV.begin(), shader::SPRITE_VERT_SPV.end()));
            target.asset->addShaderSpirvCode(
                "frag", std::vector<uint32_t>(shader::SPRITE_FRAG_SPV.begin(), shader::SPRITE_FRAG_SPV.end()));

            auto vertexInput = std::make_shared<VertexInputAtlas>(0, std::vector<VertexComponent>{}, 0u, 0u,
                                                                  DataTypes::eUnsignedInt, true, kSpriteVertexCount, 1);
            GraphicsPipelineConfig config;
            config.depthTestEnable = false;
            config.depthWriteEnable = false;
            config.blendEnable = m_cli.blend;
            target.pipeline = mgr.CreatePipeline(vertexInput, layout, target.asset, m_scenePass, 0, config);
            target.draw = std::make_shared<CmdOpDrawFrame>(target.pipeline);
            // One sync per asset: the camera UBO and the instance buffer are written
            // every frame, and only the owner asset knows which buffers are dirty.
            target.sync = std::make_shared<CmdSyncDevice>(target.asset);

            auto upload = mgr.UploadSequence();
            auto sync = std::make_shared<CmdSyncDevice>(target.asset);
            sync->OnUpdateRawData(ResourceId(2, 0), 0u, texture.pixels);
            upload->submit(sync, target.asset);
        }

        // ----- particles --------------------------------------------------------
        // Same shader pair as the sprites but a different instance record and an
        // additive blend state, so it needs its own pipeline.
        const LoadedTexture particleTexture = loadTexture(assetPath("assets/textures/breakout/particle.png").c_str());
        auto particleLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
        auto particleCameraSet = DescriptorLayoutAtlas::makeSet<SpriteComponent, SpriteComponentTable>(
            0, {SpriteComponent::eCamera}, UpdateFrequency::eEachFrame, false);
        particleCameraSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(CameraBlock)), DataTypes::eCustom};
        auto particleInstanceSet = DescriptorLayoutAtlas::makeSet<SpriteComponent, SpriteComponentTable>(
            1, {SpriteComponent::eInstances}, UpdateFrequency::eEachFrame, false);
        particleInstanceSet.specs[0] =
            GBufferSpec{kMaxParticleInstances, static_cast<uint32_t>(sizeof(ParticleInstance)), DataTypes::eCustom};
        auto particleTextureSet = DescriptorLayoutAtlas::makeSet<SpriteComponent, SpriteComponentTable>(
            2, {SpriteComponent::eTexture}, UpdateFrequency::eStatic, true);
        TextureImageSpec particleTextureSpec;
        particleTextureSpec.width = static_cast<uint32_t>(particleTexture.width);
        particleTextureSpec.height = static_cast<uint32_t>(particleTexture.height);
        particleTextureSpec.channels = static_cast<uint32_t>(particleTexture.channels);
        particleTextureSpec.miplevels = particleTexture.mipLevels;
        particleTextureSpec.format = vk::Format::eR8G8B8A8Srgb;
        particleTextureSet.specs[0] = particleTextureSpec;
        particleLayout->setDetails({particleCameraSet, particleInstanceSet, particleTextureSet});

        m_particleAsset = mgr.CreateShaderAssetGroup(particleLayout);
        m_particleAsset->addShaderSpirvCode(
            "vert", std::vector<uint32_t>(shader::PARTICLE_VERT_SPV.begin(), shader::PARTICLE_VERT_SPV.end()));
        m_particleAsset->addShaderSpirvCode(
            "frag", std::vector<uint32_t>(shader::PARTICLE_FRAG_SPV.begin(), shader::PARTICLE_FRAG_SPV.end()));

        auto particleVertexInput = std::make_shared<VertexInputAtlas>(
            0, std::vector<VertexComponent>{}, 0u, 0u, DataTypes::eUnsignedInt, true, kSpriteVertexCount, 0);
        GraphicsPipelineConfig particleConfig;
        particleConfig.depthTestEnable = false;
        particleConfig.depthWriteEnable = false;
        particleConfig.blendAttachments = {ColorBlendAttachment::additive()};
        m_particlePipeline =
            mgr.CreatePipeline(particleVertexInput, particleLayout, m_particleAsset, m_scenePass, 0, particleConfig);
        m_particleDraw = std::make_shared<CmdOpDrawFrame>(m_particlePipeline);
        m_particleSync = std::make_shared<CmdSyncDevice>(m_particleAsset);
        {
            auto upload = mgr.UploadSequence();
            auto sync = std::make_shared<CmdSyncDevice>(m_particleAsset);
            sync->OnUpdateRawData(ResourceId(2, 0), 0u, particleTexture.pixels);
            upload->submit(sync, m_particleAsset);
        }

        // ----- post-process pipeline --------------------------------------------
        auto postLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
        auto postParamSet = DescriptorLayoutAtlas::makeSet<PostComponent, PostComponentTable>(
            0, {PostComponent::eParams}, UpdateFrequency::eEachFrame, false);
        postParamSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(PostBlock)), DataTypes::eCustom};
        auto postSceneSet = DescriptorLayoutAtlas::makeSet<PostComponent, PostComponentTable>(
            1, {PostComponent::eScene}, UpdateFrequency::eEachFrame, false);
        postLayout->setDetails({postParamSet, postSceneSet});

        m_postAsset = mgr.CreateShaderAssetGroup(postLayout);
        m_postAsset->addShaderSpirvCode(
            "vert", std::vector<uint32_t>(shader::POST_VERT_SPV.begin(), shader::POST_VERT_SPV.end()));
        m_postAsset->addShaderSpirvCode(
            "frag", std::vector<uint32_t>(shader::POST_FRAG_SPV.begin(), shader::POST_FRAG_SPV.end()));

        // Every view the post pass will sample must be bound before the pipeline is
        // built (DESIGN.md 20.6): one resolve target per in-flight frame.
        for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; ++frame) {
            auto combine = std::shared_ptr<TextureSamplerCombine>(
                new TextureSamplerCombine(m_scenePass->offscreenViews()[frame], *m_sampler,
                                          vk::ImageLayout::eShaderReadOnlyOptimal),
                [](TextureSamplerCombine *pointer) { delete pointer; });
            m_postAsset->addDescriptorResource(ResourceKey::make_key(ResourceId(1, 0), frame), combine);
        }

        auto fullscreenInput = std::make_shared<VertexInputAtlas>(0, std::vector<VertexComponent>{}, 0u, 0u,
                                                                  DataTypes::eUnsignedInt, true, 3u, 1u);
        GraphicsPipelineConfig postConfig;
        postConfig.depthTestEnable = false;
        postConfig.depthWriteEnable = false;
        m_postPipeline = mgr.CreatePipeline(fullscreenInput, postLayout, m_postAsset, m_screenPass, 0, postConfig);
        m_postDraw = std::make_shared<CmdOpDrawFrame>(m_postPipeline);
        m_postFrameSync = std::make_shared<CmdSyncDevice>(m_postAsset);

        // ----- text pipeline ----------------------------------------------------
        auto textLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
        auto textScreenSet = DescriptorLayoutAtlas::makeSet<TextComponent, TextComponentTable>(
            0, {TextComponent::eScreen}, UpdateFrequency::eEachFrame, false);
        textScreenSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(CameraBlock)), DataTypes::eCustom};
        auto textAtlasSet = DescriptorLayoutAtlas::makeSet<TextComponent, TextComponentTable>(
            1, {TextComponent::eAtlas}, UpdateFrequency::eStatic, true);
        TextureImageSpec atlasSpec;
        atlasSpec.width = m_atlas.width();
        atlasSpec.height = m_atlas.height();
        atlasSpec.channels = 1;
        atlasSpec.format = vk::Format::eR8Unorm; // coverage, not colour
        atlasSpec.miplevels = 1;
        atlasSpec.anisotropy = false;
        atlasSpec.addressMode = vk::SamplerAddressMode::eClampToEdge;
        textAtlasSet.specs[0] = atlasSpec;
        auto textQuadSet = DescriptorLayoutAtlas::makeSet<TextComponent, TextComponentTable>(
            2, {TextComponent::eQuads}, UpdateFrequency::eEachFrame, false);
        textQuadSet.specs[0] =
            GBufferSpec{kMaxGlyphQuads, static_cast<uint32_t>(sizeof(GlyphQuad)), DataTypes::eCustom};
        textLayout->setDetails({textScreenSet, textAtlasSet, textQuadSet});

        m_textAsset = mgr.CreateShaderAssetGroup(textLayout);
        m_textAsset->addShaderSpirvCode(
            "vert", std::vector<uint32_t>(shader::TEXT2D_VERT_SPV.begin(), shader::TEXT2D_VERT_SPV.end()));
        m_textAsset->addShaderSpirvCode(
            "frag", std::vector<uint32_t>(shader::TEXT2D_FRAG_SPV.begin(), shader::TEXT2D_FRAG_SPV.end()));

        auto textVertexInput = std::make_shared<VertexInputAtlas>(0, std::vector<VertexComponent>{}, 0u, 0u,
                                                                  DataTypes::eUnsignedInt, true, kSpriteVertexCount, 0);
        GraphicsPipelineConfig textConfig;
        textConfig.depthTestEnable = false;
        textConfig.depthWriteEnable = false;
        textConfig.blendEnable = true;
        m_textPipeline = mgr.CreatePipeline(textVertexInput, textLayout, m_textAsset, m_screenPass, 0, textConfig);
        m_textDraw = std::make_shared<CmdOpDrawFrame>(m_textPipeline);
        m_textFrameSync = std::make_shared<CmdSyncDevice>(m_textAsset);
        {
            auto upload = mgr.UploadSequence();
            auto sync = std::make_shared<CmdSyncDevice>(m_textAsset);
            sync->OnUpdateRawData(ResourceId(1, 0), 0u, m_atlas.pixels());
            upload->submit(sync, m_textAsset);
        }

        std::cout << "[breakout] " << gameWidth << "x" << gameHeight << ", " << samples << "x MSAA, "
                  << static_cast<uint32_t>(Sprite::eCount) << " sprite pipelines, "
                  << (m_cli.blend ? "alpha blending" : "blending OFF") << ", " << (m_cli.demo ? "demo" : "interactive")
                  << " mode, seed " << run.seed << "\n";
        std::cout << "[breakout] font " << m_atlas.width() << "x" << m_atlas.height() << " (" << m_atlas.glyphCount()
                  << " glyphs), level " << m_game.level << " with " << m_game.levels[m_game.level].bricks.size()
                  << " bricks\n";
    }

    void record(examples::AppHost &host, const examples::FrameContext &frame) override
    {
        RenderManager &mgr = host.manager();
        LoopSequence &sequence = host.sequence();
        GLFWwindow &window = host.window();
        const examples::RunOptions &run = host.options();
        const uint32_t slot = frame.frameInFlight;

        // FrameRunner 已 poll 事件并把 frame.time 算好（交互 = 墙钟，测试 =
        // frameIndex * fixedDt）；这里换算模拟步长并推进游戏状态。
        const float dt = m_cli.demo ? 1.0f / 60.0f : std::min(std::max(frame.time - m_wallClock, 0.0f), 0.05f);
        m_wallClock = frame.time;
        m_simTime += dt;

        // --- input ---
        Input input;
        if (m_cli.demo) {
            // Attract mode: the paddle tracks the ball and SPACE is held until
            // the ball is released.  Deterministic by construction -- no clock,
            // no mouse, no random goal.
            if (m_game.state == GameState::eActive) {
                const float target = m_game.ball.position.x + m_game.ball.size.x / 2.0f - m_game.player.size.x / 2.0f;
                input.left = m_game.player.position.x > target + 1.0f;
                input.right = m_game.player.position.x < target - 1.0f;
                input.space = true;
            } else if (m_game.state == GameState::eMenu) {
                input.enter = true;
            }
            // eWin: hold ENTER back for a second so a dump can catch the win
            // screen, then advance to the next level instead of waiting for a
            // human (which is what the reference's GAME_WIN state does).
        } else {
            // 快照在 FrameRunner 的 processInputEvents() 内构建，这里直接读取本帧状态。
            const InputSnapshot &snapshot = window.input();
            input.left = snapshot.keyDown(GLFW_KEY_A) || snapshot.keyDown(GLFW_KEY_LEFT);
            input.right = snapshot.keyDown(GLFW_KEY_D) || snapshot.keyDown(GLFW_KEY_RIGHT);
            input.space = snapshot.keyDown(GLFW_KEY_SPACE);
            input.enter = snapshot.keyDown(GLFW_KEY_ENTER);
            input.up = snapshot.keyDown(GLFW_KEY_W);
            input.down = snapshot.keyDown(GLFW_KEY_S);
        }

        m_game.tick(dt, input);
        if (m_cli.demo) {
            if (m_game.state == GameState::eWin) {
                if (++m_winHold > 60) {
                    m_game.advanceLevel();
                    m_winHold = 0;
                }
            } else {
                m_winHold = 0;
            }
        }

        // --- instance buffers from the game state ---
        for (SpriteKind &target : m_spriteKinds) {
            target.instances.clear();
        }
        const auto addSprite = [&](Sprite kind, glm::vec2 position, glm::vec2 size, glm::vec3 color) {
            SpriteInstance instance;
            instance.position = position;
            instance.size = size;
            instance.color = glm::vec4(color, 1.0f);
            m_spriteKinds[static_cast<size_t>(kind)].instances.push_back(instance);
        };

        // Painter's order, exactly as the reference draws: background, bricks,
        // paddle, power-ups, particles, ball.  There is no depth buffer.
        addSprite(Sprite::eBackground, glm::vec2(0.0f), glm::vec2(m_gameWidth, m_gameHeight), glm::vec3(1.0f));
        for (const GameObject &brick : m_game.levels[m_game.level].bricks) {
            if (!brick.destroyed) {
                addSprite(brick.solid ? Sprite::eBlockSolid : Sprite::eBlock, brick.position, brick.size, brick.color);
            }
        }
        addSprite(Sprite::ePaddle, m_game.player.position, m_game.player.size, m_game.player.color);
        for (const PowerUp &powerUp : m_game.powerUps) {
            if (!powerUp.body.destroyed) {
                addSprite(powerUpSprite(powerUp.type), powerUp.body.position, powerUp.body.size, powerUp.body.color);
            }
        }
        addSprite(Sprite::eBall, m_game.ball.position, m_game.ball.size, m_game.ball.color);

        // Particles: only the live ones go to the GPU, so the draw count is the
        // real particle count instead of a discard-everything 500.
        m_particleInstances.clear();
        for (const Particle &particle : m_game.particles.particles()) {
            if (particle.life <= 0.0f) {
                continue;
            }
            ParticleInstance instance;
            instance.position = particle.position;
            instance.color = particle.color;
            m_particleInstances.push_back(instance);
        }

        // Text: rebuilt every frame because the HUD shows the lives count.
        m_glyphQuads.clear();
        const float uiScale = 1.0f;
        layoutRun(m_atlas, "Lives:" + std::to_string(m_game.lives), 5.0f, 5.0f, uiScale, glm::vec3(1.0f), m_glyphQuads);
        if (m_game.state == GameState::eMenu) {
            layoutRun(m_atlas, "Press ENTER to start", 250.0f, m_gameHeight / 2.0f, 1.0f, glm::vec3(1.0f),
                      m_glyphQuads);
            layoutRun(m_atlas, "Press W or S to select level", 245.0f, m_gameHeight / 2.0f + 20.0f, 0.75f,
                      glm::vec3(1.0f), m_glyphQuads);
        } else if (m_game.state == GameState::eWin) {
            layoutRun(m_atlas, "You WON!!!", 320.0f, m_gameHeight / 2.0f - 20.0f, 1.0f, glm::vec3(0.0f, 1.0f, 0.0f),
                      m_glyphQuads);
            layoutRun(m_atlas, "Press ENTER to retry or ESC to quit", 130.0f, m_gameHeight / 2.0f, 1.0f,
                      glm::vec3(1.0f, 1.0f, 0.0f), m_glyphQuads);
        }
        if (m_glyphQuads.size() > kMaxGlyphQuads) {
            m_glyphQuads.resize(kMaxGlyphQuads);
        }

        // --- per-frame uploads ---
        CameraBlock cameraBlock;
        // Vulkan's NDC has +y pointing down, so glm::ortho(0, w, 0, h) maps
        // pixel y=0 to the top of the framebuffer: it is the reference's GL
        // ortho(0, w, h, 0) with bottom/top swapped for the flipped NDC.
        // text_rendering does the opposite -- ortho(0, w, h, 0) -- because its
        // glyph rects are laid out with +y up (see DESIGN.md 26.4 / 27.5).
        cameraBlock.projection = glm::ortho(0.0f, m_gameWidth, 0.0f, m_gameHeight, -1.0f, 1.0f);

        for (size_t kind = 0; kind < m_spriteKinds.size(); ++kind) {
            SpriteKind &target = m_spriteKinds[kind];
            if (target.instances.size() > target.capacity) {
                throw std::runtime_error("breakout: " + std::string(kSpriteKinds[kind].name)
                                         + " instance bucket overflow");
            }
            target.draw->OnUpdateRawData(ResourceId(0, 0), slot, cameraBlock);
            target.pipeline->setInstanceCount(static_cast<uint32_t>(target.instances.size()));
            if (!target.instances.empty()) {
                target.draw->OnUpdateRawData(ResourceId(1, 0), slot, target.instances);
            }
        }

        m_particleDraw->OnUpdateRawData(ResourceId(0, 0), slot, cameraBlock);
        m_particlePipeline->setInstanceCount(static_cast<uint32_t>(m_particleInstances.size()));
        if (!m_particleInstances.empty()) {
            m_particleDraw->OnUpdateRawData(ResourceId(1, 0), slot, m_particleInstances);
        }

        PostBlock postBlock;
        const bool forceShake = m_cli.effect == ForcedEffect::eShake;
        const bool forceConfuse = m_cli.effect == ForcedEffect::eConfuse;
        const bool forceChaos = m_cli.effect == ForcedEffect::eChaos;
        postBlock.params =
            glm::vec4(m_simTime, (m_game.confuse || forceConfuse) ? 1.0f : 0.0f,
                      (m_game.chaos || forceChaos) ? 1.0f : 0.0f, (m_game.shake || forceShake) ? 1.0f : 0.0f);
        m_postDraw->OnUpdateRawData(ResourceId(0, 0), slot, postBlock);

        m_textDraw->OnUpdateRawData(ResourceId(0, 0), slot, cameraBlock);
        m_textPipeline->setInstanceCount(static_cast<uint32_t>(m_glyphQuads.size()));
        if (!m_glyphQuads.empty()) {
            m_textDraw->OnUpdateRawData(ResourceId(2, 0), slot, m_glyphQuads);
        }

        // --- one-off data path check -----------------------------------------
        // Frame 0 only records the snapshot; the comparison runs once the first
        // frame has actually been submitted, otherwise the device copy has not
        // happened yet and the buffer still holds its allocation contents.
        const SpriteKind &block = m_spriteKinds[static_cast<size_t>(Sprite::eBlock)];
        if (run.verify && !m_verified && !m_verifyPending) {
            m_verifySnapshot = block.instances;
            m_verifyPending = true;
        } else if (m_verifyPending && !m_verified) {
            const size_t expected = m_verifySnapshot.size() * sizeof(SpriteInstance);
            auto probe = mgr.UploadSequence();
            const auto bytes = probe->ReadBack(block.asset, ResourceId(1, 0), expected);
            const bool same =
                bytes.size() >= expected && std::memcmp(bytes.data(), m_verifySnapshot.data(), expected) == 0;
            examples::CurrentVerify().check(
                std::string(kSpriteKinds[static_cast<size_t>(Sprite::eBlock)].name)
                    + " instance buffer equals CPU array",
                same, std::to_string(m_verifySnapshot.size()) + " x " + std::to_string(sizeof(SpriteInstance)) + " B");
            m_verified = true;
        }

        // --- record ----------------------------------------------------------
        // Every asset whose staging buffer changed this frame copies it into
        // the device buffer here; a missing one silently draws last frame's
        // data (the 24.12 pitfall).
        for (const SpriteKind &target : m_spriteKinds) {
            sequence.record(target.sync);
        }
        sequence.record(m_particleSync);
        sequence.record(m_postFrameSync);
        sequence.record(m_textFrameSync);

        // Scene: everything up to (but excluding) the ball, then the particles,
        // then the ball -- the reference's draw order.
        sequence.recordPass(m_scenePass, [&]() {
            for (uint32_t kind = 0; kind < static_cast<uint32_t>(Sprite::eBall); ++kind) {
                if (m_spriteKinds[kind].instances.empty()) {
                    continue;
                }
                sequence.record(m_spriteKinds[kind].draw);
            }
            if (!m_particleInstances.empty()) {
                sequence.record(m_particleDraw);
            }
            if (!m_spriteKinds[static_cast<size_t>(Sprite::eBall)].instances.empty()) {
                sequence.record(m_spriteKinds[static_cast<size_t>(Sprite::eBall)].draw);
            }
        });

        // Screen: post-processing, then the HUD on top of it (the reference
        // renders text after the post-process quad for exactly this reason).
        sequence.recordPass(m_screenPass, [&]() {
            sequence.record(m_postDraw);
            if (!m_glyphQuads.empty()) {
                sequence.record(m_textDraw);
            }
        });
    }

    std::vector<DumpRequest> captureRequests(examples::AppHost &host, const examples::FrameContext &frame) override
    {
        DumpRequest frameRequest;
        frameRequest.label = m_cli.effect == ForcedEffect::eNone ? "frame" : "frame-effect";
        frameRequest.image = host.manager().getSwapChain()->getImages()[frame.imageIndex];
        frameRequest.format = m_swapFormat;
        frameRequest.extent = m_extent;
        frameRequest.layout = vk::ImageLayout::ePresentSrcKHR;
        frameRequest.encoding = DumpEncoding::eColor;

        // The scene target is linear UNORM while the frame is sRGB-encoded
        // by the swapchain, so the two means differ by the transfer curve
        // (~0.735 vs 0.5 for mid grey).  The scene dump is there to separate
        // "the post-processor did this" from "the scene really looks like
        // that".
        DumpRequest sceneRequest;
        sceneRequest.label = "scene";
        sceneRequest.image = m_scenePass->offscreenImages()[frame.frameInFlight];
        sceneRequest.format = m_sceneFormat;
        sceneRequest.extent = m_scenePass->extent();
        sceneRequest.layout = vk::ImageLayout::eShaderReadOnlyOptimal;
        sceneRequest.encoding = DumpEncoding::eColor;

        return {frameRequest, sceneRequest};
    }

    void verify(examples::AppHost *host, examples::VerifyContext &checks) override
    {
        if (host == nullptr) {
            // --self-test：纯 CPU 自检，不创建窗口 / Vulkan；失败抛异常映射退出码 1。
            runSelfTests();
            return;
        }
        const examples::RunOptions &run = host->options();
        if (run.frameLimit() > 0) {
            checks.checkEqual("presented frames", host->framesPresented(), run.frameLimit());
        } else {
            checks.check("presented frames", host->framesPresented() > 0,
                         "rendered=" + std::to_string(host->framesPresented()));
        }
        if (run.dump || run.capture) {
            checks.check("capture written", host->dumpsWritten() > 0, "files=" + std::to_string(host->dumpsWritten()));
        }
        if (run.verify && !m_verified) {
            checks.check("sprite buffer readback completed (needs at least two frames)", false,
                         "--verify needs at least two frames (rendered=" + std::to_string(host->framesPresented())
                             + ")");
        }
    }

    void stats(examples::AppHost &host) override
    {
        if (!host.options().stats) {
            return;
        }
        const Game &game = m_game;
        std::cout << "[stats] frames=" << host.framesPresented() << " level=" << game.level << " lives=" << game.lives
                  << " bricksDestroyed=" << game.bricksDestroyed
                  << " bricksAlive=" << game.levels[game.level].aliveCount()
                  << " powerUpsSpawned=" << game.powerUpsSpawned << " powerUpsCollected=" << game.powerUpsCollected
                  << " livesLost=" << game.livesLost << " levelsCleared=" << game.levelsCleared << "\n";
        std::cout << "[stats] ball=(" << game.ball.position.x << "," << game.ball.position.y
                  << ") paddle=" << game.player.position.x << " particlesAlive=" << game.particles.aliveCount()
                  << " effect="
                  << (game.chaos   ? "chaos" :
                      game.confuse ? "confuse" :
                      game.shake   ? "shake" :
                                     "none")
                  << "\n";
    }

private:
    Options m_cli;
    Game m_game;
    FontAtlas m_atlas;
    std::shared_ptr<IRenderPass> m_scenePass;
    std::shared_ptr<IRenderPass> m_screenPass;
    std::array<SpriteKind, static_cast<size_t>(Sprite::eCount)> m_spriteKinds;
    std::shared_ptr<vk::Sampler> m_sampler;
    std::shared_ptr<ShaderAssetGroup> m_particleAsset;
    std::shared_ptr<GraphicsPipeline> m_particlePipeline;
    std::shared_ptr<CmdOpDrawFrame> m_particleDraw;
    std::shared_ptr<CmdSyncDevice> m_particleSync;
    std::shared_ptr<ShaderAssetGroup> m_postAsset;
    std::shared_ptr<GraphicsPipeline> m_postPipeline;
    std::shared_ptr<CmdOpDrawFrame> m_postDraw;
    std::shared_ptr<CmdSyncDevice> m_postFrameSync;
    std::shared_ptr<ShaderAssetGroup> m_textAsset;
    std::shared_ptr<GraphicsPipeline> m_textPipeline;
    std::shared_ptr<CmdOpDrawFrame> m_textDraw;
    std::shared_ptr<CmdSyncDevice> m_textFrameSync;
    std::vector<GlyphQuad> m_glyphQuads;
    std::vector<ParticleInstance> m_particleInstances;
    std::vector<SpriteInstance> m_verifySnapshot;
    bool m_verifyPending = false;
    bool m_verified = false;
    float m_wallClock = 0.0f;
    float m_simTime = 0.0f;
    uint32_t m_winHold = 0;
    float m_gameWidth = 0.0f;
    float m_gameHeight = 0.0f;
    vk::Extent2D m_extent{};
    vk::Format m_sceneFormat = vk::Format::eR8G8B8A8Unorm;
    vk::Format m_swapFormat = vk::Format::eUndefined;
};

int main(int argc, char **argv)
{
    return examples::Run<Breakout>(argc, argv, "breakout");
}
