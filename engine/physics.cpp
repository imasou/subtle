#include <Jolt/Jolt.h> // must come before other Jolt headers

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include "engine.h"

#include <SDL3/SDL_log.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace {

// shortcut: fixed limits, raise them for levels with more moving objects than this
constexpr unsigned maxBodies = 16384, maxBodyPairs = 16384, maxContacts = 8192;

enum Layer : JPH::ObjectLayer { StaticLayer, MovingLayer, SensorLayer, layerCount };

bool collides(unsigned a, unsigned b) { return a == MovingLayer || b == MovingLayer; }

struct BroadLayers final : JPH::BroadPhaseLayerInterface {
    JPH::uint GetNumBroadPhaseLayers() const override { return layerCount; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        return JPH::BroadPhaseLayer(JPH::BroadPhaseLayer::Type(layer));
    }
};
struct BroadFilter final : JPH::ObjectVsBroadPhaseLayerFilter {
    bool ShouldCollide(JPH::ObjectLayer a, JPH::BroadPhaseLayer b) const override {
        return collides(a, JPH::BroadPhaseLayer::Type(b));
    }
};
struct PairFilter final : JPH::ObjectLayerPairFilter {
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override { return collides(a, b); }
};

struct QueryFilter final : JPH::BodyFilter {
    const Entity* ignore;
    explicit QueryFilter(const Entity* ignore) : ignore(ignore) {}
    bool ShouldCollideLocked(const JPH::Body& body) const override {
        return !body.IsSensor() && reinterpret_cast<const Entity*>(body.GetUserData()) != ignore;
    }
};

JPH::Vec3 toJolt(glm::vec3 v) { return {v.x, v.y, v.z}; }
JPH::Quat toJolt(glm::quat q) { return JPH::Quat(q.x, q.y, q.z, q.w).Normalized(); }
glm::vec3 toGlm(JPH::Vec3 v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
glm::quat toGlm(JPH::Quat q) { return glm::quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ()); }

void initJolt() {
    static std::once_flag once;
    std::call_once(once, [] {
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = new JPH::Factory; // lives as long as the program
        JPH::RegisterTypes();
    });
}

JPH::ShapeRefC makeShape(const Entity& entity, const Geometry* geometry) {
    const Collider& collider = entity.collider;
    glm::vec3 half = glm::abs(collider.size * entity.scale) * 0.5f;
    JPH::ShapeSettings::ShapeResult result;
    switch (collider.shape) {
    case Collider::Box: {
        float smallest = std::min({half.x, half.y, half.z});
        result = JPH::BoxShapeSettings(toJolt(half), std::min(JPH::cDefaultConvexRadius, smallest)).Create();
        break;
    }
    case Collider::Capsule:
        if (half.y > half.x) {
            result = JPH::CapsuleShapeSettings(half.y - half.x, half.x).Create();
            break;
        }
        [[fallthrough]]; // no straight section left
    case Collider::Sphere: result = JPH::SphereShapeSettings(half.x).Create(); break;
    case Collider::Mesh: {
        if (collider.motion != Collider::Static) throw std::runtime_error("Mesh colliders must be Static");
        if (!geometry || geometry->indices.empty()) throw std::runtime_error("Mesh collider needs a model");
        JPH::VertexList vertices;
        for (glm::vec3 p : geometry->positions) {
            p *= entity.scale;
            vertices.push_back({p.x, p.y, p.z});
        }
        JPH::IndexedTriangleList triangles;
        for (size_t i = 0; i < geometry->indices.size(); i += 3)
            triangles.push_back({geometry->indices[i], geometry->indices[i + 1], geometry->indices[i + 2], 0});
        result = JPH::MeshShapeSettings(std::move(vertices), std::move(triangles)).Create();
        break;
    }
    case Collider::None: break;
    }
    if (!result.IsValid())
        throw std::runtime_error("Bad collider: " + std::string(result.HasError() ? result.GetError().c_str() : ""));
    return result.Get();
}

} // namespace

struct Physics::World : JPH::ContactListener {
    struct Item {
        Entity* entity;
        JPH::BodyID body;                          // unused for characters
        JPH::Ref<JPH::CharacterVirtual> character; // null for everything else
        // What physics last wrote to the entity. A difference means the game changed it.
        glm::vec3 position;
        glm::quat rotation;
        glm::vec3 velocity;
    };

