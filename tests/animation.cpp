// Loads a small skinned glTF, and checks its clips by the numbers and in a screenshot.
#include "engine.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

static void require(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAILED: %s\n", what);
    std::exit(1);
}
static bool near(glm::vec3 a, glm::vec3 b, float tolerance = 0.002f) { return glm::distance(a, b) < tolerance; }

// A 1x2 board facing +z. The bone "hips" holds the lower half and "arm", 1 higher, the upper half.
// "walk" (1 s) moves the hips by x = 2 and bobs them up by 0.5 in the middle. "attack" (0.5 s) turns the arm by 90
// degrees, which tips the upper half over to the left.
static fs::path writeModel(const fs::path& dir) {
    std::ofstream bin(dir / "board.bin", std::ios::binary);
    std::string views, accessors;
    int offset = 0, count = 0;
    auto add = [&](const auto& data, const char* type, int component, int parts, const char* extra = "") {
        int bytes = int(data.size() * sizeof data[0]);
        bin.write(reinterpret_cast<const char*>(data.data()), bytes);
        std::string comma = count ? "," : "", index = std::to_string(count++);
        views += comma + R"({"buffer":0,"byteOffset":)" + std::to_string(offset) + R"(,"byteLength":)" +
                 std::to_string(bytes) + "}";
        accessors += comma + R"({"bufferView":)" + index + R"(,"componentType":)" + std::to_string(component) +
                     R"(,"count":)" + std::to_string(int(data.size()) / parts) + R"(,"type":")" + type + "\"" + extra + "}";
        offset += bytes;
    };
    constexpr int floats = 5126, shorts = 5123;
    std::vector<float> positions, normals, weights;
    std::vector<uint16_t> joints, indices;
    for (int half = 0; half < 2; half++) {
        for (int corner = 0; corner < 4; corner++) {
            float x = corner == 1 || corner == 2 ? 0.5f : -0.5f, y = float(half + corner / 2);
            positions.insert(positions.end(), {x, y, 0});
            normals.insert(normals.end(), {0, 0, 1});
            weights.insert(weights.end(), {1, 0, 0, 0});
            joints.insert(joints.end(), {uint16_t(half), 0, 0, 0});
        }
        for (int i : {0, 1, 2, 0, 2, 3}) indices.push_back(uint16_t(half * 4 + i));
    }
    std::vector<float> inverseBinds;
    for (float height : {0.f, 1.f})
        inverseBinds.insert(inverseBinds.end(), {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -height, 0, 1});
    float s = std::sqrt(0.5f);
    add(positions, "VEC3", floats, 3, R"(,"min":[-0.5,0,0],"max":[0.5,2,0])");
    add(normals, "VEC3", floats, 3);
    add(weights, "VEC4", floats, 4);
    add(joints, "VEC4", shorts, 4);
    add(indices, "SCALAR", shorts, 1);
    add(inverseBinds, "MAT4", floats, 16);
    add(std::vector<float>{0, 0.5f, 1}, "SCALAR", floats, 1, R"(,"min":[0],"max":[1])");
    add(std::vector<float>{0, 0, 0, 1, 0.5f, 0, 2, 0, 0}, "VEC3", floats, 3);
    add(std::vector<float>{0, 0.5f}, "SCALAR", floats, 1, R"(,"min":[0],"max":[0.5])");
    add(std::vector<float>{0, 0, 0, 1, 0, 0, s, s}, "VEC4", floats, 4);
    std::ofstream(dir / "board.gltf") << R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],
"nodes":[{"name":"rig","children":[1,3]},{"name":"hips","children":[2]},{"name":"arm","translation":[0,1,0]},
{"name":"board","mesh":0,"skin":0}],
"meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"WEIGHTS_0":2,"JOINTS_0":3},"indices":4}]}],
"skins":[{"joints":[1,2],"inverseBindMatrices":5}],
"animations":[
{"name":"walk","channels":[{"sampler":0,"target":{"node":1,"path":"translation"}}],"samplers":[{"input":6,"output":7}]},
{"name":"attack","channels":[{"sampler":0,"target":{"node":2,"path":"rotation"}}],"samplers":[{"input":8,"output":9}]}],
"buffers":[{"uri":"board.bin","byteLength":)" << offset << R"(}],"bufferViews":[)" << views << R"(],"accessors":[)"
                                      << accessors << "]}";
    return dir / "board.gltf";
}

