#include "animation.h"

#include <assimp/scene.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <stdexcept>
#include <unordered_map>

namespace {

glm::vec3 toGlm(const aiVector3D& v) { return {v.x, v.y, v.z}; }
glm::quat toGlm(const aiQuaternion& q) { return glm::normalize(glm::quat(q.w, q.x, q.y, q.z)); }
glm::mat4 toGlm(const aiMatrix4x4& m) { return glm::transpose(glm::make_mat4(&m.a1)); }

glm::vec3 blend(const glm::vec3& a, const glm::vec3& b, float t) { return glm::mix(a, b, t); }
glm::quat blend(const glm::quat& a, const glm::quat& b, float t) { return glm::slerp(a, b, t); }

template <class T> void sampleKeys(const std::vector<Skeleton::Key<T>>& keys, double time, T& value) {
    if (keys.empty()) return; // keeps the rest pose
    auto after = std::ranges::upper_bound(keys, time, {}, &Skeleton::Key<T>::time);
    if (after == keys.begin()) value = keys.front().value;
    else if (after == keys.end()) value = keys.back().value;
    else {
        const auto& before = *std::prev(after);
        value = blend(before.value, after->value, float((time - before.time) / (after->time - before.time)));
    }
}

double timeInClip(const Skeleton::Clip& clip, double time, bool loop) {
    return loop && clip.duration > 0 ? std::fmod(time, clip.duration) : std::min(time, clip.duration);
}

} // namespace

glm::mat4 Skeleton::Transform::matrix() const {
    return glm::translate(glm::mat4(1), position) * glm::mat4_cast(rotation) * glm::scale(glm::mat4(1), scale);
}

uint32_t Skeleton::findClip(std::string_view name) const {
    auto clip = std::ranges::find(clips, name, &Clip::name);
    if (clip != clips.end()) return uint32_t(clip - clips.begin());
    std::string known;
    for (const Clip& other : clips) known += (known.empty() ? "" : ", ") + other.name;
    throw std::runtime_error("The model has no animation " + std::string(name) + ". It has: " +
                             (known.empty() ? "none" : known));
}

int Skeleton::findNode(std::string_view name) const {
    auto node = std::ranges::find(nodes, name, &Node::name);
    if (node == nodes.end()) throw std::runtime_error("The model has no bone " + std::string(name));
    return int(node - nodes.begin());
}

std::vector<Skeleton::Transform> Skeleton::sample(const Clip& clip, double time) const {
    std::vector<Transform> result;
    for (const Node& node : nodes) result.push_back(node.rest);
    for (const Track& track : clip.tracks) {
        sampleKeys(track.positions, time, result[track.node].position);
        sampleKeys(track.rotations, time, result[track.node].rotation);
        sampleKeys(track.scales, time, result[track.node].scale);
    }
    return result;
}

glm::vec3 Skeleton::rootPosition(const Clip& clip, double time) const {
    std::vector<Transform> local = sample(clip, time);
    glm::vec4 position{0, 0, 0, 1};
    for (int node = root; node >= 0; node = nodes[node].parent) position = local[node].matrix() * position;
    return position;
}

