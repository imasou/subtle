#include "engine.h"

#include "renderer.h"

#include <SDL3/SDL.h>
#include <assimp/GltfMaterial.h>
#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <span>
#include <stdexcept>

namespace {

// Takes ownership of `surface`, which may be null after a failed load.
Texture uploadSurface(Renderer& renderer, SDL_Surface* surface, bool pixelated) {
    SDL_Surface* rgba = surface ? SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGBA32) : nullptr;
    SDL_DestroySurface(surface);
    if (!rgba) throw std::runtime_error(SDL_GetError());
    std::vector<uint32_t> pixels(size_t(rgba->w) * rgba->h); // tightly packed, unlike the surface
    SDL_ConvertPixels(rgba->w, rgba->h, rgba->format, rgba->pixels, rgba->pitch, SDL_PIXELFORMAT_RGBA32,
                      pixels.data(), rgba->w * 4);
    Texture texture{renderer.createTexture(pixels.data(), uint32_t(rgba->w), uint32_t(rgba->h), pixelated)};
    SDL_DestroySurface(rgba);
    return texture;
}

// An entity keeps its animation when it gets another model, but the clips do not fit that one.
const Animation& currentAnimation(const Entity& entity) {
    static const Animation none;
    return entity.animation.model == entity.model.id ? entity.animation : none;
}

} // namespace

