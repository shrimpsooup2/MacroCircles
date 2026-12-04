#include "SongAnalysis.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numeric>

namespace mc {

namespace {

constexpr double kPi = 3.14159265358979323846;

void fft(std::vector<std::complex<float>>& a) {
    size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        double ang = -2.0 * kPi / static_cast<double>(len);
        std::complex<float> wlen(static_cast<float>(std::cos(ang)), static_cast<float>(std::sin(ang)));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1.f, 0.f);
            for (size_t k = 0; k < len / 2; ++k) {
                auto u = a[i + k];
                auto v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
}

float percentile(std::vector<float> values, double p) {
    if (values.empty()) return 0.f;
    size_t k = static_cast<size_t>(std::clamp(p, 0.0, 1.0) * static_cast<double>(values.size() - 1));
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(k), values.end());
    return values[k];
}

/// Centered moving average with window radius `r` (prefix sums).
std::vector<float> movingAverage(std::vector<float> const& v, size_t r) {
    std::vector<double> prefix(v.size() + 1, 0.0);
    for (size_t i = 0; i < v.size(); ++i) prefix[i + 1] = prefix[i] + v[i];
    std::vector<float> out(v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        size_t lo = i >= r ? i - r : 0;
        size_t hi = std::min(v.size(), i + r + 1);
        out[i] = static_cast<float>((prefix[hi] - prefix[lo]) / static_cast<double>(hi - lo));
    }
    return out;
}

float sampleAt(std::vector<float> const& v, double index) {
    if (v.empty() || index < 0) return 0.f;
    size_t i = static_cast<size_t>(index);
    if (i + 1 >= v.size()) return i < v.size() ? v[i] : 0.f;
    float f = static_cast<float>(index - static_cast<double>(i));
    return v[i] * (1.f - f) + v[i + 1] * f;
}

} // namespace

float SongAnalysis::onsetStrengthNear(double time, double tolerance) const {
    if (onsets.empty()) return 0.f;
    auto it = std::lower_bound(onsets.begin(), onsets.end(), time - tolerance,
        [](SongOnset const& o, double t) { return o.time < t; });
    float best = 0.f;
    for (; it != onsets.end() && it->time <= time + tolerance; ++it) best = std::max(best, it->strength);
    return best;
}

float SongAnalysis::intensityAt(double time) const {
    if (!valid || hop <= 0) return 0.5f;
    return sampleAt(intensity, time / hop);
}

float SongAnalysis::envelopeAt(double time) const {
    if (!valid || hop <= 0) return 0.f;
    return sampleAt(onsetEnvelope, time / hop);
}

float SongAnalysis::envelopeMean(double t0, double t1) const {
    if (!valid || hop <= 0 || onsetEnvelope.empty()) return 0.f;
    if (t1 <= t0) return envelopeAt(t0);
    auto last = static_cast<double>(onsetEnvelope.size() - 1);
    auto i0 = static_cast<size_t>(std::clamp(std::floor(t0 / hop), 0.0, last));
    auto i1 = static_cast<size_t>(std::clamp(std::ceil(t1 / hop), 0.0, last));
    double sum = 0.0;
    for (size_t i = i0; i <= i1; ++i) sum += onsetEnvelope[i];
    return static_cast<float>(sum / static_cast<double>(i1 - i0 + 1));
}

double SongAnalysis::beatPosition(double time) const {
    double len = beatLength();
    if (len <= 0) return 0.0;
    return (time - beatOffset) / len;
}

int64_t SongAnalysis::measureIndex(double time) const {
    if (!hasTempo()) return 0;
    double beats = beatPosition(time) - static_cast<double>(downbeatIndex);
    return static_cast<int64_t>(std::floor(beats / 4.0 + 1e-6));
}