void Skeleton::advance(Animation& animation, float dt, std::vector<std::string>& passed) const {
    animation.rootMotion = {};
    for (Animation::Layer& layer : animation.layers) {
        const Clip& clip = clips[layer.clip];
        const PlayOptions& options = layer.options;
        layer.previousTime = layer.time;
        layer.previousWeight = layer.weight;
        layer.time += double(dt) * options.speed;
        if (!options.loop) layer.time = std::min(layer.time, clip.duration);
        if (layer.weight < 1) layer.weight = std::min(layer.weight + dt / options.fade, 1.f);

        glm::vec3 moved{0};
        if (options.rootMotion) {
            moved = rootPosition(clip, timeInClip(clip, layer.time, options.loop)) -
                    rootPosition(clip, timeInClip(clip, layer.previousTime, options.loop));
            if (options.loop && clip.duration > 0) {
                double loops = std::floor(layer.time / clip.duration) - std::floor(layer.previousTime / clip.duration);
                moved += float(loops) * (rootPosition(clip, clip.duration) - rootPosition(clip, 0));
            }
            moved.y = 0; // jumps and bobbing stay in the pose
        }
        animation.rootMotion = glm::mix(animation.rootMotion, moved, layer.weight);
    }
    // Once a layer covers everything, the ones below it are not needed. The previous weight still is, for drawing.
    while (animation.layers.size() > 1 && std::ranges::any_of(animation.layers.begin() + 1, animation.layers.end(),
                                                              [](auto& layer) { return layer.previousWeight >= 1; }))
        animation.layers.erase(animation.layers.begin());
    if (animation.layers.empty()) return;

    // Only the newest clip has events: an attack that is being faded out should not hit any more.
    const Animation::Layer& layer = animation.layers.back();
    const Clip& clip = clips[layer.clip];
    animation.finished = !layer.options.loop && layer.time >= clip.duration;
    if (layer.time <= layer.previousTime) return;
    bool loop = layer.options.loop && clip.duration > 0;
    for (double start = loop ? std::floor(layer.previousTime / clip.duration) * clip.duration : 0; start <= layer.time;
         start += clip.duration) {
        for (const Event& event : clip.events) {
            double time = start + event.time;
            // An event at 0 belongs to the first tick.
            if (time <= layer.time && (time > layer.previousTime || layer.previousTime == 0))
                passed.push_back(event.name);
        }
        if (!loop) break;
    }
}

std::vector<glm::mat4> Skeleton::pose(const Animation& animation, float fraction) const {
    std::vector<Transform> local;
    for (const Animation::Layer& layer : animation.layers) {
        const Clip& clip = clips[layer.clip];
        double time = glm::mix(layer.previousTime, layer.time, double(fraction));
        std::vector<Transform> next = sample(clip, timeInClip(clip, time, layer.options.loop));
        if (layer.options.rootMotion && root >= 0) { // hold the root where the clip starts, except for its height
            glm::mat4 parent{1};
            for (int node = nodes[root].parent; node >= 0; node = nodes[node].parent)
                parent = next[node].matrix() * parent;
            glm::vec3 held = rootPosition(clip, 0);
            held.y = (parent * glm::vec4(next[root].position, 1)).y;
            next[root].position = glm::inverse(parent) * glm::vec4(held, 1);
        }
        if (local.empty()) {
            local = std::move(next);
            continue;
        }
        float weight = glm::mix(layer.previousWeight, layer.weight, fraction);
        for (size_t i = 0; i < local.size(); i++) {
            local[i].position = glm::mix(local[i].position, next[i].position, weight);
            local[i].rotation = glm::slerp(local[i].rotation, next[i].rotation, weight);
            local[i].scale = glm::mix(local[i].scale, next[i].scale, weight);
        }
    }
    std::vector<glm::mat4> result;
    for (size_t i = 0; i < nodes.size(); i++) {
        glm::mat4 matrix = (local.empty() ? nodes[i].rest : local[i]).matrix();
        result.push_back(nodes[i].parent < 0 ? matrix : result[nodes[i].parent] * matrix);
    }
    return result;
}

