#include "SongLoader.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/LevelTools.hpp>
#include <Geode/binding/MusicDownloadManager.hpp>
#include <fmod.hpp>

#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>

using namespace geode::prelude;

namespace mcmod {

namespace {

std::mutex g_cacheMutex;
std::unordered_map<std::string, SongPtr> g_cache;

/// Decode the whole file to mono float. A private FMOD system with no output keeps the
/// game's audio untouched and makes the worker thread independent of the main loop.
bool decodeMono(std::string const& path, std::vector<float>& mono, double& rate, std::string& error) {
    FMOD::System* system = nullptr;
    if (FMOD::System_Create(&system) != FMOD_OK || !system) {
        error = "FMOD::System_Create failed";
        return false;
    }
    system->setOutput(FMOD_OUTPUTTYPE_NOSOUND_NRT);
    if (system->init(1, FMOD_INIT_NORMAL, nullptr) != FMOD_OK) {
        system->release();
        error = "FMOD init failed";
        return false;
    }

    FMOD::Sound* sound = nullptr;
    bool ok = false;
    if (system->createSound(path.c_str(), FMOD_OPENONLY, nullptr, &sound) == FMOD_OK && sound) {
        FMOD_SOUND_TYPE type;
        FMOD_SOUND_FORMAT format;
        int channels = 0, bits = 0;
        float frequency = 0.f;
        sound->getFormat(&type, &format, &channels, &bits);
        sound->getDefaults(&frequency, nullptr);
        rate = frequency;
        int bytesPerSample = bits / 8;
        bool supported = channels > 0 && frequency > 0 &&
            (format == FMOD_SOUND_FORMAT_PCM8 || format == FMOD_SOUND_FORMAT_PCM16 ||
             format == FMOD_SOUND_FORMAT_PCM24 || format == FMOD_SOUND_FORMAT_PCM32 ||
             format == FMOD_SOUND_FORMAT_PCMFLOAT);
        if (!supported) {
            error = fmt::format("unsupported sample format {}", static_cast<int>(format));
        } else {
            unsigned int lengthPcm = 0;
            sound->getLength(&lengthPcm, FMOD_TIMEUNIT_PCM);
            mono.reserve(lengthPcm);
            size_t const frameBytes = static_cast<size_t>(bytesPerSample) * channels;
            std::vector<uint8_t> buffer(frameBytes * 16384);
            while (true) {
                unsigned int read = 0;
                FMOD_RESULT r = sound->readData(buffer.data(), static_cast<unsigned int>(buffer.size()), &read);
                size_t frames = read / frameBytes;
                for (size_t f = 0; f < frames; ++f) {
                    uint8_t const* p = buffer.data() + f * frameBytes;
                    float sum = 0.f;
                    for (int c = 0; c < channels; ++c, p += bytesPerSample) {
                        float v = 0.f;
                        switch (format) {
                            case FMOD_SOUND_FORMAT_PCM8: v = (static_cast<int>(*reinterpret_cast<int8_t const*>(p))) / 128.f; break;
                            case FMOD_SOUND_FORMAT_PCM16: { int16_t s; std::memcpy(&s, p, 2); v = s / 32768.f; } break;
                            case FMOD_SOUND_FORMAT_PCM24: { int32_t s = (p[0] << 8) | (p[1] << 16) | (p[2] << 24); v = (s >> 8) / 8388608.f; } break;
                            case FMOD_SOUND_FORMAT_PCM32: { int32_t s; std::memcpy(&s, p, 4); v = s / 2147483648.f; } break;
                            case FMOD_SOUND_FORMAT_PCMFLOAT: std::memcpy(&v, p, 4); break;
                            default: break;
                        }
                        sum += v;
                    }
                    mono.push_back(sum / static_cast<float>(channels));
                }
                if (r != FMOD_OK || read == 0) break;
            }
            ok = !mono.empty();
            if (!ok) error = "no samples decoded";
        }
        sound->release();
    } else {
        error = "could not open " + path;
    }
    system->close();
    system->release();
    return ok;
}

} // namespace

std::string songPathForLevel(GJGameLevel* level) {
    if (!level) return {};
    std::string path;
    if (level->m_songID > 0) {
        path = MusicDownloadManager::sharedState()->pathForSong(level->m_songID);
    } else {
        path = LevelTools::getAudioFileName(level->m_audioTrack);
    }
    if (path.empty()) return {};
    // main-level tracks are bare file names inside the game's resources
    auto full = CCFileUtils::sharedFileUtils()->fullPathForFilename(path.c_str(), false);
    if (!full.empty() && CCFileUtils::sharedFileUtils()->isFileExist(full)) return full;
    return CCFileUtils::sharedFileUtils()->isFileExist(path) ? path : std::string{};
}

void analyzeSongAsync(std::string path, std::function<void(SongPtr)> done) {
    if (path.empty()) {
        done(nullptr);
        return;
    }
    {
        std::lock_guard lock(g_cacheMutex);
        if (auto it = g_cache.find(path); it != g_cache.end()) {
            done(it->second);
            return;
        }
    }
    std::thread([path = std::move(path), done = std::move(done)]() mutable {
        std::vector<float> mono;
        double rate = 0.0;
        std::string error;
        SongPtr result;
        if (decodeMono(path, mono, rate, error)) {
            auto analysis = std::make_shared<mc::SongAnalysis>(mc::analyzeSong(mono, rate));
            if (analysis->valid) result = analysis;
            else error = "analysis found no usable audio";
        }
        if (result) {
            std::lock_guard lock(g_cacheMutex);
            g_cache[path] = result;
            log::info("song analysed: {:.1f} s, {:.2f} BPM (confidence {:.2f}), {} onsets",
                result->duration, result->bpm, result->beatConfidence, result->onsets.size());
        } else {
            log::warn("song analysis failed for {}: {}", path, error);
        }
        geode::queueInMainThread([done = std::move(done), result]() { done(result); });
    }).detach();
}

} // namespace mcmod