Engine::Engine(const EngineConfig& config) : tickLength(1.f / float(config.tickRate)) {
    if (config.tickRate <= 0) throw std::runtime_error("tickRate must be positive");
    if (!SDL_Init(config.headless ? SDL_INIT_EVENTS : SDL_INIT_VIDEO | SDL_INIT_GAMEPAD))
        throw std::runtime_error(SDL_GetError());
    if (config.headless) {
        createPrimitives();
        return;
    }
    window = SDL_CreateWindow(config.title, config.width, config.height, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
    if (!window) throw std::runtime_error(SDL_GetError());
    renderer = std::make_unique<Renderer>(window);
    uint32_t white = 0xffffffff;
    renderer->createTexture(&white, 1, 1, true); // becomes texture 0
    createPrimitives();
    createFont();
    audio.open();
}

Engine::~Engine() {
    entities.clear();
    renderer.reset();
    audio.close(); // before SDL_Quit
    SDL_CloseGamepad(gamepad);
    SDL_DestroyWindow(window);
    // Only what this Engine started: SDL counts, so another Engine keeps running.
    SDL_QuitSubSystem(window ? SDL_INIT_VIDEO | SDL_INIT_GAMEPAD : SDL_INIT_EVENTS);
    if (!SDL_WasInit(0)) SDL_Quit();
}

void Engine::run(std::function<void(float)> update, std::function<void(float)> tick) {
    uint64_t last = SDL_GetTicksNS();
    double pending = 0; // seconds of game time not yet ticked
    while (running) {
        pollEvents();
        uint64_t now = SDL_GetTicksNS();
        float dt = std::min(float(now - last) * 1e-9f, 0.1f); // after a long stall, slow down instead of catching up
        last = now;

        for (pending += dt; running && pending >= tickLength; pending -= tickLength) runTick(tick);
        if (!renderer) {
            SDL_DelayNS(uint64_t(std::max(tickLength - pending, 0.0) * 1e9));
            continue;
        }

        tickFraction = float(pending / tickLength);
        sprites.clear();
        if (update) update(dt);
        // By index: behaviours may spawn entities. New ones start next frame.
        for (size_t i = 0, count = entities.size(); i < count; i++) {
            Entity& entity = *entities[i];
            if (!entity.dead && entity.update) entity.update(entity, dt);
        }
        removeDead();
        audio.update(camera.position, glm::normalize(glm::cross(camera.target - camera.position, {0, 1, 0})));
        render();
    }
    running = true; // so that run can be called again
}

void Engine::runTick(const std::function<void(float)>& tick) {
    for (auto& entity : entities) {
        entity->previousPosition = entity->position;
        entity->previousRotation = entity->rotation;
    }
    animate();
    if (tick) tick(tickLength);
    for (size_t i = 0, count = entities.size(); i < count; i++) {
        Entity& entity = *entities[i];
        if (!entity.dead && entity.tick) entity.tick(entity, tickLength);
    }
    removeDead();
    physics.step(tickLength);
    removeDead();
}

void Engine::animate() {
    std::vector<std::string> passed;
    for (size_t i = 0, count = entities.size(); i < count; i++) {
        Entity& entity = *entities[i];
        if (entity.dead || entity.animation.layers.empty()) continue;
        if (entity.animation.model != entity.model.id) { // the model was swapped
            entity.animation = {};
            continue;
        }
        passed.clear();
        models[entity.model.id].skeleton.advance(entity.animation, tickLength, passed);
        entity.animation.rootMotion = entity.rotation * (entity.scale * entity.animation.rootMotion);
        for (const std::string& event : passed)
            if (!entity.dead && entity.onAnimation) entity.onAnimation(entity, event);
    }
}

const Skeleton& Engine::skeletonOf(Model model) const {
    if (model.id >= models.size() || models[model.id].skeleton.bones.empty())
        throw std::runtime_error("This model has no bones");
    return models[model.id].skeleton;
}

void Engine::play(Entity& entity, std::string_view clip, const PlayOptions& options) {
    if (!(options.speed >= 0)) throw std::runtime_error("Animation speed must be 0 or more");
    uint32_t id = skeletonOf(entity.model).findClip(clip);
    Animation& animation = entity.animation;
    if (animation.model != entity.model.id) animation = {.model = entity.model.id};
    std::vector<Animation::Layer>& layers = animation.layers;
    if (!layers.empty() && layers.back().clip == id && !animation.finished && !options.restart) return;
    float weight = layers.empty() || !(options.fade > 0) ? 1.f : 0.f;
    layers.push_back({.clip = id, .options = options, .weight = weight, .previousWeight = weight});
    animation.finished = false;
}

void Engine::addAnimationEvent(Model model, std::string_view clip, float seconds, std::string event) {
    uint32_t id = skeletonOf(model).findClip(clip);
    Skeleton::Clip& target = models[model.id].skeleton.clips[id];
    if (!(seconds >= 0 && seconds <= target.duration))
        throw std::runtime_error("The event " + event + " is outside of the animation " + target.name);
    auto later = std::ranges::upper_bound(target.events, double(seconds), {}, &Skeleton::Event::time);
    target.events.insert(later, {seconds, std::move(event)});
}

BoneTransform Engine::boneAt(const Entity& entity, std::string_view name, float fraction) const {
    const Skeleton& skeleton = skeletonOf(entity.model);
    int node = skeleton.findNode(name);
    // shortcut: works out the whole pose for one bone, keep poses per tick when many bones are read
    glm::mat4 matrix = transform(entity, fraction) * skeleton.pose(currentAnimation(entity), fraction)[node];
    glm::mat3 axes(glm::normalize(glm::vec3(matrix[0])), glm::normalize(glm::vec3(matrix[1])),
                   glm::normalize(glm::vec3(matrix[2])));
    return {matrix[3], glm::normalize(glm::quat_cast(axes))};
}

void Engine::removeDead() {
    physics.removeDead();
    std::erase_if(entities, [](auto& entity) { return entity->dead; });
}

void Engine::pollEvents() {
    std::ranges::fill(pressedKeys, false);
    pressedButtons = 0;
    mouseMotion = {};
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT) quit();
        if (event.type == SDL_EVENT_GAMEPAD_ADDED && !gamepad) gamepad = SDL_OpenGamepad(event.gdevice.which);
        if (event.type == SDL_EVENT_GAMEPAD_REMOVED && event.gdevice.which == SDL_GetGamepadID(gamepad)) {
            SDL_CloseGamepad(gamepad);
            int count = 0; // fall back to another one that is still plugged in
            SDL_JoystickID* ids = SDL_GetGamepads(&count);
            gamepad = count > 0 ? SDL_OpenGamepad(ids[0]) : nullptr;
            SDL_free(ids);
        }
        if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) pressedKeys[event.key.scancode] = true;
        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button < 32) pressedButtons |= 1u << event.button.button;
        if (event.type == SDL_EVENT_MOUSE_MOTION) mouseMotion += glm::vec2(event.motion.xrel, event.motion.yrel);
    }
}

// Entities moved in `update` are already exactly where they should be.
static bool smoothed(const Entity& entity) { return entity.tick || entity.collider.shape != Collider::None; }

glm::vec3 Engine::drawnPosition(const Entity& entity) const {
    return smoothed(entity) ? glm::mix(entity.previousPosition, entity.position, tickFraction) : entity.position;
}

glm::mat4 Engine::transform(const Entity& entity, float fraction) const {
    glm::vec3 position = entity.position;
    glm::quat rotation = entity.rotation;
    if (smoothed(entity)) {
        position = glm::mix(entity.previousPosition, position, fraction);
        rotation = glm::slerp(entity.previousRotation, rotation, fraction);
    }
    return glm::translate(glm::mat4(1), position) * glm::mat4_cast(rotation) * glm::scale(glm::mat4(1), entity.scale);
}

