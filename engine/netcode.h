#pragma once
// Helpers for fast multiplayer games with a server in charge. They only keep data: you send the messages with Net.
//
// Client: send an input every tick, apply it at once and keep it in an InputHistory. When a snapshot arrives, reset
//         your own character to it and replay the inputs the server had not used yet (Physics::stepCharacter).
//         Draw everyone else from a PoseHistory at SnapshotClock::time(), slightly in the past.
// Server: put arriving inputs in an InputQueue and take them out in tick. Keep a PoseHistory per player, and use
//         Rewind to check a shot against what the shooter saw.
#include "engine.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

// Client: inputs the server has not confirmed yet. Input needs a `uint32_t sequence` that counts up from 1.
template <class Input> class InputHistory {
public:
    explicit InputHistory(size_t capacity = 120) : capacity(capacity) {}
    void push(const Input& input) {
        if (inputs.size() == capacity) inputs.pop_front(); // the server has been silent for long
        inputs.push_back(input);
    }
    void acknowledge(uint32_t sequence) { // the last one the server used
        while (!inputs.empty() && inputs.front().sequence <= sequence) inputs.pop_front();
    }
    size_t size() const { return inputs.size(); }
    auto begin() const { return inputs.begin(); } // oldest first
    auto end() const { return inputs.end(); }

private:
    size_t capacity;
    std::deque<Input> inputs;
};

// Server: one client's inputs, in order. Each tick allows one input, and ticks without one are saved up, so a client
// can catch up after a network hiccup but cannot move faster than time passes.
template <class Input> class InputQueue {
public:
    explicit InputQueue(size_t capacity = 16) : capacity(capacity) {}
    bool push(const Input& input) { // false if it is old, a duplicate, or the queue is full
        if (input.sequence <= newest || inputs.size() == capacity) return false;
        newest = input.sequence;
        inputs.push_back(input);
        return true;
    }
    void startTick() { // call once per tick, then pop until empty
        // 1% extra, or the delay would grow for clients whose clock runs slightly fast.
        allowance = std::min(allowance + 1.01, double(capacity));
    }
    std::optional<Input> pop() {
        if (inputs.empty() || allowance < 1) return {};
        allowance -= 1;
        Input input = inputs.front();
        inputs.pop_front();
        used = input.sequence;
        return input;
    }
    uint32_t lastUsed() const { return used; } // put this in the client's snapshot
    size_t size() const { return inputs.size(); }

private:
    size_t capacity;
    std::deque<Input> inputs;
    uint32_t newest = 0, used = 0;
    double allowance = 0;
};

struct Pose {
    glm::vec3 position{0};
    float yaw = 0; // radians
};

// Where one entity was on recent ticks. The default keeps about 250 ms of 60 ticks per second.
class PoseHistory {
public:
    explicit PoseHistory(size_t capacity = 16) : capacity(capacity) {}
    void add(uint32_t tick, const Pose& pose) { // older ticks than the newest are ignored
        if (!samples.empty() && tick <= samples.back().first) return;
        if (samples.size() == capacity) samples.pop_front();
        samples.emplace_back(tick, pose);
    }
    void clear() { samples.clear(); } // call on a teleport, or it blends between the two places
    bool empty() const { return samples.empty(); }
    // Blends between the samples around `tick`. Outside of them, gives the oldest or newest.
    Pose at(double tick) const {
        if (samples.empty()) return {};
        auto after = std::ranges::find_if(samples, [&](const auto& sample) { return sample.first >= tick; });
        if (after == samples.end()) return samples.back().second;
        if (after == samples.begin()) return after->second;
        const auto& [firstTick, first] = *std::prev(after);
        const auto& [secondTick, second] = *after;
        float t = float((tick - firstTick) / (secondTick - firstTick));
        float turn = std::remainder(second.yaw - first.yaw, glm::radians(360.f)); // the short way round
        return {glm::mix(first.position, second.position, t), first.yaw + turn * t};
    }

private:
    size_t capacity;
    std::deque<std::pair<uint32_t, Pose>> samples;
};

// Client: the moment, in server ticks, at which to draw other players. It stays `delay` ticks behind the newest
// snapshot, so there is nearly always a later one to move towards. Use two or three snapshot intervals.
class SnapshotClock {
public:
    explicit SnapshotClock(double delay) : delay(delay) {}
    void received(uint32_t tick) { latest = std::max(latest, double(tick)); }
    void advance(double ticks) { // every frame, with the time that passed
        double behind = latest - delay - now;
        if (behind > delay * 4) now += behind; // first snapshot, or after a long stall
        else now += ticks * (1 + glm::clamp(behind * 0.05, -0.1, 0.1)); // run slightly fast or slow to stay in step
        now = std::min(now, latest);
    }
    double time() const { return now; }

private:
    double delay, latest = 0, now = 0;
};

// Server: moves bodies into the past for raycasts, and puts them back when it goes out of scope.
//     { Rewind rewind(engine.physics); rewind.move(body, history.at(tick).position); hit = engine.physics.raycast(...); }
// Change the world (damage, respawns) only after it is gone.
class Rewind {
public:
    explicit Rewind(Physics& physics) : physics(physics) {}
    Rewind(const Rewind&) = delete;
    Rewind& operator=(const Rewind&) = delete;
    ~Rewind() {
        // Newest first, so that a body moved twice ends up where it started.
        for (; !moved.empty(); moved.pop_back()) physics.place(*moved.back().first, moved.back().second);
    }
    void move(Entity& body, glm::vec3 position) {
        moved.emplace_back(&body, body.position);
        physics.place(body, position);
    }

private:
    Physics& physics;
    std::vector<std::pair<Entity*, glm::vec3>> moved;
};
