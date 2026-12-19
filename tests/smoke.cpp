// Draws one frame using every asset path, then checks pixels in the screenshot.
#include "engine.h"

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

static void require(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAILED: %s (%s)\n", what, SDL_GetError());
    std::exit(1);
}

int main() {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / ("subtle-smoke-" + std::to_string(SDL_GetPerformanceCounter()));
    fs::create_directory(dir);

    // A texture with a red top half and a blue bottom half, and a textured quad facing +z.
    SDL_Surface* image = SDL_CreateSurface(64, 64, SDL_PIXELFORMAT_RGBA32);
    SDL_Rect bottom{0, 32, 64, 32};
    SDL_FillSurfaceRect(image, nullptr, SDL_MapSurfaceRGB(image, 255, 0, 0));
    SDL_FillSurfaceRect(image, &bottom, SDL_MapSurfaceRGB(image, 0, 0, 255));
    require(SDL_SavePNG(image, (dir / "tex.png").c_str()), "write texture");
    SDL_DestroySurface(image);
    std::ofstream(dir / "quad.mtl") << "newmtl m\nKd 1 1 1\nmap_Kd tex.png\n";
    std::ofstream(dir / "quad.obj") << "mtllib quad.mtl\nv -1 -1 0\nv 1 -1 0\nv 1 1 0\nv -1 1 0\n"
                                       "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvn 0 0 1\nusemtl m\n"
                                       "f 1/1/1 2/2/1 3/3/1 4/4/1\n";

    fs::path shot = dir / "shot.png";
    int updates = 0;
    {
        Engine engine({.title = "smoke test", .width = 640, .height = 480});
        engine.camera = {.position = {0, 0, 4}, .target = {0, 0, 0}};
        engine.background = {0, 1, 0};
        engine.sunDirection = {0, 0, -1};
        engine.ambient = 0;
        engine.spawn({.model = engine.loadModel((dir / "quad.obj").string())});
        // Behind the quad, so the depth test must hide it.
        engine.spawn({.position = {0, 0, -1}, .model = engine.sphere});
        engine.spawn({.update = [&](Entity& self, float) {
            updates++;
            self.dead = true;
            engine.spawn({.update = [&](Entity& other, float) { updates += 10; other.dead = true; }});
        }});
        Texture texture = engine.loadTexture((dir / "tex.png").string());
        engine.screenshot(shot.string());
        int frames = 0;
        engine.run([&](float) {
            engine.sprite(texture, {0, 0}, {40, 40});
            engine.text("#", {0, 60}, 80);
            if (fs::exists(shot) && frames > 5) engine.quit();
            require(++frames < 600, "screenshot within 600 frames");
        });
    }
    require(updates == 11, "entities update, spawn and die once each");

    SDL_Surface* result = SDL_LoadPNG(shot.c_str());
    require(result, "read screenshot");
    auto is = [&](int x, int y, int r, int g, int b) {
        Uint8 pr, pg, pb;
        SDL_ReadSurfacePixel(result, x, y, &pr, &pg, &pb, nullptr);
        return std::abs(pr - r) < 8 && std::abs(pg - g) < 8 && std::abs(pb - b) < 8;
    };
    int cx = result->w / 2, cy = result->h / 2;
    require(is(result->w - 2, 2, 0, 255, 0), "background is green");
    require(is(cx, cy - 20, 255, 0, 0), "model's top half is red, in front of the sphere");
    require(is(cx, cy + 20, 0, 0, 255), "model's bottom half is blue, in front of the sphere");
    require(is(20, 8, 255, 0, 0) && is(20, 32, 0, 0, 255), "sprite is upright");
    int white = 0;
    for (int y = 60; y < 140; y++)
        for (int x = 0; x < 80; x++) white += is(x, y, 255, 255, 255);
    require(white > 1000 && white < 5000, "text glyph is drawn");
    SDL_DestroySurface(result);
    fs::remove_all(dir);
    std::puts("smoke test passed");
}