void Engine::render() {
    std::vector<MeshDraw> draws;
    std::vector<glm::mat4> bones;
    for (auto& entity : entities) {
        if (entity->model.id >= models.size()) continue;
        glm::mat4 place = transform(*entity, tickFraction);
        uint32_t firstBone = UINT32_MAX;
        const ModelData& model = models[entity->model.id];
        if (const Skeleton& skeleton = model.skeleton; !skeleton.bones.empty()) {
            firstBone = uint32_t(bones.size());
            std::vector<glm::mat4> pose = skeleton.pose(currentAnimation(*entity), tickFraction);
            for (const Skeleton::Bone& bone : skeleton.bones) bones.push_back(pose[bone.node] * bone.offset);
        }
        for (const Part& part : model.parts)
            draws.push_back({place, part.color * entity->color, part.mesh,
                             entity->texture.id ? entity->texture.id : part.texture.id, firstBone});
    }
    glm::vec2 size = glm::max(screenSize(), 1.f);
    glm::mat4 projection = glm::perspective(glm::radians(camera.fov), size.x / size.y, 0.1f, 1000.f);
    Globals globals{.viewProj = projection * glm::lookAt(camera.position, camera.target, glm::vec3(0, 1, 0)),
                    .sunDirection = glm::normalize(sunDirection),
                    .ambient = ambient,
                    .screen = {}};
    if (renderer->draw(globals, background, draws, bones, sprites, screenshotPath)) screenshotPath.clear();
}

Entity& Engine::spawn(Entity entity) {
    entity.previousPosition = entity.position;
    entity.previousRotation = entity.rotation;
    auto owned = std::make_unique<Entity>(std::move(entity)); // only kept if its collider is valid
    if (owned->collider.shape != Collider::None)
        physics.add(*owned, owned->model.id < models.size() ? &models[owned->model.id].geometry : nullptr);
    return *entities.emplace_back(std::move(owned));
}

void Engine::clear() {
    for (auto& entity : entities) entity->dead = true;
}

std::filesystem::path Engine::assetPath(const std::string& file) const {
    return std::filesystem::path(SDL_GetBasePath()) / "assets" / file;
}

Texture Engine::loadTexture(const std::string& file, bool pixelated) {
    if (!renderer) return {};
    std::string key = file + (pixelated ? "|pixelated" : "");
    if (auto it = textureCache.find(key); it != textureCache.end()) return it->second;
    std::string path = assetPath(file).string();
    SDL_Surface* surface = SDL_LoadSurface(path.c_str());
    if (!surface) throw std::runtime_error("Cannot load texture " + path + ": " + SDL_GetError());
    return textureCache[key] = uploadSurface(*renderer, surface, pixelated);
}

Sound Engine::loadSound(const std::string& file) {
    if (!renderer) return {};
    if (auto it = soundCache.find(file); it != soundCache.end()) return it->second;
    return soundCache[file] = audio.load(assetPath(file).string());
}

uint32_t Engine::uploadMesh(const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices,
                            Geometry& shape) {
    uint32_t first = uint32_t(shape.positions.size());
    for (const Vertex& vertex : vertices) shape.positions.push_back(vertex.position);
    for (uint32_t index : indices) shape.indices.push_back(first + index);
    return renderer ? renderer->createMesh(vertices, indices) : 0;
}

