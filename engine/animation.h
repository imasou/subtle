#pragma once
// Skeletons and animation clips. Play them with Engine::play; the engine moves them along every tick, on servers too.
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct aiMesh;
struct aiScene;

struct PlayOptions {
    bool loop = true;
    float fade = 0.2f; // seconds to blend over from what was playing
    float speed = 1;   // 0 or more
    // Takes the walking distance out of the clip and puts it in Animation::rootMotion.
    bool rootMotion = false;
    bool restart = false; // start over if this clip is already playing
};

// What an entity is playing. Read it, but change it with Engine::play.
struct Animation {
    bool finished = false; // the newest clip does not loop and has reached its end
    // How far the clips move the entity this tick, along the ground and in world space. Use it in tick:
    //     self.velocity.x = self.animation.rootMotion.x / dt; and the same for z
    glm::vec3 rootMotion{0};

    struct Layer {
        uint32_t clip;
        PlayOptions options;
        double time = 0, previousTime = 0; // seconds, keeps counting when the clip loops
        float weight = 1, previousWeight = 1;
    };
    std::vector<Layer> layers; // oldest first, each blended over the ones before it
    uint32_t model = UINT32_MAX;
};

struct BoneTransform { // in the world
    glm::vec3 position{0};
    glm::quat rotation = glm::identity<glm::quat>();
};

// The rest is for the engine.

struct Skeleton { // empty for models without bones
    struct Transform {
        glm::vec3 position{0};
        glm::quat rotation = glm::identity<glm::quat>();
        glm::vec3 scale{1};
        glm::mat4 matrix() const;
    };
    struct Node {
        std::string name;
        int parent; // -1 for the first. Parents come before their children
        Transform rest;
    };
    struct Bone { // what vertices refer to
        int node;
        glm::mat4 offset; // from the mesh to the node
        bool operator==(const Bone&) const = default;
    };
    template <class T> struct Key {
        double time;
        T value;
    };
    struct Track {
        int node;
        std::vector<Key<glm::vec3>> positions, scales;
        std::vector<Key<glm::quat>> rotations;
    };
    struct Event {
        double time;
        std::string name;
    };
    struct Clip {
        std::string name;
        double duration;
        std::vector<Track> tracks;
        std::vector<Event> events; // by time
    };
    std::vector<Node> nodes;
    std::vector<Bone> bones;
    std::vector<Clip> clips;
    int root = -1; // the topmost bone, which carries the root motion

    uint32_t findClip(std::string_view name) const; // throws if there is none
    int findNode(std::string_view name) const;      // throws if there is none
    // Moves one tick ahead, and adds the names of the events that were passed. The root motion is in model space.
    void advance(Animation& animation, float dt, std::vector<std::string>& passed) const;
    // Where each node is in the model. `fraction` is how far between the last two ticks.
    std::vector<glm::mat4> pose(const Animation& animation, float fraction) const;

private:
    std::vector<Transform> sample(const Clip& clip, double time) const;
    glm::vec3 rootPosition(const Clip& clip, double time) const;
};

struct SkinnedMesh {
    const aiMesh* mesh;
    std::vector<glm::u8vec4> joints, weights; // per vertex, empty without a skeleton
};
// Lists every mesh to draw. A mesh without bones follows the node it hangs on.
Skeleton loadSkeleton(const aiScene& scene, std::vector<SkinnedMesh>& meshes);
