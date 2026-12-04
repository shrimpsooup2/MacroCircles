#pragma once

// Offline analysis of the level's song: onsets (spectral flux), tempo + beat
// phase (autocorrelation of the onset envelope), downbeat guess and a smoothed
// loudness curve. The map generator uses these to make the osu! map follow the music.

#include <cstdint>
#include <span>
#include <vector>

namespace mc {

struct SongOnset {
    double time = 0.0;      // seconds from the start of the audio file
    float strength = 0.f;   // 0..1
};

struct SongAnalysis {
    bool valid = false;
    double duration = 0.0;
    double hop = 0.0;                   // seconds per envelope sample
    std::vector<float> onsetEnvelope;   // 0..1, one value per hop
    std::vector<float> intensity;       // 0..1 smoothed loudness, one value per hop
    std::vector<SongOnset> onsets;      // sorted by time
    double bpm = 0.0;
    double beatOffset = 0.0;            // time of the first beat (seconds, >= 0)
    double beatConfidence = 0.0;        // 0..1
    int downbeatIndex = 0;              // which beat (mod 4) starts a measure

    bool hasTempo() const { return valid && bpm > 0.0 && beatConfidence >= 0.08; }
    double beatLength() const { return bpm > 0.0 ? 60.0 / bpm : 0.0; }

    /// Strongest onset within +-tolerance of `time` (0 if none).
    float onsetStrengthNear(double time, double tolerance) const;
    /// Loudness 0..1 at `time`.
    float intensityAt(double time) const;
    /// Onset envelope 0..1 at `time`.
    float envelopeAt(double time) const;
    /// Mean onset envelope over [t0, t1]: low while a sound is held, high under busy drums.
    float envelopeMean(double t0, double t1) const;
    /// Position on the beat grid in beats (0 at beatOffset; fractional).
    double beatPosition(double time) const;
    /// Index of the measure containing `time` (uses downbeatIndex).
    int64_t measureIndex(double time) const;
};

/// Analyse mono PCM samples in [-1, 1]. Runs in roughly O(n log n); fine on a worker thread.
SongAnalysis analyzeSong(std::span<float const> mono, double sampleRate);

} // namespace mc
