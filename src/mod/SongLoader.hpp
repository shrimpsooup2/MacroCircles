#pragma once

// Decode a level's song with FMOD on a worker thread and run the song analysis on it.

#include "../core/SongAnalysis.hpp"

#include <functional>
#include <memory>
#include <string>

class GJGameLevel;

namespace mcmod {

using SongPtr = std::shared_ptr<mc::SongAnalysis const>;

/// Full path of the audio file a level plays (custom song or main-level track). Empty if unknown.
std::string songPathForLevel(GJGameLevel* level);

/// Decode + analyse `path` in the background; `done` runs on the main thread with the
/// result (nullptr on failure). Results are cached per path for the session.
void analyzeSongAsync(std::string path, std::function<void(SongPtr)> done);

} // namespace mcmod