// shortcut: models without bones are flattened, keep their nodes when you need moving parts such as doors
Model Engine::loadModel(const std::string& file) {
    if (auto it = modelCache.find(file); it != modelCache.end()) return it->second;
    std::filesystem::path path = assetPath(file);
    Assimp::Importer importer;
    const aiScene* scene = importer.ReadFile(path.string(), 0);
    bool skinned = scene && std::ranges::any_of(std::span(scene->mMeshes, scene->mNumMeshes), &aiMesh::HasBones);
    // Joining vertices ignores their bones, which could tear a skinned mesh.
    if (scene)
        scene = importer.ApplyPostProcessing(
            aiProcess_Triangulate | aiProcess_GenSmoothNormals | aiProcess_FlipUVs |
            (skinned ? 0 : aiProcess_JoinIdenticalVertices | aiProcess_PreTransformVertices));
    if (!scene) throw std::runtime_error("Cannot load model " + path.string() + ": " + importer.GetErrorString());

    std::unordered_map<std::string, Texture> loaded; // several materials often share one texture
    auto materialTexture = [&](const aiMaterial& material) -> Texture {
        if (!renderer) return {};
        aiString name;
        if (material.GetTexture(aiTextureType_BASE_COLOR, 0, &name) != AI_SUCCESS &&
            material.GetTexture(aiTextureType_DIFFUSE, 0, &name) != AI_SUCCESS)
            return {};
        if (auto it = loaded.find(name.C_Str()); it != loaded.end()) return it->second;
        SDL_Surface* surface;
        if (const aiTexture* embedded = scene->GetEmbeddedTexture(name.C_Str())) {
            if (embedded->mHeight == 0) // a whole image file of mWidth bytes
                surface = SDL_LoadSurface_IO(SDL_IOFromConstMem(embedded->pcData, embedded->mWidth), true);
            else
                surface = SDL_CreateSurfaceFrom(int(embedded->mWidth), int(embedded->mHeight), SDL_PIXELFORMAT_BGRA32,
                                                embedded->pcData, int(embedded->mWidth) * 4);
        } else {
            surface = SDL_LoadSurface((path.parent_path() / name.C_Str()).string().c_str());
        }
        // shortcut: SDL reads PNG and BMP only, add SDL3_image when you need JPEG textures
        if (!surface) {
            SDL_Log("%s: texture %s not loaded, using white: %s", file.c_str(), name.C_Str(), SDL_GetError());
            return loaded[name.C_Str()] = {};
        }
        return loaded[name.C_Str()] = uploadSurface(*renderer, surface, false);
    };

    std::vector<SkinnedMesh> meshes;
    Skeleton skeleton;
    std::vector<glm::mat4> restPose;
    if (skinned) {
        skeleton = loadSkeleton(*scene, meshes);
        restPose = skeleton.pose({}, 1);
    } else {
        for (unsigned m = 0; m < scene->mNumMeshes; m++) meshes.push_back({scene->mMeshes[m], {}, {}});
    }
    ModelData model; // added only when complete, so a failed load leaves nothing behind
    for (const SkinnedMesh& source : meshes) {
        const aiMesh& mesh = *source.mesh;
        std::vector<uint32_t> indices;
        for (unsigned f = 0; f < mesh.mNumFaces; f++) {
            const aiFace& face = mesh.mFaces[f];
            if (face.mNumIndices == 3) indices.insert(indices.end(), face.mIndices, face.mIndices + 3);
        }
        if (indices.empty()) continue; // only points or lines
        std::vector<Vertex> vertices(mesh.mNumVertices);
        for (unsigned v = 0; v < mesh.mNumVertices; v++) {
            const aiVector3D& p = mesh.mVertices[v];
            const aiVector3D& n = mesh.mNormals[v];
            vertices[v] = {{p.x, p.y, p.z}, {n.x, n.y, n.z}, {0, 0}};
            if (mesh.HasTextureCoords(0)) vertices[v].uv = {mesh.mTextureCoords[0][v].x, mesh.mTextureCoords[0][v].y};
            if (skinned) {
                vertices[v].joints = source.joints[v];
                vertices[v].weights = source.weights[v];
            }
        }
        const aiMaterial& material = *scene->mMaterials[mesh.mMaterialIndex];
        aiColor4D color(1, 1, 1, 1);
        if (material.Get(AI_MATKEY_BASE_COLOR, color) != AI_SUCCESS) material.Get(AI_MATKEY_COLOR_DIFFUSE, color);
        size_t first = model.geometry.positions.size();
        model.parts.push_back({uploadMesh(vertices, indices, model.geometry), materialTexture(material),
                               {color.r, color.g, color.b, color.a}});
        for (size_t v = 0; skinned && v < vertices.size(); v++) { // colliders use the rest pose
            glm::vec3& position = model.geometry.positions[first + v];
            glm::vec4 rest{0};
            for (int i = 0; i < 4; i++) {
                const Skeleton::Bone& bone = skeleton.bones[vertices[v].joints[i]];
                rest += float(vertices[v].weights[i]) / 255.f * (restPose[bone.node] * bone.offset * glm::vec4(position, 1));
            }
            position = rest;
        }
    }
    model.skeleton = std::move(skeleton);
    models.push_back(std::move(model));
    return modelCache[file] = Model{uint32_t(models.size() - 1)};
}