    BroadLayers broadLayers;
    BroadFilter broadFilter;
    PairFilter pairFilter;
    JPH::TempAllocatorImplWithMallocFallback scratch{16 * 1024 * 1024};
    JPH::JobSystemThreadPool jobs{JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers,
                                  std::max(1, int(std::thread::hardware_concurrency()) - 1)};
    JPH::PhysicsSystem system;
    std::vector<Item> items;
    std::mutex contactMutex;
    std::vector<std::pair<Entity*, Entity*>> contacts;
    // How many parts of two bodies touch. A mesh has many, and only the first one is news.
    std::map<std::pair<JPH::BodyID, JPH::BodyID>, int> touching;
    glm::vec3 lastGravity{0, -9.81f, 0};

    World() {
        system.Init(maxBodies, 0, maxBodyPairs, maxContacts, broadLayers, broadFilter, pairFilter);
        system.SetContactListener(this);
    }

    // Called from physics threads, so only take a note here.
    void OnContactAdded(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold&,
                        JPH::ContactSettings&) override {
        auto* first = reinterpret_cast<Entity*>(a.GetUserData());
        auto* second = reinterpret_cast<Entity*>(b.GetUserData());
        std::lock_guard lock(contactMutex);
        if (touching[std::minmax(a.GetID(), b.GetID())]++ == 0) contacts.push_back(std::minmax(first, second));
    }

    void OnContactRemoved(const JPH::SubShapeIDPair& pair) override {
        std::lock_guard lock(contactMutex);
        auto it = touching.find(std::minmax(pair.GetBody1ID(), pair.GetBody2ID()));
        if (it != touching.end() && --it->second == 0) touching.erase(it);
    }

    // Jolt lets resting bodies sleep, and does not notice by itself that what they rest on changed.
    void wakeAround(JPH::BodyID body) {
        JPH::BodyInterface& bodies = system.GetBodyInterface();
        JPH::AABox bounds = bodies.GetTransformedShape(body).GetWorldSpaceBounds();
        bounds.ExpandBy(JPH::Vec3::sReplicate(0.1f));
        bodies.ActivateBodiesInAABox(bounds, {}, {});
    }

    // Moves a body that does not move by itself, and wakes what rested on it or is now in the way.
    void moveStatic(JPH::BodyID body, JPH::Vec3 position, JPH::Quat rotation) {
        wakeAround(body);
        system.GetBodyInterface().SetPositionAndRotation(body, position, rotation, JPH::EActivation::DontActivate);
        wakeAround(body);
    }

    void stepCharacter(Item& item, glm::vec3 gravity, float dt);

    // shortcut: looks through every body, keep an index on Entity when this shows up in a profile
    Item& find(const Entity& entity) {
        auto item = std::ranges::find(items, &entity, &Item::entity);
        if (item == items.end()) throw std::runtime_error("This entity has no collider");
        return *item;
    }
};

Physics::Physics() {
    initJolt();
    world = std::make_unique<World>();
}

Physics::~Physics() = default;

void Physics::add(Entity& entity, const Geometry* geometry) {
    const Collider& collider = entity.collider;
    JPH::ShapeRefC shape = makeShape(entity, geometry);
    World::Item item{&entity, {}, {}, entity.position, entity.rotation, entity.velocity};

    if (collider.motion == Collider::Character) {
        JPH::CharacterVirtualSettings settings;
        settings.mShape = shape;
        settings.mInnerBodyShape = shape; // makes the character visible to raycasts, sensors and dynamic bodies
        settings.mInnerBodyLayer = MovingLayer;
        if (collider.mass > 0) settings.mMass = collider.mass;
        // Only contacts below the capsule's straight section count as ground.
        glm::vec3 half = glm::abs(collider.size * entity.scale) * 0.5f;
        settings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), std::max(half.y - half.x, 0.f));
        item.character = new JPH::CharacterVirtual(&settings, toJolt(entity.position), toJolt(entity.rotation),
                                                   reinterpret_cast<JPH::uint64>(&entity), &world->system);
    } else {
        auto motion = collider.motion == Collider::Static      ? JPH::EMotionType::Static
                      : collider.motion == Collider::Kinematic ? JPH::EMotionType::Kinematic
                                                               : JPH::EMotionType::Dynamic;
        auto layer = collider.sensor                       ? SensorLayer
                     : collider.motion == Collider::Static ? StaticLayer
                                                           : MovingLayer;
        JPH::BodyCreationSettings settings(shape, toJolt(entity.position), toJolt(entity.rotation), motion, layer);
        settings.mUserData = reinterpret_cast<JPH::uint64>(&entity);
        settings.mIsSensor = collider.sensor;
        settings.mCollideKinematicVsNonDynamic = collider.sensor; // sensors also notice characters
        settings.mFriction = collider.friction;
        settings.mRestitution = collider.bounce;
        settings.mLinearVelocity = toJolt(entity.velocity);
        settings.mMotionQuality = JPH::EMotionQuality::LinearCast; // fast objects do not skip through walls
        if (collider.mass > 0) {
            settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
            settings.mMassPropertiesOverride.mMass = collider.mass;
        }
        item.body = world->system.GetBodyInterface().CreateAndAddBody(
            settings, motion == JPH::EMotionType::Static ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
        if (item.body.IsInvalid()) throw std::runtime_error("Too many physics bodies");
    }
    world->items.push_back(std::move(item));
}

