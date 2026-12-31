// Checks the prediction and lag compensation helpers without a network.
#include "netcode.h"

#include <cstdio>
#include <cstdlib>

static void require(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAILED: %s\n", what);
    std::exit(1);
}
static bool near(double a, double b, double tolerance = 0.001) { return glm::abs(a - b) < tolerance; }

struct Input {
    uint32_t sequence = 0;
    glm::vec3 walk{0};
    bool jump = false;
};

static void checkInputHistory() {
    InputHistory<Input> history(4);
    for (uint32_t i = 1; i <= 5; i++) history.push({i});
    require(history.size() == 4 && history.begin()->sequence == 2, "a full history drops the oldest");
    history.acknowledge(3);
    require(history.size() == 2 && history.begin()->sequence == 4, "acknowledged inputs are dropped");
    history.acknowledge(1);
    require(history.size() == 2, "an old acknowledgement changes nothing");
    history.acknowledge(9);
    require(history.size() == 0, "everything can be acknowledged");
}

static void checkInputQueue() {
    InputQueue<Input> queue(4);
    require(queue.push({5}), "the first input is accepted");
    require(!queue.push({5}) && !queue.push({4}) && !queue.push({0}), "duplicates and old inputs are refused");
    require(queue.push({8}) && queue.push({9}) && queue.push({10}), "gaps are fine");
    require(!queue.push({11}) && queue.size() == 4, "a full queue refuses more");
    require(!queue.pop(), "nothing is allowed before the first tick");

    queue.startTick();
    require(queue.pop()->sequence == 5 && !queue.pop() && queue.lastUsed() == 5, "one input per tick, in order");
    require(queue.push({11}), "an input refused for space can be sent again");
    for (int i = 0; i < 3; i++) queue.startTick();
    require(queue.pop()->sequence == 8 && queue.pop()->sequence == 9 && queue.pop()->sequence == 10 && !queue.pop(),
            "ticks without input are caught up, and no more than that");
    require(!queue.push({10}), "a used input cannot come back");

    InputQueue<Input> flooded(16);
    uint32_t sequence = 0, used = 0;
    for (int tick = 0; tick < 600; tick++) {
        for (int i = 0; i < 3; i++)
            if (flooded.push({sequence + 1})) sequence++;
        flooded.startTick();
        while (flooded.pop()) used++;
    }
    require(used <= 606, "sending faster does not move faster");
}

static void checkPoses() {
    PoseHistory history(4);
    require(history.at(3).position.x == 0, "an empty history is safe");
    history.add(10, {{0, 0, 0}, glm::radians(170.f)});
    history.add(12, {{4, 0, 0}, glm::radians(-170.f)});
    require(near(history.at(11).position.x, 2) && near(history.at(10.5).position.x, 1), "positions blend");
    require(near(glm::abs(history.at(11).yaw), glm::radians(180.f)), "yaw turns the short way");
    require(history.at(1).position.x == 0 && history.at(99).position.x == 4, "outside, the nearest sample is used");
    history.add(11, {{50, 0, 0}});
    require(near(history.at(11).position.x, 2), "late samples are ignored");
    for (uint32_t i = 13; i < 16; i++) history.add(i, {{float(i), 0, 0}});
    require(history.at(0).position.x == 4, "the oldest sample is dropped");
    history.clear();
    history.add(16, {{7, 0, 0}});
    require(history.at(13).position.x == 7, "nothing is left from before a teleport");
}

static void checkClock() {
    SnapshotClock clock(6);
    double previous = 0, frame = 60 / 144.0, time = 1000;
    uint32_t sent = 0;
    for (int i = 0; i < 2000; i++, time += frame) {
        if (uint32_t tick = uint32_t(time) / 2 * 2; tick != sent) {
            sent = tick;
            if (tick % 10) clock.received(tick); // one in five is lost
        }
        clock.advance(frame);
        if (i > 1000) {
            require(near(time - clock.time(), 7.5, 1.5), "the clock stays behind by the delay");
            require(near(clock.time() - previous, frame, frame * 0.11), "the clock runs smoothly");
        }
        previous = clock.time();
    }
    for (int i = 0; i < 1000; i++) clock.advance(frame);
    require(clock.time() <= sent, "the clock never passes the newest snapshot");
}

