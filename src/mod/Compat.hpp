#pragma once

// The mod builds for two Geode SDKs from the same source: v6 for GD 2.209x (the main build) and
// v5 for GD 2.2081 (CI patches mod.json for it). GEODE_COMP_GD_VERSION comes from the SDK
// (22081, 22091...). The differences that matter here are small: v5 paths are
// std::filesystem::path where v6 has asp::fs::Path, v5's TextInput has no focus callback, and a
// few PlayerObject fields still have placeholder names in the 2.2081 bindings.

#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/string.hpp>

#include <string>

#if defined(GEODE_COMP_GD_VERSION) && GEODE_COMP_GD_VERSION < 22090
#define MC_GD_2081 1
#else
#define MC_GD_2081 0
#endif

namespace mcmod {

// v5 has no unsigned float filter; the fields clamp what they are given anyway
#if MC_GD_2081
inline constexpr geode::CommonFilter kUnsignedFloatFilter = geode::CommonFilter::Float;
#else
inline constexpr geode::CommonFilter kUnsignedFloatFilter = geode::CommonFilter::UFloat;
#endif

// A path from the SDK (save dir, file picker) as UTF-8
template <class Path>
std::string pathUtf8(Path const& path) {
#if MC_GD_2081
    return geode::utils::string::pathToString(path);
#else
    return path.string();
#endif
}

} // namespace mcmod
