#include "audio.h"

#include <SDL3/SDL.h>

#include <stdexcept>

namespace {
constexpr SDL_AudioSpec format{SDL_AUDIO_F32, 2, 48000};
int byteSize(const std::vector<glm::vec2>& samples) { return int(samples.size() * sizeof(glm::vec2)); }
} // namespace

void Audio::open() {
    initialized = SDL_InitSubSystem(SDL_INIT_AUDIO);
    if (initialized) device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &format);
    if (!device) SDL_Log("No sound: %s", SDL_GetError());
}

void Audio::close() {
    stopAll();
    if (device) SDL_CloseAudioDevice(device);
    if (initialized) SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

// shortcut: whole files are decoded into memory, stream long music when that uses too much
Sound Audio::load(const std::string& path) {
    SDL_AudioSpec spec;
    Uint8 *wav = nullptr, *converted = nullptr;
    Uint32 wavSize = 0;
    int size = 0;
    bool ok = SDL_LoadWAV(path.c_str(), &spec, &wav, &wavSize) &&
              SDL_ConvertAudioSamples(&spec, wav, int(wavSize), &format, &converted, &size);
    SDL_free(wav);
    if (!ok) throw std::runtime_error("Cannot load sound " + path + ": " + SDL_GetError());
    auto* samples = reinterpret_cast<glm::vec2*>(converted);
    sounds.emplace_back(samples, samples + size_t(size) / sizeof(glm::vec2));
    SDL_free(converted);
    return {uint32_t(sounds.size() - 1)};
}

void Audio::start(const std::vector<glm::vec2>& samples, Sound sound, float volume, bool loop) {
    SDL_AudioStream* stream = SDL_CreateAudioStream(&format, &format);
    if (!stream || !SDL_SetAudioStreamGain(stream, volume) ||
        !SDL_PutAudioStreamData(stream, samples.data(), byteSize(samples)) ||
        !SDL_BindAudioStream(device, stream)) {
        SDL_Log("Sound not played: %s", SDL_GetError());
        SDL_DestroyAudioStream(stream);
        return;
    }
    if (!loop) SDL_FlushAudioStream(stream);
    voices.push_back({stream, sound.id, loop});
}

void Audio::play(Sound sound, float volume, bool loop) {
    if (device && sound.id < sounds.size() && !sounds[sound.id].empty())
        start(sounds[sound.id], sound, volume, loop);
}

// shortcut: loudness and pan are fixed when the sound starts, update them per frame for long moving sounds
void Audio::playAt(Sound sound, glm::vec3 position, float range, float volume) {
    glm::vec3 offset = position - listener;
    float distance = glm::length(offset);
    if (!device || sound.id >= sounds.size() || sounds[sound.id].empty() || distance >= range) return;
    float pan = distance > 0.01f ? glm::dot(offset / distance, right) : 0; // -1 left, 1 right
    glm::vec2 gain = glm::sqrt(glm::vec2(1 - pan, 1 + pan) * 0.5f); // equal power
    std::vector<glm::vec2> samples = sounds[sound.id];
    for (glm::vec2& sample : samples) sample = (sample.x + sample.y) * 0.5f * gain;
    float falloff = 1 - distance / range;
    start(samples, sound, volume * falloff * falloff, false);
}

void Audio::stop(Sound sound) {
    std::erase_if(voices, [&](Voice& voice) {
        if (voice.sound != sound.id) return false;
        SDL_DestroyAudioStream(voice.stream);
        return true;
    });
}

void Audio::stopAll() {
    for (Voice& voice : voices) SDL_DestroyAudioStream(voice.stream);
    voices.clear();
}

void Audio::update(glm::vec3 newListener, glm::vec3 newRight) {
    listener = newListener;
    right = newRight;
    std::erase_if(voices, [&](Voice& voice) {
        const auto& samples = sounds[voice.sound];
        if (voice.loop) {
            // Keep at least half a second queued, however short the sound is.
            while (SDL_GetAudioStreamQueued(voice.stream) < format.freq * int(sizeof(glm::vec2)) / 2)
                if (!SDL_PutAudioStreamData(voice.stream, samples.data(), byteSize(samples))) break;
            return false;
        }
        if (SDL_GetAudioStreamAvailable(voice.stream) > 0) return false;
        SDL_DestroyAudioStream(voice.stream);
        return true;
    });
}
