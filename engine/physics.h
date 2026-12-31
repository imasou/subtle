#pragma once
// Rigid bodies, characters and queries. Reached through engine.physics; bodies are made from Entity::collider.
#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <vector>

struct Entity;

struct Collider {
    enum Shape { None, Box, Sphere, Capsule, Mesh };
    enum Motion {
        Static,    // never moves by itself
        Kinematic, // you move it in tick, and it pushes others
        Dynamic,   // physics moves it; set velocity to push it
        Character, // walks: set velocity in tick, read grounded. Handles gravity, slopes and stairs
    };
    Shape shape = None; // Mesh is the entity's model, and is for Static entities only
    Motion motion = Static;
    // Full size, multiplied by the entity's scale. The default fits the built-in shapes.
    // Sphere: x is the diameter. Capsule: x is the diameter, y the total height.
    glm::vec3 size{1};
    // sensor, friction and bounce do nothing on a Character.
    bool sensor = false; // reports contacts but lets everything through
    float mass = 0;      // kg, 0 works it out from the size
    float friction = 0.5f;
    float bounce = 0;
    bool manual = false; // Character only: moves when you call Physics::stepCharacter, not by itself every tick
};

struct RayHit {
    Entity* entity = nullptr; // null when nothing was hit
    glm::vec3 point{0}, normal{0};
    float distance = 0;
    explicit operator bool() const { return entity; }
};

struct Geometry { // triangles of a model, for Mesh colliders
    std::vector<glm::vec3> positions;
    std::vector<uint32_t> indices;
};

class Physics {
public:
    Physics();
    ~Physics();

    glm::vec3 gravity{0, -9.81f, 0};

    // Both skip sensors.
    RayHit raycast(glm::vec3 from, glm::vec3 to, const Entity* ignore = nullptr) const;
    std::vector<Entity*> overlapSphere(glm::vec3 center, float radius, const Entity* ignore = nullptr) const;

    // Moves one Character at once by its velocity and gravity, and updates position, velocity and grounded. Nothing
    // else moves, so a client can replay its inputs: set those three to the server's values, then step once per input.
    void stepCharacter(Entity& character, float dt);
    // Teleports at once. Setting entity.position works too, but queries only notice that after the next step.
    // Set entity.previousPosition as well, or it is drawn sliding there for one tick.
    void place(Entity& entity, glm::vec3 position);

private:
    friend class Engine;
    void add(Entity& entity, const Geometry* geometry);
    void removeDead();
    void step(float dt);

    struct World;
    std::unique_ptr<World> world;
};
