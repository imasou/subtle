#pragma once
// Sound effects and music from WAV files. Reached through engine.audio.
#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

struct SDL_AudioStream;

struct Sound {
    uint32_t id = UINT32_MAX; // the default plays nothing
};

class Audio {
public:
    Audio() = default;
    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;

    void play(Sound sound, float volume = 1, bool loop = false);
    // Quieter with distance from the camera, panned left or right. `range` is where it falls silent.
    void playAt(Sound sound, glm::vec3 position, float range = 30, float volume = 1);
    void stop(Sound sound); // every playing copy of it, such as looping music
    void stopAll();
    size_t playing() const { return voices.size(); }

private:
    friend class Engine;
    struct Voice {
        SDL_AudioStream* stream;
        uint32_t sound;
        bool loop;
    };
    void open(); // without a sound device the game runs silently
    void close();
    Sound load(const std::string& path);
    void start(const std::vector<glm::vec2>& samples, Sound sound, float volume, bool loop);
    void update(glm::vec3 listener, glm::vec3 right);

    uint32_t device = 0;
    bool initialized = false;
    std::vector<std::vector<glm::vec2>> sounds; // stereo samples at 48 kHz
    std::vector<Voice> voices;
    glm::vec3 listener{0}, right{1, 0, 0};
};
