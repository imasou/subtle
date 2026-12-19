#pragma once
// The main API a game needs. README.md has a complete example.
//
// World: right-handed, y is up, units are whatever you like.
// Screen: pixels, (0,0) is top-left.
// Colors: linear RGBA, 0 to 1.
#include "audio.h"
#include "physics.h"

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_scancode.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct SDL_Window;
class Renderer;
struct Sprite;
struct Vertex;

struct Texture {
    uint32_t id = 0; // 0 is plain white
};
struct Model {
    uint32_t id = UINT32_MAX; // the default draws nothing
};

struct Entity {
    glm::vec3 position{0};
    glm::quat rotation = glm::identity<glm::quat>();
    glm::vec3 scale{1};
    Model model;
    Texture texture; // replaces the model's own texture, if set
    glm::vec4 color{1};
    Collider collider;     // optional, and fixed once spawned
    glm::vec3 velocity{0}; // Dynamic and Character colliders only
    // Behaviour. None of these may reassign itself while running.
    // `tick` runs at a fixed rate: use it for movement and game rules. The drawn position is smoothed between
    // ticks, so an entity with a tick should only be moved there. `update` runs once per drawn frame.
    std::function<void(Entity& self, float dt)> tick, update;
    std::function<void(Entity& self, Entity& other)> onContact; // when two colliders start touching
    bool dead = false; // set to true to remove the entity at the end of the tick or frame

    // Filled in by the engine.
    bool grounded = false;         // Character is standing on something
    // Where the entity was one tick ago.
    glm::vec3 previousPosition{0};
    glm::quat previousRotation = glm::identity<glm::quat>();
};

struct Camera {
    glm::vec3 position{0, 2, 5};
    glm::vec3 target{0}; // must not be straight above or below position
    float fov = 60;      // vertical, in degrees
};

struct EngineConfig {
    const char* title = "Game";
    int width = 1280, height = 720;
    int tickRate = 60;     // fixed ticks per second
    bool headless = false; // no window, sound or GPU: for dedicated servers. Only ticks run.
};

class Engine {
public:
    explicit Engine(const EngineConfig& config);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Runs until the window closes or quit() is called.
    // Each tick: `tick`, then every entity's tick, then physics. Each frame: due ticks, `update`, entity updates, drawing.
    void run(std::function<void(float dt)> update = {}, std::function<void(float dt)> tick = {});
    void quit() { running = false; }

    // Entities. References stay valid until the entity is dead and its last tick or frame has ended.
    Entity& spawn(Entity entity);
    void clear(); // marks every current entity dead, for switching levels

    // Assets, looked up in the assets folder. Loading the same file twice is free.
    Texture loadTexture(const std::string& file, bool pixelated = false); // PNG or BMP
    Model loadModel(const std::string& file);                             // glTF, OBJ, FBX, ...
    Sound loadSound(const std::string& file);                             // WAV, played through `audio`
    Model cube, sphere, plane;                                            // 1 unit across

    // 2D, drawn over the 3D world in call order. Call these every frame, from any update.
    void sprite(Texture texture, glm::vec2 position, glm::vec2 size, glm::vec4 color = glm::vec4(1),
                float rotation = 0, glm::vec4 uv = {0, 0, 1, 1});
    void text(std::string_view text, glm::vec2 position, float size = 16, glm::vec4 color = glm::vec4(1));
    glm::vec2 screenSize() const;

    // Input. "Pressed" is true only on the frame it went down, so read it in update, not in tick. Mouse buttons: 1 left, 2 middle, 3 right.
    bool keyDown(SDL_Scancode key) const;
    bool keyPressed(SDL_Scancode key) const { return pressedKeys[key]; }
    bool mouseDown(int button) const;
    bool mousePressed(int button) const { return pressedButtons & (1u << button); }
    glm::vec2 mousePosition() const;
    glm::vec2 mouseDelta() const { return mouseMotion; }
    // The first connected gamepad. Sticks range over -1 to 1 (y is down) with a dead zone, triggers over 0 to 1.
    bool gamepadDown(SDL_GamepadButton button) const { return SDL_GetGamepadButton(gamepad, button); }
    float gamepadAxis(SDL_GamepadAxis axis) const;
    void captureMouse(bool capture); // hides and locks the cursor, for mouse look

    void screenshot(std::string pngPath) { screenshotPath = std::move(pngPath); } // saves the next frame

    // Where the entity is being drawn this frame, smoothed between ticks. Use it to attach the camera.
    glm::vec3 drawnPosition(const Entity& entity) const;

    Audio audio;
    Physics physics;
    Camera camera;
    glm::vec3 sunDirection{-0.4f, -1, -0.3f};
    float ambient = 0.25f;
    glm::vec3 background{0.02f, 0.03f, 0.06f};

private:
    struct Part {
        uint32_t mesh;
        Texture texture;
        glm::vec4 color{1};
    };
    void pollEvents();
    void runTick(const std::function<void(float)>& tick);
    void removeDead();
    void render();
    uint32_t uploadMesh(const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices);
    void createPrimitives();
    void createFont();
    std::filesystem::path assetPath(const std::string& file) const;

    SDL_Window* window{};
    std::unique_ptr<Renderer> renderer;
    std::vector<std::unique_ptr<Entity>> entities;
    std::vector<std::vector<Part>> models;
    std::vector<Geometry> geometry; // one per model
    std::unordered_map<std::string, Texture> textureCache;
    std::unordered_map<std::string, Model> modelCache;
    std::unordered_map<std::string, Sound> soundCache;
    std::vector<Sprite> sprites;
    Texture font;

    const float tickLength; // seconds
    SDL_Gamepad* gamepad{};
    bool running = true;
    float tickFraction = 1; // how far between the last two ticks this frame is
    bool pressedKeys[SDL_SCANCODE_COUNT]{};
    uint32_t pressedButtons = 0;
    glm::vec2 mouseMotion{0};
    std::string screenshotPath;
};