void Engine::createPrimitives() {
    auto add = [&](const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices) {
        ModelData model;
        model.parts.push_back({.mesh = uploadMesh(vertices, indices, model.geometry), .texture = {}});
        models.push_back(std::move(model));
        return Model{uint32_t(models.size() - 1)};
    };
    // A 1x1 square facing `normal`, pushed `offset` along it.
    auto addFace = [](std::vector<Vertex>& vertices, std::vector<uint32_t>& indices, glm::vec3 normal, glm::vec3 up,
                      float offset) {
        glm::vec3 right = glm::cross(up, normal);
        uint32_t first = uint32_t(vertices.size());
        for (glm::vec2 uv : {glm::vec2(0, 0), glm::vec2(1, 0), glm::vec2(1, 1), glm::vec2(0, 1)})
            vertices.push_back({normal * offset + right * (uv.x - 0.5f) + up * (0.5f - uv.y), normal, uv});
        for (uint32_t i : {0, 2, 1, 0, 3, 2}) indices.push_back(first + i);
    };

    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    addFace(vertices, indices, {0, 1, 0}, {0, 0, -1}, 0);
    plane = add(vertices, indices);

    vertices.clear();
    indices.clear();
    for (float side : {-1.f, 1.f}) {
        addFace(vertices, indices, {side, 0, 0}, {0, 1, 0}, 0.5f);
        addFace(vertices, indices, {0, side, 0}, {0, 0, -side}, 0.5f);
        addFace(vertices, indices, {0, 0, side}, {0, 1, 0}, 0.5f);
    }
    cube = add(vertices, indices);

    vertices.clear();
    indices.clear();
    constexpr uint32_t rings = 16, segments = 32;
    for (uint32_t r = 0; r <= rings; r++) {
        for (uint32_t s = 0; s <= segments; s++) {
            glm::vec2 uv{float(s) / segments, float(r) / rings};
            float theta = uv.y * glm::pi<float>(), phi = uv.x * glm::two_pi<float>();
            glm::vec3 normal{glm::sin(theta) * glm::cos(phi), glm::cos(theta), -glm::sin(theta) * glm::sin(phi)};
            vertices.push_back({normal * 0.5f, normal, uv});
            if (r == rings || s == segments) continue;
            uint32_t a = r * (segments + 1) + s, b = a + segments + 1;
            indices.insert(indices.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
    }
    sphere = add(vertices, indices);
}

// SDL's built-in 8x8 debug font, drawn once into a 16x6 grid of the printable ASCII characters.
void Engine::createFont() {
    SDL_Surface* atlas = SDL_CreateSurface(16 * 8, 6 * 8, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer* painter = atlas ? SDL_CreateSoftwareRenderer(atlas) : nullptr;
    if (!painter) throw std::runtime_error(SDL_GetError());
    SDL_SetRenderDrawColor(painter, 255, 255, 255, 0);
    SDL_RenderClear(painter);
    SDL_SetRenderDrawColor(painter, 255, 255, 255, 255);
    for (int i = 0; i < 95; i++) {
        const char character[2]{char(' ' + i), 0};
        SDL_RenderDebugText(painter, float(i % 16 * 8), float(i / 16 * 8), character);
    }
    SDL_RenderPresent(painter);
    SDL_DestroyRenderer(painter);
    font = uploadSurface(*renderer, atlas, true);
}

void Engine::sprite(Texture texture, glm::vec2 position, glm::vec2 size, glm::vec4 color, float rotation,
                    glm::vec4 uv) {
    if (!renderer) return; // nothing would ever draw or clear them
    sprites.push_back({position, size, uv, color, texture.id, rotation});
}

void Engine::text(std::string_view text, glm::vec2 position, float size, glm::vec4 color) {
    glm::vec2 pen = position;
    for (char c : text) {
        if (c == '\n') {
            pen = {position.x, pen.y + size};
            continue;
        }
        int index = (c >= ' ' && c <= '~' ? c : '?') - ' ';
        glm::vec2 cell{index % 16 / 16.f, index / 16 / 6.f};
        if (c != ' ') sprite(font, pen, glm::vec2(size), color, 0, {cell, cell + glm::vec2(1 / 16.f, 1 / 6.f)});
        pen.x += size;
    }
}

glm::vec2 Engine::screenSize() const {
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(window, &width, &height);
    return {width, height};
}

bool Engine::keyDown(SDL_Scancode key) const { return SDL_GetKeyboardState(nullptr)[key]; }

bool Engine::mouseDown(int button) const {
    return SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_MASK(button);
}

glm::vec2 Engine::mousePosition() const {
    glm::vec2 position;
    SDL_GetMouseState(&position.x, &position.y);
    return position;
}

float Engine::gamepadAxis(SDL_GamepadAxis axis) const {
    constexpr float deadZone = 0.15f;
    float value = float(SDL_GetGamepadAxis(gamepad, axis)) / SDL_JOYSTICK_AXIS_MAX;
    float size = glm::clamp((glm::abs(value) - deadZone) / (1 - deadZone), 0.f, 1.f);
    return value < 0 ? -size : size;
}

void Engine::captureMouse(bool capture) { SDL_SetWindowRelativeMouseMode(window, capture); }
