#pragma once
// The main API a game needs. README.md has a complete example.
//
// World: right-handed, y is up, units are whatever you like.
// Screen: pixels, (0,0) is top-left.
// Colors: linear RGBA, 0 to 1.
#include "animation.h"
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
    glm::vec4 color{1};  // alpha has no effect on 3D models
    Collider collider;     // optional, and fixed once spawned
    glm::vec3 velocity{0}; // Dynamic and Character colliders only
    // Behaviour. None of these may reassign itself while running.
    // `tick` runs at a fixed rate: use it for movement and game rules. The drawn position is smoothed between
    // ticks, so an entity with a tick or a collider should only be moved in tick. `update` runs once per drawn frame.
    std::function<void(Entity& self, float dt)> tick, update;
    // Called when two colliders start touching: a Dynamic body with anything, or a sensor with a Character, Kinematic
    // or Dynamic body. Nothing else reports, so a Character does not notice walls or other Characters: give it a
    // sensor, or use physics.overlapSphere. Bodies that fell asleep while touching report again when they wake up.
    std::function<void(Entity& self, Entity& other)> onContact;
    std::function<void(Entity& self, const std::string& event)> onAnimation; // see Engine::addAnimationEvent
    bool dead = false; // set to true to remove the entity at the end of the tick or frame

    // Filled in by the engine.
    bool grounded = false;         // Character is standing on something
    Animation animation;           // what Engine::play started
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
    // Each tick: animations and their events, `tick`, then every entity's tick, then physics. Each frame: due ticks, `update`, entity updates, drawing.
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

    // Skeletal animation, for models with bones. Clips and bones have the names from the file, and a wrong name throws.
    // Playing the clip that is already playing changes nothing, so this can be called every tick.
    void play(Entity& entity, std::string_view clip, const PlayOptions& options = {});
    // Calls onAnimation when the clip gets to this moment: a footstep, or the start and end of a hit. Set these once
    // after loading. They count for every entity with this model, while the clip is the newest one it plays.
    void addAnimationEvent(Model model, std::string_view clip, float seconds, std::string event);
    // Where a bone is: for hits, as of this tick, or for attaching what you draw, smoothed like drawnPosition.
    BoneTransform bone(const Entity& entity, std::string_view name) const { return boneAt(entity, name, 1); }
    BoneTransform drawnBone(const Entity& entity, std::string_view name) const {
        return boneAt(entity, name, tickFraction);
    }

    // 2D, drawn over the 3D world in call order. Call these every frame, from any update: from tick, nothing is drawn.
    void sprite(Texture texture, glm::vec2 position, glm::vec2 size, glm::vec4 color = glm::vec4(1),
                float rotation = 0, glm::vec4 uv = {0, 0, 1, 1});
    void text(std::string_view text, glm::vec2 position, float size = 16, glm::vec4 color = glm::vec4(1));
    glm::vec2 screenSize() const;

    // Input. "Pressed" is true only on the frame it went down, so read it in update, not in tick. Mouse buttons: 1 left, 2 middle, 3 right.
    bool keyDown(SDL_Scancode key) const;
    bool keyPressed(SDL_Scancode key) const { return pressedKeys[key]; }
    bool mouseDown(int button) const;
    bool mousePressed(int button) const { return button < 32 && (pressedButtons & (1u << button)); }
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
    struct ModelData {
        std::vector<Part> parts;
        Geometry geometry; // for Mesh colliders
        Skeleton skeleton;
    };
    void pollEvents();
    glm::mat4 transform(const Entity& entity, float fraction) const;
    const Skeleton& skeletonOf(Model model) const; // throws if it has no bones
    BoneTransform boneAt(const Entity& entity, std::string_view name, float fraction) const;
    void animate();
    void runTick(const std::function<void(float)>& tick);
    void removeDead();
    void render();
    uint32_t uploadMesh(const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices, Geometry& geometry);
    void createPrimitives();
    void createFont();
    std::filesystem::path assetPath(const std::string& file) const;

    SDL_Window* window{};
    std::unique_ptr<Renderer> renderer;
    std::vector<std::unique_ptr<Entity>> entities;
    std::vector<ModelData> models;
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
