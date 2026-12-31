# subtle

subtle is a small C++20 and Vulkan framework for making 3D games, single-player or multiplayer. You write plain C++
against a few short headers; the framework handles rendering, physics, sound, input and encrypted networking.

It is not an engine with an editor. It is the layer underneath your game, small enough to read in an afternoon and
change when you need to.

**Status:** early. It works and is tested on Linux (NVIDIA, Wayland and X11). Windows, macOS and other GPUs are
untested. Expect the API to change.

## Features

- **Rendering:** Vulkan 1.3 with dynamic rendering and bindless textures, a sun light, and a 2D layer for sprites and
  text. Shaders are embedded in the program.
- **Entities:** plain structs with a position, a model and functions for their behaviour.
- **Skeletal animation:** skinned glTF and other models, blending between clips, events at set moments, root motion,
  and attaching things to bones. It runs on servers too.
- **Game loop:** rules run at a fixed rate, drawing runs at any frame rate, and movement is smoothed in between.
- **Physics** ([Jolt](https://github.com/jrouwe/JoltPhysics)): boxes, spheres, capsules, level meshes, sensors,
  raycasts, area checks, and a walking character that handles slopes, stairs and moving platforms.
- **Networking** ([GameNetworkingSockets](https://github.com/ValveSoftware/GameNetworkingSockets)): encrypted
  client-server messages, reliable or fast, plus direct client-to-client links that your server introduces.
- **Dedicated servers:** the same code runs with no window, GPU or sound.
- **Sound:** effects, looping music, and 3D sound with distance and panning.
- **Input:** keyboard, mouse and gamepad.
- **Assets:** glTF, OBJ, FBX and other models through Assimp, PNG and BMP textures, WAV sounds.

## Build

You need CMake 3.25+, Ninja, a C++20 compiler, a GPU with Vulkan 1.3, and a CPU with AVX2. Jolt and
GameNetworkingSockets are included.

On Arch Linux:

```sh
sudo pacman -S --needed base-devel cmake ninja vulkan-headers vulkan-icd-loader vulkan-validation-layers \
    shaderc sdl3 glm assimp openssl protobuf
```

Also install `vulkan-memory-allocator` from the AUR, or copy its single header, `vk_mem_alloc.h`, into `/usr/include`.

On other systems, install the same libraries. SDL must be 3.4 or newer.

```sh
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build -j4    # opens small windows for a moment
```

This is a debug build with Vulkan validation on. For a fast build, add `-DCMAKE_BUILD_TYPE=Release` to the first line.

## Your first game

Every folder in `games/` becomes its own program. Git ignores that folder, so your games stay out of the framework's
history; give each one its own repository if you like.

```sh
mkdir -p games/hello/assets
```

Save this as `games/hello/main.cpp`:

<!-- sample: hello -->
```cpp
#include "engine.h"

int main() {
    Engine engine({.title = "Hello"});

    // Ground
    engine.spawn({.position = {0, -0.5f, 0}, .scale = {20, 1, 20}, .model = engine.cube,
                  .color = {0.1f, 0.3f, 0.15f, 1}, .collider = {.shape = Collider::Box}});

    // A character that walks with WASD and jumps with space
    Entity& player = engine.spawn({
        .position = {0, 1, 0},
        .scale = {0.8f, 1.8f, 0.8f},
        .model = engine.sphere,
        .color = {0.1f, 0.4f, 1, 1},
        .collider = {.shape = Collider::Capsule, .motion = Collider::Character},
        .tick = [&](Entity& self, float) {
            self.velocity.x = 6.f * float(engine.keyDown(SDL_SCANCODE_D) - engine.keyDown(SDL_SCANCODE_A));
            self.velocity.z = 6.f * float(engine.keyDown(SDL_SCANCODE_S) - engine.keyDown(SDL_SCANCODE_W));
            if (self.grounded && engine.keyDown(SDL_SCANCODE_SPACE)) self.velocity.y = 5;
        },
    });

    // A stack of crates to run into
    for (int i = 0; i < 4; i++)
        engine.spawn({.position = {0, 0.5f + float(i), -5}, .model = engine.cube, .color = {0.6f, 0.3f, 0.1f, 1},
                      .collider = {.shape = Collider::Box, .motion = Collider::Dynamic, .mass = 10}});

    engine.run([&](float) {
        if (engine.keyPressed(SDL_SCANCODE_ESCAPE)) engine.quit();
        engine.camera.target = engine.drawnPosition(player);
        engine.camera.position = engine.camera.target + glm::vec3(0, 5, 9);
        engine.text("WASD to move, space to jump", {20, 20}, 16);
    });
}
```

Then build and run it:

```sh
cmake -B build && cmake --build build
./build/hello/hello
```

## How it works

Each **tick** (60 times a second by default) moves animations along, then runs your `tick` function, every entity's `tick`, physics, and then
`onContact` for colliders that started touching. Put movement and rules here.

Each **frame** runs your `update` function, every entity's `update`, and then draws. Put the camera, menus, text and
`keyPressed` checks here.

| File | What it is |
|---|---|
| `engine/engine.h` | Window, game loop, entities, assets, sprites, text, input |
| `engine/animation.h` | Options and state of skeletal animation |
| `engine/physics.h` | Colliders, characters, raycasts |
| `engine/net.h` | Messages between servers and clients |
| `engine/netcode.h` | Helpers for client prediction, smooth remote players and lag compensation |
| `engine/audio.h` | Sound effects and music |
| `engine/renderer.*`, `engine/shaders/` | All the Vulkan code; games do not use it directly |
| `tests/` | One program per area |
| `third_party/` | Jolt and GameNetworkingSockets source |

The headers are the reference: each is short and commented.

### Loading assets

Files are looked up in your game's `assets` folder. Loading one twice is free.

```cpp
Model castle = engine.loadModel("castle.glb");
engine.spawn({.model = castle, .collider = {.shape = Collider::Mesh}});  // solid level geometry

Sound hit = engine.loadSound("hit.wav");
engine.audio.playAt(hit, enemy.position);
```

### Animation

Models with bones can play the clips in their file, by name. Events tell your game when something in a clip happens.

```cpp
Model knight = engine.loadModel("knight.glb");
engine.addAnimationEvent(knight, "attack", 0.4f, "hit");  // seconds into the clip

Entity& player = engine.spawn({.model = knight, .onAnimation = [&](Entity& self, const std::string& event) {
    if (event == "hit") { /* check what the sword touches, from engine.bone(self, "hand.R") */ }
}});
engine.play(player, "walk");                      // loops
engine.play(player, "attack", {.loop = false});   // blends over from the walk

engine.spawn({.model = engine.loadModel("sword.glb"), .update = [&](Entity& self, float) {
    BoneTransform hand = engine.drawnBone(player, "hand.R");
    self.position = hand.position;
    self.rotation = hand.rotation;
}});
```

Clips have to be in the same file as the model. A model can have up to 256 bones.

### Multiplayer

Make one program that is either the server or a client. `Net` works alongside `Engine`; poll it in every tick.

<!-- sample: multiplayer -->
```cpp
#include "engine.h"
#include "net.h"

#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    bool server = argc > 1 && std::string(argv[1]) == "--server";
    Engine engine({.title = "Chat", .headless = server});
    Net net;
    if (server) net.host(27015);
    else net.connect("127.0.0.1:27015");

    engine.run({}, [&](float) {
        for (NetEvent& event : net.poll()) {
            if (event.type == NetEvent::Connected && !server)
                net.send(serverPeer, Writer() << "hello" << engine.camera.position);
            if (event.type == NetEvent::Message) {
                Reader reader(event.data);
                std::string text = reader.readString();
                glm::vec3 position = reader.read<glm::vec3>();
                if (reader.ok()) std::printf("%u says %s from x=%g\n", event.peer, text.c_str(), position.x);
            }
        }
    });
}
```

- Let the server decide everything that matters. Clients can be modified, so treat their messages as requests and
  check every value, including for NaN.
- Send state that is soon replaced, such as positions, with `reliable = false`.
- `net.link(a, b)` on the server connects two clients directly. They learn each other's IP address. Outside a LAN,
  pass a STUN server to `Net`; some routers will still prevent a direct link.

**Security:** traffic is encrypted, but nobody's identity is proven, so someone in the middle could pose as your
server. Anyone can also take every player slot from a single address. Do not ship an online game, or send passwords,
before adding certificates and logins.

## Roadmap

**Next**
- [x] Skeletal animation: skinned glTF models, blending, animation events
- [x] Client-side prediction, and server rewind for checking hits
- [ ] Server certificates and a login hook
- [ ] Shadows

**Rendering**
- [ ] Point and spot lights, physically based materials
- [ ] Anti-aliasing and tone mapping
- [ ] Instancing and frustum culling
- [ ] Transparent 3D materials and particles
- [ ] JPEG and compressed textures

**Engine**
- [ ] Unloading assets between levels, and loading in the background
- [ ] Streamed music, volume groups, moving 3D sounds
- [ ] TrueType fonts and basic menu widgets
- [ ] Physics joints and ragdolls
- [ ] Saving games and settings, rebindable controls
- [ ] Debug drawing for colliders and rays

**Networking**
- [ ] Automatic entity syncing that sends only changes
- [ ] Only sending each player what is near them
- [ ] Relay (TURN) fallback when a direct link fails
- [ ] Host names and IPv6 tests

**Project**
- [ ] Windows support, and testing on AMD and Intel GPUs
- [x] Automatic builds and tests on GitHub

Known limits in the code are marked with the condition for fixing them: `grep -rn "shortcut:" engine`

## Contributing

Bug reports and pull requests are welcome. Keep changes small, add a test for new behaviour, and make sure
`ctest --test-dir build` passes in a debug build; it also fails on Vulkan validation errors.

## Credits

Built on [Vulkan](https://www.vulkan.org), [SDL](https://libsdl.org), [GLM](https://github.com/g-truc/glm),
[Assimp](https://github.com/assimp/assimp),
[Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator),
[Jolt Physics](https://github.com/jrouwe/JoltPhysics) (MIT) and
[GameNetworkingSockets](https://github.com/ValveSoftware/GameNetworkingSockets) (BSD-3-Clause). The last two are
included in `third_party/` with their licences.

## Licence

[MIT](LICENSE). You can use this in any project, including commercial games, as long as you keep the licence notice.
The libraries in `third_party/` keep their own licences.