SongAnalysis analyzeSong(std::span<float const> input, double sampleRate) {
    SongAnalysis out;
    if (input.empty() || sampleRate < 4000) return out;

    // ---- downsample (box filter) to <= ~24 kHz, onsets don't need more
    size_t factor = std::max<size_t>(1, static_cast<size_t>(sampleRate / 22050.0));
    double sr = sampleRate / static_cast<double>(factor);
    std::vector<float> x;
    x.reserve(input.size() / factor + 1);
    for (size_t i = 0; i + factor <= input.size(); i += factor) {
        float acc = 0.f;
        for (size_t k = 0; k < factor; ++k) acc += input[i + k];
        x.push_back(acc / static_cast<float>(factor));
    }
    out.duration = static_cast<double>(input.size()) / sampleRate;

    size_t n = 1;
    while (static_cast<double>(n) < sr * 0.046) n <<= 1;        // ~46 ms frames
    size_t hopSize = n / 4;                                     // ~11.6 ms hop
    out.hop = static_cast<double>(hopSize) / sr;
    if (x.size() < n * 2) return out;
    size_t frames = (x.size() - n) / hopSize + 1;

    std::vector<float> window(n);
    for (size_t i = 0; i < n; ++i) window[i] = 0.5f - 0.5f * static_cast<float>(std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(n)));

    size_t binLo = std::max<size_t>(1, static_cast<size_t>(30.0 * static_cast<double>(n) / sr));
    size_t binHi = std::min(n / 2, static_cast<size_t>(10000.0 * static_cast<double>(n) / sr));
    size_t binBass = std::max(binLo + 1, std::min(binHi, static_cast<size_t>(200.0 * static_cast<double>(n) / sr)));

    std::vector<float> flux(frames, 0.f), rms(frames, 0.f), prevMag(n / 2 + 1, 0.f);
    std::vector<std::complex<float>> buf(n);
    for (size_t f = 0; f < frames; ++f) {
        size_t off = f * hopSize;
        double energy = 0.0;
        for (size_t i = 0; i < n; ++i) {
            float s = x[off + i];
            energy += static_cast<double>(s) * s;
            buf[i] = {s * window[i], 0.f};
        }
        rms[f] = static_cast<float>(std::sqrt(energy / static_cast<double>(n)));
        fft(buf);
        double sum = 0.0;
        for (size_t k = binLo; k < binHi; ++k) {
            float mag = std::log1p(100.f * std::abs(buf[k]));
            float diff = mag - prevMag[k];
            if (diff > 0) sum += diff * (k < binBass ? 1.5 : 1.0);   // emphasise kicks
            prevMag[k] = mag;
        }
        flux[f] = f == 0 ? 0.f : static_cast<float>(sum);
    }

    // ---- onset envelope: remove the local mean, normalise to 0..1
    size_t meanRadius = std::max<size_t>(1, static_cast<size_t>(0.25 / out.hop));
    auto localMean = movingAverage(flux, meanRadius);
    std::vector<float> env(frames);
    for (size_t i = 0; i < frames; ++i) env[i] = std::max(0.f, flux[i] - localMean[i]);
    float scale = percentile(env, 0.985);
    if (scale <= 1e-9f) return out;  // silence
    for (auto& v : env) v = std::clamp(v / scale, 0.f, 1.f);

    // Frame f spans samples [f*hop, f*hop + n); with a Hann window the flux of an onset at T
    // peaks when T is near the frame centre (f*hop + n/2). Shift the per-frame curves so
    // that index i corresponds to time i * hop (measured bias on click tracks: < 5 ms).
    size_t delay = static_cast<size_t>(std::lround((static_cast<double>(n) * 0.5 / sr) / out.hop));
    auto shift = [&](std::vector<float>& v, size_t by) {
        if (by == 0) return;
        v.insert(v.begin(), by, v.empty() ? 0.f : v.front());
        v.resize(frames);
    };
    shift(env, delay);
    shift(rms, delay);
    out.onsetEnvelope = env;

    // ---- loudness curve
    std::vector<float> db(frames);
    for (size_t i = 0; i < frames; ++i) db[i] = 20.f * std::log10(rms[i] + 1e-6f);
    auto smooth = movingAverage(db, std::max<size_t>(1, static_cast<size_t>(0.35 / out.hop)));
    float lo = percentile(smooth, 0.10), hi = percentile(smooth, 0.97);
    out.intensity.resize(frames);
    for (size_t i = 0; i < frames; ++i) {
        out.intensity[i] = hi - lo > 1e-3f ? std::clamp((smooth[i] - lo) / (hi - lo), 0.f, 1.f) : 0.5f;
    }

    // ---- peak picking
    size_t peakRadius = std::max<size_t>(1, static_cast<size_t>(0.035 / out.hop));
    size_t threshRadius = std::max<size_t>(1, static_cast<size_t>(0.12 / out.hop));
    auto threshMean = movingAverage(env, threshRadius);
    double minGap = 0.05;
    for (size_t i = 1; i + 1 < frames; ++i) {
        float v = env[i];
        if (v < 0.1f || v < threshMean[i] + 0.06f) continue;
        bool isMax = true;
        size_t lo2 = i >= peakRadius ? i - peakRadius : 0;
        size_t hi2 = std::min(frames - 1, i + peakRadius);
        for (size_t j = lo2; j <= hi2 && isMax; ++j) {
            if (env[j] > v || (env[j] == v && j < i)) isMax = false;
        }
        if (!isMax) continue;
        // parabolic refinement of the peak time
        double a = env[i - 1], b = v, c = env[i + 1];
        double denom = a - 2 * b + c;
        double shiftFrac = std::abs(denom) > 1e-9 ? 0.5 * (a - c) / denom : 0.0;
        double t = std::max(0.0, (static_cast<double>(i) + std::clamp(shiftFrac, -0.5, 0.5)) * out.hop);
        if (!out.onsets.empty() && t - out.onsets.back().time < minGap) {
            if (v > out.onsets.back().strength) out.onsets.back() = {t, v};
            continue;
        }
        out.onsets.push_back({t, v});
    }

    // Onset strength: the flux envelope is log-compressed (good for detection, bad for
    // telling a downbeat from a ghost note), so mix in how loud the attack actually is.
    if (!out.onsets.empty()) {
        size_t attack = std::max<size_t>(1, static_cast<size_t>(0.06 / out.hop));
        std::vector<float> peaks;
        peaks.reserve(out.onsets.size());
        for (auto const& o : out.onsets) {
            size_t i0 = static_cast<size_t>(o.time / out.hop);
            float peak = 0.f;
            for (size_t j = i0; j < std::min(frames, i0 + attack + 1); ++j) peak = std::max(peak, rms[j]);
            peaks.push_back(peak);
        }
        float ref = percentile(peaks, 0.95);
        for (size_t k = 0; k < out.onsets.size(); ++k) {
            float loud = ref > 1e-9f ? std::clamp(peaks[k] / ref, 0.f, 1.f) : 0.5f;
            out.onsets[k].strength = std::clamp(0.35f * out.onsets[k].strength + 0.65f * loud, 0.f, 1.f);
        }
    }

    // ---- tempo via autocorrelation of the (mean removed) envelope with a log-normal prior at 120 BPM
    double meanEnv = std::accumulate(env.begin(), env.end(), 0.0) / static_cast<double>(frames);
    std::vector<float> centered(frames);
    for (size_t i = 0; i < frames; ++i) centered[i] = static_cast<float>(env[i] - meanEnv);
    auto acf = [&](size_t lag) {
        double s = 0.0;
        for (size_t i = lag; i < frames; ++i) s += static_cast<double>(centered[i]) * centered[i - lag];
        return s / static_cast<double>(frames - lag);
    };
    double var = acf(0);
    size_t lagMin = std::max<size_t>(2, static_cast<size_t>(60.0 / 210.0 / out.hop));
    size_t lagMax = std::min(frames / 3, static_cast<size_t>(60.0 / 55.0 / out.hop) + 1);
    if (var > 0 && lagMax > lagMin + 2) {
        std::vector<double> score(lagMax + 2, 0.0), raw(lagMax + 2, 0.0);
        for (size_t lag = lagMin; lag <= lagMax + 1; ++lag) raw[lag] = acf(lag) / var;
        double best = -1e300;
        size_t bestLag = 0;
        for (size_t lag = lagMin; lag <= lagMax; ++lag) {
            double bpm = 60.0 / (static_cast<double>(lag) * out.hop);
            double octaves = std::log2(bpm / 120.0);
            double prior = std::exp(-0.5 * octaves * octaves / (0.9 * 0.9));
            // reward lags whose double also correlates (metrical consistency)
            double harmonic = 2 * lag <= lagMax + 1 ? 0.5 * std::max(0.0, acf(2 * lag) / var) : 0.0;
            score[lag] = (std::max(0.0, raw[lag]) + harmonic) * prior;
            if (score[lag] > best) { best = score[lag]; bestLag = lag; }
        }
        if (bestLag > 0) {
            double refined = static_cast<double>(bestLag);
            if (bestLag > lagMin && bestLag < lagMax) {
                double a = raw[bestLag - 1], b = raw[bestLag], c = raw[bestLag + 1];
                double denom = a - 2 * b + c;
                if (std::abs(denom) > 1e-9) refined += std::clamp(0.5 * (a - c) / denom, -0.5, 0.5);
            }
            out.bpm = 60.0 / (refined * out.hop);
            out.beatConfidence = std::clamp(raw[bestLag], 0.0, 1.0);
        }
    }

    // ---- beat grid: fine tempo + phase search on the onsets, then a least-squares fit.
    // The ACF lag is quantised to the hop (~1% at 145 BPM), which is up to a third of a
    // second of drift by the end of a typical level, so it only seeds this search.
    if (out.bpm > 0) {
        double period = 60.0 / out.bpm;
        double bestPhase = 0.0;
        auto gridScore = [&](double p, double& phaseOut) {
            // circular histogram of onset phases, 2 ms bins, triangular kernel of +-20 ms
            double const bin = 0.002;
            int bins = std::max(8, static_cast<int>(p / bin));
            std::vector<double> h(static_cast<size_t>(bins), 0.0);
            int spread = static_cast<int>(0.02 / bin);
            for (auto const& o : out.onsets) {
                double r = std::fmod(o.time, p);
                int c = static_cast<int>(r / p * bins);
                for (int d = -spread; d <= spread; ++d) {
                    int idx = ((c + d) % bins + bins) % bins;
                    h[static_cast<size_t>(idx)] += o.strength * (1.0 - std::abs(d) / static_cast<double>(spread + 1));
                }
            }
            size_t bi = static_cast<size_t>(std::max_element(h.begin(), h.end()) - h.begin());
            phaseOut = (static_cast<double>(bi) + 0.5) / bins * p;
            return h[bi];
        };
        if (out.onsets.size() >= 8) {
            double bestScore = -1.0, bestBpm = out.bpm;
            for (double rel = -0.02; rel <= 0.02 + 1e-12; rel += 0.0002) {
                double bpm = out.bpm * (1.0 + rel);
                double ph = 0.0;
                double sc = gridScore(60.0 / bpm, ph);
                if (sc > bestScore) { bestScore = sc; bestBpm = bpm; bestPhase = ph; }
            }
            // songs are usually written at a whole (or half) BPM: take it if it fits as well
            for (double cand : {std::round(bestBpm), std::round(bestBpm * 2.0) / 2.0}) {
                double ph = 0.0;
                if (std::abs(cand - bestBpm) / bestBpm < 0.004 && gridScore(60.0 / cand, ph) >= 0.97 * bestScore) {
                    bestBpm = cand;
                    bestPhase = ph;
                    break;
                }
            }
            period = 60.0 / bestBpm;
        } else {
            double bestScore = -1.0;
            int steps = std::max(8, static_cast<int>(period / out.hop));
            for (int s = 0; s < steps; ++s) {
                double phase = period * static_cast<double>(s) / static_cast<double>(steps);
                double sc = 0.0;
                for (double t = phase; t < out.duration; t += period) {
                    sc += std::max({out.envelopeAt(t - out.hop), out.envelopeAt(t), out.envelopeAt(t + out.hop)});
                }
                if (sc > bestScore) { bestScore = sc; bestPhase = phase; }
            }
        }

        // least-squares polish of the phase (and tempo, unless it was snapped to a whole BPM)
        bool snapped = std::abs(60.0 / period - std::round(60.0 / period * 2.0) / 2.0) < 1e-9;
        for (int iter = 0; iter < 2 && out.onsets.size() >= 8; ++iter) {
            double sw = 0, sk = 0, st = 0, skk = 0, skt = 0, sres = 0;
            int used = 0;
            for (auto const& o : out.onsets) {
                double k = std::round((o.time - bestPhase) / period);
                double err = o.time - (bestPhase + k * period);
                if (std::abs(err) > 0.03) continue;
                double w = o.strength;
                sw += w; sk += w * k; st += w * o.time; skk += w * k * k; skt += w * k * o.time; sres += w * err;
                ++used;
            }
            if (used < 8 || sw <= 0) break;
            if (snapped) {
                bestPhase += sres / sw;
                continue;
            }
            double denom = sw * skk - sk * sk;
            if (std::abs(denom) < 1e-9) break;
            double p = (sw * skt - sk * st) / denom;
            if (!(p > 0) || std::abs(p - period) > 0.002 * period) break;
            period = p;
            bestPhase = (st - p * sk) / sw;
        }
        bestPhase = std::fmod(bestPhase, period);
        if (bestPhase < 0) bestPhase += period;
        out.bpm = 60.0 / period;
        out.beatOffset = bestPhase;

        // downbeat: the beat (mod 4) with the most accented energy
        double downScore[4] = {0, 0, 0, 0};
        int64_t k = 0;
        for (double t = bestPhase; t < out.duration; t += period, ++k) {
            float e = out.envelopeAt(t);
            downScore[k % 4] += e * (0.5 + out.intensityAt(t));
        }
        out.downbeatIndex = static_cast<int>(std::max_element(downScore, downScore + 4) - downScore);
    }

    out.valid = true;
    return out;
}

} // namespace mc