Skeleton loadSkeleton(const aiScene& scene, std::vector<SkinnedMesh>& meshes) {
    Skeleton skeleton;
    std::unordered_map<std::string, int> nodeIndex;
    std::vector<const aiNode*> sources;
    std::function<void(const aiNode&, int)> addNode = [&](const aiNode& node, int parent) {
        aiVector3D position, scale;
        aiQuaternion rotation;
        node.mTransformation.Decompose(scale, rotation, position);
        int index = int(skeleton.nodes.size());
        skeleton.nodes.push_back({node.mName.C_Str(), parent, {toGlm(position), toGlm(rotation), toGlm(scale)}});
        nodeIndex.emplace(node.mName.C_Str(), index);
        sources.push_back(&node);
        for (unsigned i = 0; i < node.mNumChildren; i++) addNode(*node.mChildren[i], index);
    };
    addNode(*scene.mRootNode, -1);

    auto addBone = [&](const Skeleton::Bone& bone) {
        auto found = std::ranges::find(skeleton.bones, bone); // meshes usually share them
        // shortcut: vertices store bones in 8 bits, use 16 when a model really needs more
        if (found == skeleton.bones.end() && skeleton.bones.size() == 256)
            throw std::runtime_error("A model can have 256 bones at most");
        if (found == skeleton.bones.end()) found = skeleton.bones.insert(found, bone);
        return uint8_t(found - skeleton.bones.begin());
    };
    std::vector<bool> done(scene.mNumMeshes);
    for (size_t n = 0; n < sources.size(); n++) {
        for (unsigned m = 0; m < sources[n]->mNumMeshes; m++) {
            unsigned id = sources[n]->mMeshes[m];
            const aiMesh& mesh = *scene.mMeshes[id];
            if (mesh.HasBones() && done[id]) continue; // its bones place it, not the node
            done[id] = true;

            std::vector<std::array<std::pair<float, uint8_t>, 4>> influences(mesh.mNumVertices);
            for (unsigned b = 0; b < mesh.mNumBones; b++) {
                const aiBone& bone = *mesh.mBones[b];
                auto node = nodeIndex.find(bone.mName.C_Str());
                if (node == nodeIndex.end())
                    throw std::runtime_error(std::string("Bone without a node: ") + bone.mName.C_Str());
                uint8_t index = addBone({node->second, toGlm(bone.mOffsetMatrix)});
                skeleton.root = skeleton.root < 0 ? node->second : std::min(skeleton.root, node->second);
                for (unsigned w = 0; w < bone.mNumWeights; w++) {
                    auto& four = influences[bone.mWeights[w].mVertexId];
                    auto smallest = std::ranges::min_element(four); // keeps the four strongest
                    if (bone.mWeights[w].mWeight > smallest->first) *smallest = {bone.mWeights[w].mWeight, index};
                }
            }
            SkinnedMesh skinned{&mesh, {}, {}};
            for (auto& four : influences) {
                std::ranges::sort(four, std::greater{});
                float sum = 0;
                for (auto& [weight, bone] : four) sum += weight;
                if (sum <= 0) {
                    four[0] = {1.f, addBone({int(n), glm::mat4(1)})};
                    sum = 1;
                }
                glm::u8vec4 joints{0}, weights{0};
                int left = 255; // the strongest gets what rounding leaves, so that they add up to exactly 1
                for (int i = 3; i > 0; i--) {
                    joints[i] = four[i].second;
                    weights[i] = uint8_t(std::lround(four[i].first / sum * 255));
                    left -= weights[i];
                }
                joints[0] = four[0].second;
                weights[0] = uint8_t(left);
                skinned.joints.push_back(joints);
                skinned.weights.push_back(weights);
            }
            meshes.push_back(std::move(skinned));
        }
    }

    for (unsigned a = 0; a < scene.mNumAnimations; a++) {
        const aiAnimation& source = *scene.mAnimations[a];
        double second = source.mTicksPerSecond > 0 ? source.mTicksPerSecond : 25;
        Skeleton::Clip clip{source.mName.C_Str(), source.mDuration / second, {}, {}};
        for (unsigned c = 0; c < source.mNumChannels; c++) {
            const aiNodeAnim& channel = *source.mChannels[c];
            auto node = nodeIndex.find(channel.mNodeName.C_Str());
            if (node == nodeIndex.end()) continue;
            Skeleton::Track track{node->second, {}, {}, {}};
            auto copy = [&](auto& keys, const auto* from, unsigned count) {
                for (unsigned k = 0; k < count; k++) keys.push_back({from[k].mTime / second, toGlm(from[k].mValue)});
            };
            copy(track.positions, channel.mPositionKeys, channel.mNumPositionKeys);
            copy(track.rotations, channel.mRotationKeys, channel.mNumRotationKeys);
            copy(track.scales, channel.mScalingKeys, channel.mNumScalingKeys);
            clip.tracks.push_back(std::move(track));
        }
        skeleton.clips.push_back(std::move(clip));
    }
    return skeleton;
}