void Physics::removeDead() {
    std::erase_if(world->items, [&](World::Item& item) {
        if (!item.entity->dead) return false;
        if (item.character) {
            world->wakeAround(item.character->GetInnerBodyID());
        } else {
            world->wakeAround(item.body);
            world->system.GetBodyInterface().RemoveBody(item.body);
            world->system.GetBodyInterface().DestroyBody(item.body);
        }
        return true;
    });
}

void Physics::World::stepCharacter(Item& item, glm::vec3 gravity, float dt) {
    Entity& entity = *item.entity;
    JPH::CharacterVirtual& character = *item.character;
    bool moved = entity.position != item.position;
    if (moved) character.SetPosition(toJolt(entity.position));
    if (entity.rotation != item.rotation) character.SetRotation(toJolt(entity.rotation));
    // Jolt remembers contacts from the last step. After a teleport they are wrong. Manual characters never use them, so
    // that a client replaying from position, velocity and grounded gets exactly what the server got.
    if (moved || entity.collider.manual) {
        character.SetLinearVelocity(toJolt(entity.velocity));
        character.RefreshContacts(system.GetDefaultBroadPhaseLayerFilter(MovingLayer),
                                  system.GetDefaultLayerFilter(MovingLayer), {}, {}, scratch);
    }

    glm::vec3 velocity = entity.velocity;
    glm::vec3 moving = velocity;
    if (entity.grounded && velocity.y <= 0) {
        velocity.y = 0;
        character.UpdateGroundVelocity();
        moving = velocity + toGlm(character.GetGroundVelocity()); // ride moving platforms
    } else {
        velocity += gravity * dt;
        moving = velocity;
    }
    character.SetLinearVelocity(toJolt(moving));
    float startHeight = character.GetPosition().GetY();
    character.ExtendedUpdate(dt, toJolt(gravity), {}, system.GetDefaultBroadPhaseLayerFilter(MovingLayer),
                             system.GetDefaultLayerFilter(MovingLayer), {}, {}, scratch);

    entity.grounded = character.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
    if (velocity.y > 0) // stop rising when the head hits something
        velocity.y = std::clamp((character.GetPosition().GetY() - startHeight) / dt, 0.f, velocity.y);
    else if (entity.grounded)
        velocity.y = 0;
    item.position = entity.position = toGlm(character.GetPosition());
    item.rotation = entity.rotation;
    entity.velocity = velocity;
}

void Physics::stepCharacter(Entity& character, float dt) {
    World::Item& item = world->find(character);
    if (!item.character) throw std::runtime_error("stepCharacter needs a Character collider");
    world->stepCharacter(item, gravity, dt);
}

void Physics::place(Entity& entity, glm::vec3 position) {
    World::Item& item = world->find(entity);
    entity.position = position; // differs from item.position, so the next step treats it as a teleport
    if (item.character)
        item.character->SetPosition(toJolt(position));
    else if (entity.collider.motion == Collider::Static)
        world->moveStatic(item.body, toJolt(position), toJolt(entity.rotation));
    else
        world->system.GetBodyInterface().SetPosition(item.body, toJolt(position), JPH::EActivation::DontActivate);
}

