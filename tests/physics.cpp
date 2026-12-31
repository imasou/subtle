// Runs a small physics scene without a window and checks where everything ends up.
#include "engine.h"

#include <cstdio>
#include <cstdlib>

static void require(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAILED: %s\n", what);
    std::exit(1);
}
static bool near(float a, float b, float tolerance = 0.06f) { return glm::abs(a - b) < tolerance; }

// Resting bodies are asleep, and must still notice when what they rest on changes.
static void checkWaking() {
    enum Change { Removed, Moved, Placed, Gravity };
    for (Change change : {Removed, Moved, Placed, Gravity}) {
        Engine engine({.headless = true});
        Entity& floor = engine.spawn(
            {.position = {0, -0.5f, 0}, .scale = {10, 1, 10}, .collider = {.shape = Collider::Box}});
        Entity& box = engine.spawn(
            {.position = {0, 0.5f, 0}, .collider = {.shape = Collider::Box, .motion = Collider::Dynamic}});
        int ticks = 0;
        engine.run({}, [&](float) {
            if (++ticks == 150) {
                require(near(box.position.y, 0.5f), "the box rests");
                if (change == Removed) floor.dead = true;
                if (change == Moved) floor.position.y = -5;
                if (change == Placed) engine.physics.place(floor, {0, -5, 0});
                if (change == Gravity) engine.physics.gravity = {0, 9.81f, 0};
            }
            if (ticks == 210) engine.quit();
        });
        require(change == Gravity ? box.position.y > 1.5f : box.position.y < -0.5f, "a sleeping box wakes up");
    }
}

// What reports contacts, and that crossing from one triangle of a mesh to the next is not a new contact.
static void checkContacts() {
    Engine engine({.headless = true});
    int ball = 0, walking = 0, sensed = 0;
    engine.spawn({.scale = glm::vec3(20), .model = engine.plane, .collider = {.shape = Collider::Mesh}});
    Entity& roller = engine.spawn({.position = {-4, 0.5f, 1},
                                   .collider = {.shape = Collider::Sphere, .motion = Collider::Dynamic},
                                   .onContact = [&](Entity&, Entity&) { ball++; }});
    roller.velocity = {6, 0, 0};
    engine.spawn({.position = {3, 1, -5}, .collider = {.shape = Collider::Box}});
    engine.spawn({.position = {0, 0.9f, -5},
                  .collider = {.shape = Collider::Capsule, .motion = Collider::Character, .size = {0.6f, 1.8f, 0.6f}},
                  .tick = [](Entity& self, float) { self.velocity = {3, self.velocity.y, 0}; },
                  .onContact = [&](Entity&, Entity&) { walking++; }});
    engine.spawn({.position = {5, 1, 5},
                  .collider = {.shape = Collider::Box, .motion = Collider::Kinematic},
                  .onContact = [&](Entity&, Entity&) { sensed++; }});
    engine.spawn({.position = {5, 1, 5}, .collider = {.shape = Collider::Box, .sensor = true}});
    int ticks = 0;
    engine.run({}, [&](float) {
        if (++ticks == 90) engine.quit();
    });
    require(roller.position.x > 1, "the ball rolled across both triangles");
    require(ball == 1, "one contact with a whole mesh");
    require(walking == 0, "a character does not report a wall");
    require(sensed == 1, "a kinematic body reports a sensor");
}

