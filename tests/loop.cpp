// Checks the fixed tick, headless mode and sound lifetime.
#include "engine.h"

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

static void require(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAILED: %s\n", what);
    std::exit(1);
}

int main() {
    {
        Engine server({.tickRate = 50, .headless = true});
        int ticks = 0;
        float seconds = 0;
        Entity& mover = server.spawn({.tick = [](Entity& self, float dt) { self.position.x += dt; }});
        server.spawn({.update = [](Entity&, float) { require(false, "headless never runs update"); }});
        uint64_t start = SDL_GetTicksNS();
        server.run({}, [&](float dt) {
            seconds += dt;
            if (++ticks == 50) server.quit();
        });
        double real = double(SDL_GetTicksNS() - start) * 1e-9;
        require(glm::abs(seconds - 1) < 0.001f, "50 ticks are one second of game time");
        require(real > 0.95 && real < 1.5, "50 ticks take about one real second");
        require(glm::abs(mover.position.x - 1) < 0.001f, "entity ticked 50 times");
        require(server.loadSound("missing.wav").id == Sound{}.id, "headless skips sounds");
    }
    {
        std::filesystem::path wav = std::filesystem::temp_directory_path() /
                                    ("subtle-" + std::to_string(SDL_GetPerformanceCounter()) + ".wav");
        { // 0.1 s of 8 kHz, 8-bit mono
            std::ofstream out(wav, std::ios::binary);
            auto u32 = [&](uint32_t v) { out.write(reinterpret_cast<char*>(&v), 4); };
            auto u16 = [&](uint16_t v) { out.write(reinterpret_cast<char*>(&v), 2); };
            out << "RIFF"; u32(36 + 800); out << "WAVEfmt "; u32(16); u16(1); u16(1); u32(8000); u32(8000); u16(1); u16(8);
            out << "data"; u32(800); out << std::string(800, char(200));
        }
        Engine client({.title = "loop test", .width = 320, .height = 240});
        Sound sound = client.loadSound(wav.string());
        client.audio.play(sound);
        client.audio.playAt(sound, {5, 0, 0});
        client.audio.playAt(sound, {500, 0, 0}); // out of range
        client.audio.play(sound, 1, true);
        require(client.audio.playing() == 3, "three sounds start");
        float time = 0;
        client.run([&](float dt) {
            if ((time += dt) > 1) client.quit();
        });
        require(client.audio.playing() == 1, "finished sounds are freed, the loop keeps playing");
        client.audio.stopAll();
        require(client.audio.playing() == 0, "stopAll");
        std::filesystem::remove(wav);
    }
    std::puts("loop test passed");
}