void Physics::step(float dt) {
    JPH::BodyInterface& bodies = world->system.GetBodyInterface();
    world->system.SetGravity(toJolt(gravity));
    if (gravity != world->lastGravity) {
        world->lastGravity = gravity;
        for (World::Item& item : world->items)
            if (!item.character && item.entity->collider.motion == Collider::Dynamic) bodies.ActivateBody(item.body);
    }
    for (World::Item& item : world->items) {
        Entity& entity = *item.entity;
        if (item.character) {
            if (!entity.collider.manual) world->stepCharacter(item, gravity, dt);
        } else if (entity.collider.motion == Collider::Kinematic) {
            bodies.MoveKinematic(item.body, toJolt(entity.position), toJolt(entity.rotation), dt);
        } else {
            if (entity.position != item.position || entity.rotation != item.rotation) {
                if (entity.collider.motion == Collider::Static)
                    world->moveStatic(item.body, toJolt(entity.position), toJolt(entity.rotation));
                else
                    bodies.SetPositionAndRotation(item.body, toJolt(entity.position), toJolt(entity.rotation),
                                                  JPH::EActivation::Activate);
                item.position = entity.position;
                item.rotation = entity.rotation;
            }
            if (entity.collider.motion == Collider::Dynamic && entity.velocity != item.velocity)
                bodies.SetLinearVelocity(item.body, toJolt(entity.velocity));
        }
    }

    auto error = world->system.Update(dt, 1, &world->scratch, &world->jobs);
    if (error != JPH::EPhysicsUpdateError::None) SDL_Log("Physics limits exceeded (%u)", unsigned(error));

    for (World::Item& item : world->items) {
        Entity& entity = *item.entity;
        if (entity.collider.motion != Collider::Dynamic) continue;
        JPH::RVec3 position;
        JPH::Quat rotation;
        bodies.GetPositionAndRotation(item.body, position, rotation);
        item.position = entity.position = toGlm(position);
        item.rotation = entity.rotation = toGlm(rotation);
        item.velocity = entity.velocity = toGlm(bodies.GetLinearVelocity(item.body));
    }

    // Callbacks run last: they may spawn or kill entities.
    auto contacts = std::move(world->contacts);
    world->contacts.clear();
    std::ranges::sort(contacts);
    contacts.erase(std::unique(contacts.begin(), contacts.end()), contacts.end());
    for (auto [a, b] : contacts) {
        if (!a->dead && !b->dead && a->onContact) a->onContact(*a, *b);
        if (!a->dead && !b->dead && b->onContact) b->onContact(*b, *a);
    }
}

RayHit Physics::raycast(glm::vec3 from, glm::vec3 to, const Entity* ignore) const {
    JPH::RRayCast ray(toJolt(from), toJolt(to - from));
    JPH::RayCastResult result;
    if (!world->system.GetNarrowPhaseQuery().CastRay(ray, result, {}, {}, QueryFilter(ignore))) return {};
    JPH::BodyLockRead lock(world->system.GetBodyLockInterface(), result.mBodyID);
    if (!lock.Succeeded()) return {};
    JPH::RVec3 point = ray.GetPointOnRay(result.mFraction);
    return {reinterpret_cast<Entity*>(lock.GetBody().GetUserData()), toGlm(point),
            toGlm(lock.GetBody().GetWorldSpaceSurfaceNormal(result.mSubShapeID2, point)),
            result.mFraction * glm::length(to - from)};
}

std::vector<Entity*> Physics::overlapSphere(glm::vec3 center, float radius, const Entity* ignore) const {
    JPH::SphereShape sphere(radius);
    sphere.SetEmbedded();
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> hits;
    world->system.GetNarrowPhaseQuery().CollideShape(&sphere, JPH::Vec3::sOne(), JPH::RMat44::sTranslation(toJolt(center)),
                                                     {}, toJolt(center), hits, {}, {}, QueryFilter(ignore));
    std::vector<Entity*> found;
    for (const auto& hit : hits.mHits)
        found.push_back(reinterpret_cast<Entity*>(world->system.GetBodyInterface().GetUserData(hit.mBodyID2)));
    std::ranges::sort(found);
    found.erase(std::unique(found.begin(), found.end()), found.end());
    return found;
}