int main() {
    checkWaking();
    checkContacts();
    Engine engine({.headless = true});
    auto solid = [&](glm::vec3 position, glm::vec3 size) -> Entity& {
        return engine.spawn({.position = position, .scale = size, .collider = {.shape = Collider::Box}});
    };
    auto walker = [&](glm::vec3 position, glm::vec3 walk) -> Entity& {
        return engine.spawn({
            .position = position,
            .collider = {.shape = Collider::Capsule, .motion = Collider::Character, .size = {0.6f, 1.8f, 0.6f}},
            .tick = [walk](Entity& self, float) { self.velocity = {walk.x, self.velocity.y, walk.z}; },
        });
    };
    solid({0, -0.5f, 0}, {100, 1, 100});

    Entity& box = engine.spawn(
        {.position = {0, 3, 0}, .collider = {.shape = Collider::Box, .motion = Collider::Dynamic}});

    solid({14, 2, 0}, {1, 4, 4}); // its near face is at x = 13.5
    Entity& blocked = walker({10, 1, 0}, {4, 0, 0});

    for (int i = 0; i < 4; i++) solid({11.f + float(i) * 0.5f, 0.15f + 0.3f * float(i), 10}, {0.5f, 0.3f, 4});
    solid({16, 0.6f, 10}, {7, 1.2f, 4});
    Entity& climber = walker({8, 1, 10}, {3, 0, 0});

    Entity& jumper = walker({0, 1, 20}, {});
    bool jumped = false;
    float highest = 0;

    Entity& platform = engine.spawn({
        .position = {0, 0.1f, 30},
        .scale = {3, 0.2f, 3},
        .collider = {.shape = Collider::Box, .motion = Collider::Kinematic},
        .tick = [](Entity& self, float dt) { self.position.x += dt; },
    });
    Entity& rider = walker({0, 1.2f, 30}, {});

    int touches = 0;
    Entity* toucher = nullptr;
    Entity& sensor = engine.spawn({.position = {11, 1, 0},
                                   .collider = {.shape = Collider::Sphere, .sensor = true},
                                   .onContact = [&](Entity&, Entity& other) { touches++; toucher = &other; }});

    // The plane model as a triangle mesh, with a ball dropped on it.
    Entity& floor = engine.spawn({.position = {-20, 2, 0}, .scale = glm::vec3(5), .model = engine.plane,
                                  .collider = {.shape = Collider::Mesh}});
    Entity& ball = engine.spawn({.position = {-20, 4, 0},
                                 .collider = {.shape = Collider::Sphere, .motion = Collider::Dynamic, .mass = 5}});

    int ticks = 0;
    engine.run({}, [&](float) {
        ticks++;
        if (jumper.grounded && !jumped && ticks > 30) {
            jumper.velocity.y = 5;
            jumped = true;
        }
        highest = glm::max(highest, jumper.position.y);

        if (ticks == 150) {
            require(near(box.position.y, 0.5f), "box rests on the floor");
            require(near(blocked.position.x, 13.2f, 0.1f), "wall stops the character");
            require(climber.position.y > 2 && climber.position.x > 13, "character climbs stairs");
            require(jumped && near(highest, 0.92f + 25 / (2 * 9.81f), 0.15f), "jump height matches v^2/2g");
            require(jumper.grounded && near(jumper.position.y, 0.92f), "jumper has landed");
            require(near(rider.position.x, platform.position.x, 0.2f), "platform carries rider after its short fall");
            require(touches == 1 && toucher == &blocked, "sensor reports the character once");
            require(near(ball.position.y, 2.5f), "ball rests on the mesh");

            RayHit hit = engine.physics.raycast({0, 10, 0}, {0, -10, 0});
            require(hit && hit.entity == &box && near(hit.distance, 9) && near(hit.normal.y, 1), "ray hits the box");
            require(engine.physics.raycast({0, 10, 0}, {0, -10, 0}, &box).entity != &box, "ray ignores the box");
            require(!engine.physics.raycast({0, 10, 0}, {0, 5, 0}), "short ray hits nothing");
            require(engine.physics.raycast({0, 1, 20}, {0, 1, 18.f}, &jumper).entity == nullptr, "ray ignores a character");
            require(engine.physics.raycast({0, 1, 22}, {0, 1, 18}).entity == &jumper, "ray hits a character");
            require(!engine.physics.raycast({11, 1, 1}, {11, 1, 0}), "ray passes through sensors");
            auto near_box = engine.physics.overlapSphere({0, 1, 0}, 0.4f);
            require(near_box.size() == 1 && near_box[0] == &box, "overlap finds the box only");

            box.position = {0, 5, 0}; // teleport
            box.velocity = {0, 2, 0};
            ball.dead = sensor.dead = floor.dead = true;
        }
        if (ticks == 152) {
            require(box.position.y > 5, "teleport and new velocity are used");
            require(!engine.physics.raycast({-20, 10, 0}, {-20, 1, 0}), "dead entities leave the physics world");
            bool threw = false;
            try {
                engine.spawn({.model = engine.cube, .collider = {.shape = Collider::Mesh, .motion = Collider::Dynamic}});
            } catch (const std::exception&) { threw = true; }
            require(threw, "moving meshes are refused");
            engine.quit();
        }
    });
    std::puts("physics test passed");
}