// The same level twice: the server gets every input 12 ticks late, the client predicts.
static void checkPrediction() {
    constexpr int lag = 12;
    constexpr float dt = 1 / 60.f;
    Engine server({.headless = true}), client({.headless = true});
    auto build = [](Engine& engine) -> Entity& {
        auto solid = [&](glm::vec3 position, glm::vec3 size) {
            engine.spawn({.position = position, .scale = size, .collider = {.shape = Collider::Box}});
        };
        solid({0, -0.5f, 0}, {60, 1, 60});
        for (int i = 0; i < 4; i++) solid({3.f + float(i) * 0.5f, 0.15f + 0.3f * float(i), 0}, {0.5f, 0.3f, 4});
        return engine.spawn({.position = {0, 2, 0},
                             .collider = {.shape = Collider::Capsule, .motion = Collider::Character,
                                          .size = {0.8f, 1.8f, 0.8f}, .manual = true}});
    };
    Entity &real = build(server), &predicted = build(client);
    auto apply = [](Engine& engine, Entity& body, const Input& input) {
        body.velocity = {input.walk.x, body.velocity.y, input.walk.z};
        if (input.jump && body.grounded) body.velocity.y = 5;
        engine.physics.stepCharacter(body, dt);
    };
    struct State { glm::vec3 position, velocity; bool grounded; };
    InputHistory<Input> history;
    std::vector<State> past; // what the client predicted after each input
    std::vector<Input> sent;
    float highest = 0;
    for (uint32_t i = 1; i <= 400; i++) {
        if (i > lag) { // a snapshot from 12 ticks ago arrives: reset and replay
            const Input& input = sent[i - lag - 1];
            apply(server, real, input);
            require(glm::distance(real.position, past[input.sequence - 1].position) < 0.001f,
                    "the server ends up where the client predicted");
            history.acknowledge(input.sequence);
            predicted.position = real.position;
            predicted.velocity = real.velocity;
            predicted.grounded = real.grounded;
            for (const Input& again : history) apply(client, predicted, again);
            require(glm::distance(predicted.position, past.back().position) < 0.001f, "replaying gives the same place");
        }
        Input input{i, {glm::sin(float(i) * 0.02f) * 6, 0, 1}, i % 50 == 0};
        history.push(input);
        sent.push_back(input);
        apply(client, predicted, input);
        past.push_back({predicted.position, predicted.velocity, predicted.grounded});
        highest = glm::max(highest, predicted.position.y);
    }
    require(highest > 1.5f && predicted.position.z > 5, "the character really jumped and walked");
}

static void checkRewind() {
    Engine engine({.headless = true});
    Entity& bystander = engine.spawn({.position = {0, 5, 0},
                                      .collider = {.shape = Collider::Box, .motion = Collider::Dynamic}});
    Entity& target = engine.spawn({.collider = {.shape = Collider::Capsule, .motion = Collider::Character,
                                                .size = {0.8f, 1.8f, 0.8f}, .manual = true}});
    engine.physics.gravity = {};
    PoseHistory history;
    uint32_t tick = 0;
    auto shoot = [&](float x) { return engine.physics.raycast({x, 0, 10}, {x, 0, -10}).entity == &target; };
    for (; tick < 30; tick++) { // 0.1 per tick
        target.velocity = {6, 0, 0};
        engine.physics.stepCharacter(target, 1 / 60.f);
        history.add(tick, {target.position});
    }
    require(bystander.position.y == 5, "stepping a character moves nothing else");
    float now = target.position.x, before = history.at(tick - 11).position.x;
    require(near(now - before, 1, 0.01), "the target moved 1 in 10 ticks");
    require(shoot(now) && !shoot(before), "without rewinding, only the present is hit");
    {
        Rewind rewind(engine.physics);
        rewind.move(target, history.at(tick - 11).position);
        require(shoot(before) && !shoot(now), "rewound, the past is hit and the present is not");
    }
    require(target.position.x == now && shoot(now) && !shoot(before), "the target is back afterwards");

    engine.physics.place(target, {-20, 0, 0});
    require(shoot(-20) && !shoot(now), "queries see a placed entity at once");
    {
        Rewind rewind(engine.physics);
        rewind.move(target, {-30, 0, 0});
        rewind.move(target, {-40, 0, 0});
    }
    require(target.position.x == -20, "a body moved twice goes back to where it started");

    bool threw = false;
    try {
        engine.physics.stepCharacter(bystander, 1 / 60.f);
    } catch (const std::exception&) { threw = true; }
    require(threw, "only characters can be stepped alone");

    target.velocity = {60, 0, 0};
    int ticks = 0;
    engine.run({}, [&](float) {
        if (++ticks == 3) engine.quit();
    });
    require(target.position.x == -20, "manual characters wait for stepCharacter");
}

int main() {
    checkInputHistory();
    checkInputQueue();
    checkPoses();
    checkClock();
    checkPrediction();
    checkRewind();
    std::puts("netcode test passed");
}