static void checkClips(const std::string& file) {
    std::vector<std::string> events;
    auto run = [&](const std::function<void(Engine&, Entity&)>& start, int count,
                   const std::function<void(Engine&, Entity&, int)>& each) {
        Engine engine({.tickRate = 100, .headless = true});
        Model model = engine.loadModel(file);
        engine.addAnimationEvent(model, "walk", 0, "start");
        engine.addAnimationEvent(model, "walk", 0.505f, "step");
        engine.addAnimationEvent(model, "attack", 0.255f, "hit");
        engine.addAnimationEvent(model, "attack", 0.5f, "end");
        events.clear();
        Entity& entity = engine.spawn({.model = model, .onAnimation = [&](Entity&, const std::string& event) {
            events.push_back(event);
        }});
        start(engine, entity);
        int tick = 0;
        engine.run({}, [&](float) { // after the animations moved
            if (tick < count) each(engine, entity, tick);
            if (++tick == count) engine.quit();
        });
    };

    run([](Engine& engine, Entity& entity) {
        require(near(engine.bone(entity, "arm").position, {0, 1, 0}), "without a clip, the rest pose is used");
        bool threw = false;
        try {
            engine.play(entity, "dance");
        } catch (const std::exception& error) {
            threw = std::string(error.what()).find("walk, attack") != std::string::npos;
        }
        require(threw, "a wrong clip name says which clips there are");
        entity.position = {0, 0, 5};
        entity.rotation = glm::angleAxis(glm::radians(90.f), glm::vec3(0, 1, 0));
        entity.scale = glm::vec3(2);
        engine.play(entity, "walk");
    }, 230, [&](Engine& engine, Entity& entity, int tick) {
        engine.play(entity, "walk"); // must not start over
        if (tick == 24) // 0.25 s: the hips are at (0.5, 0.25, 0), doubled and turned
            require(near(engine.bone(entity, "arm").position, {0, 2.5f, 4}), "bones follow the clip and the entity");
        if (tick == 49) require(events == std::vector<std::string>{"start"}, "an event waits for its time");
        if (tick == 51) require(events == std::vector<std::string>{"start", "step"}, "an event fires at its time");
        if (tick == 124) require(near(engine.bone(entity, "hips").position, {0, 0.5f, 4}, 0.01f), "clips loop");
    });
    require(std::ranges::count(events, "step") == 2 && std::ranges::count(events, "start") == 3,
            "events repeat with the loop");

    // The walk blends into an attack over 0.2 s.
    run([](Engine& engine, Entity& entity) { engine.play(entity, "walk"); }, 100,
        [&](Engine& engine, Entity& entity, int tick) {
            float turned = glm::degrees(glm::angle(engine.bone(entity, "arm").rotation));
            if (tick == 39) {
                events.clear();
                engine.play(entity, "attack", {.loop = false, .fade = 0.2f});
                require(near(engine.bone(entity, "hips").position, {0.8f, 0.4f, 0}, 0.01f), "a blend starts smoothly");
            }
            if (tick == 49) { // half way: walk is at 0.5 s, and attack at 0.1 s
                require(near(engine.bone(entity, "hips").position, {0.5f, 0.25f, 0}, 0.01f), "positions blend");
                require(glm::abs(turned - 9) < 0.5f, "rotations blend");
            }
            if (tick == 64) require(glm::abs(turned - 45) < 0.5f, "the attack takes over");
            if (tick == 64) require(events.empty(), "the walk's events stop, and the hit waits");
            if (tick == 65) require(events == std::vector<std::string>{"hit"}, "the hit comes at its time");
            if (tick != 89) require(entity.animation.finished == (tick > 89), "finished is set at the end");
        });
    require(events == std::vector<std::string>{"hit", "end"}, "a clip that ends fires each event once");

    // Root motion: the hips stay in place, and the distance goes to the entity.
    glm::vec3 walked{0};
    run([](Engine& engine, Entity& entity) {
        entity.scale = glm::vec3(2);
        entity.rotation = glm::angleAxis(glm::radians(90.f), glm::vec3(0, 1, 0));
        engine.play(entity, "walk", {.rootMotion = true});
    }, 250, [&](Engine& engine, Entity& entity, int tick) {
        walked += entity.animation.rootMotion;
        if (tick == 49) require(near(engine.bone(entity, "hips").position, {0, 1, 0}, 0.01f), "only height is left");
    });
    require(near(walked, {0, 0, -10}, 0.02f), "root motion adds up over loops");

    // Interrupted fades must not jump.
    glm::vec3 last{0, 1, 0};
    run([](Engine& engine, Entity& entity) { engine.play(entity, "walk", {.rootMotion = true}); }, 100,
        [&](Engine& engine, Entity& entity, int tick) {
            if (tick % 7 == 6) engine.play(entity, tick % 2 ? "walk" : "attack", {.rootMotion = true, .restart = true});
            glm::vec3 arm = engine.bone(entity, "arm").position;
            require(glm::distance(arm, last) < 0.04f, "interrupted blends stay smooth");
            require(entity.animation.layers.size() < 6, "covered clips are dropped");
            last = arm;
        });
}

static void checkDrawing(const std::string& file, const fs::path& shot) {
    {
        Engine engine({.title = "animation test", .width = 640, .height = 480});
        engine.camera = {.position = {0, 1, 4}, .target = {0, 1, 0}};
        engine.background = {0, 0, 1};
        engine.sunDirection = {0, 0, -1};
        engine.ambient = 0;
        Model model = engine.loadModel(file);
        engine.spawn({.position = {-1.5f, 0, 0}, .model = model, .color = {0, 1, 0, 1}}); // rest pose
        Entity& board = engine.spawn({.position = {1, 0, 0}, .model = model, .color = {1, 0, 0, 1}});
        engine.play(board, "attack", {.loop = false});
        int frames = 0;
        engine.run([&](float) {
            if (board.animation.finished && ++frames == 3) engine.screenshot(shot.string());
            if (fs::exists(shot)) engine.quit();
        });
    }
    SDL_Surface* image = SDL_LoadPNG(shot.string().c_str());
    require(image, "read the screenshot");
    auto is = [&](float x, float y, glm::ivec3 color) { // a place in the world, at z = 0
        float pixels = float(image->h) / (8 * glm::tan(glm::radians(30.f)));
        Uint8 r, g, b;
        SDL_ReadSurfacePixel(image, int(float(image->w) / 2 + x * pixels), int(float(image->h) / 2 - (y - 1) * pixels),
                             &r, &g, &b, nullptr);
        return glm::abs(r - color.r) < 8 && glm::abs(g - color.g) < 8 && glm::abs(b - color.b) < 8;
    };
    glm::ivec3 red{255, 0, 0}, green{0, 255, 0}, blue{0, 0, 255};
    require(is(-1.5f, 0.5f, green) && is(-1.5f, 1.8f, green), "the rest pose stands up");
    require(is(1, 0.2f, red), "the lower half stays");
    require(is(0.2f, 1.3f, red) && is(1, 1.8f, blue), "the upper half is tipped over, and lit from the front");
    SDL_DestroySurface(image);
}

int main() {
    fs::path dir = fs::temp_directory_path() / ("subtle-animation-" + std::to_string(SDL_GetPerformanceCounter()));
    fs::create_directory(dir);
    std::string file = writeModel(dir).string();
    checkClips(file);
    checkDrawing(file, dir / "shot.png");
    fs::remove_all(dir);
    std::puts("animation test passed");
}
