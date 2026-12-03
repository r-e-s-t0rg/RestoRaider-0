// Resto Raider - core Auto-Brightness engine.
// Portable C++17, no OS dependencies, so it can be unit-tested anywhere.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace rr {

constexpr int kRegionSize = 32;       // default: 32x32 px per zone
constexpr int kMinRegionSize = 16;
constexpr int kMaxRegionSize = 64;
constexpr int kRegionCount = 5;
constexpr int kMinIntervalMs = 200;   // 5 Hz maximum rate
constexpr int kMaxIntervalMs = 10000;
constexpr int kMaxWeight = 10;        // weights 0-10

// Order is part of the config format and the UI; do not reorder.
enum Region { TopLeft = 0, TopRight = 1, Center = 2, BottomLeft = 3, BottomRight = 4 };

enum class SamplingMode {
    HudSafe = 0,        // Avoids ARC Raiders bottom-left/right HUD, top-center compass, top-right overlay
    LegacyCorners = 1   // Original 5% edge inset
};

struct Rect { int x, y, w, h; };

struct Profile {
    double gamma = 1.0;       // 1.0 = neutral
    double contrast = 1.0;    // 1.0 = neutral
    double vibrance = 50.0;   // percent, 50 = neutral (applied via GPU vendor backend when supported)
    double shadowBoost = 0.0; // 0-100, localized shadow-toe lift (0 = off)
};

struct Thresholds {           // change-suppression thresholds (avoids spamming driver LUT)
    double gamma = 0.015;
    double contrast = 0.01;
    double vibrance = 1.0;
    double shadowBoost = 1.5;
};

// ---- Sampling geometry -----------------------------------------------------
// HudSafe places the 4 outer 32x32 zones at 12% horizontal inset and 12% / 58%
// vertical positions so ARC Raiders' bottom-left health/shield bars, bottom-right
// weapon/ammo HUD, top-center compass, and top-right telemetry are excluded while
// preserving 5-zone environmental coverage.
inline std::array<Rect, kRegionCount> computeRegions(int sw, int sh,
                                                     SamplingMode mode = SamplingMode::HudSafe,
                                                     int regionSize = kRegionSize) {
    const int s = std::clamp(regionSize, kMinRegionSize, kMaxRegionSize);
    auto clampx = [&](int v) { return std::clamp(v, 0, std::max(0, sw - s)); };
    auto clampy = [&](int v) { return std::clamp(v, 0, std::max(0, sh - s)); };
    std::array<Rect, kRegionCount> r{};
    if (mode == SamplingMode::LegacyCorners) {
        const int ix = std::max(0, sw / 20), iy = std::max(0, sh / 20);
        r[TopLeft]     = {clampx(ix),              clampy(iy),              s, s};
        r[TopRight]    = {clampx(sw - ix - s),     clampy(iy),              s, s};
        r[Center]      = {clampx(sw / 2 - s / 2),  clampy(sh / 2 - s / 2),  s, s};
        r[BottomLeft]  = {clampx(ix),              clampy(sh - iy - s),     s, s};
        r[BottomRight] = {clampx(sw - ix - s),     clampy(sh - iy - s),     s, s};
    } else {
        const int ix = std::max(0, (sw * 24) / 100);
        const int topY = std::max(0, (sh * 14) / 100);
        const int lowerY = std::max(0, (sh * 62) / 100);
        r[TopLeft]     = {clampx(ix),              clampy(topY),            s, s};
        r[TopRight]    = {clampx(sw - ix - s),     clampy(topY),            s, s};
        r[Center]      = {clampx(sw / 2 - s / 2),  clampy((sh * 42) / 100 - s / 2), s, s};
        r[BottomLeft]  = {clampx(ix),              clampy(lowerY),          s, s};
        r[BottomRight] = {clampx(sw - ix - s),     clampy(lowerY),          s, s};
    }
    return r;
}

// ---- Brightness ------------------------------------------------------------
// Per-pixel brightness = Rec.601 luma, integer math, range 0-255.
inline int luma(uint8_t r, uint8_t g, uint8_t b) {
    return (299 * r + 587 * g + 114 * b + 500) / 1000;
}

// Exact median of n values given as a 256-bin histogram (no allocation).
// For even n this returns the lower of the two middle values.
inline int medianFromHistogram(const uint32_t hist[256], uint32_t n) {
    if (n == 0) return 0;
    const uint32_t rank = (n - 1) / 2;  // 0-based
    uint32_t cum = 0;
    for (int v = 0; v < 256; ++v) {
        cum += hist[v];
        if (cum > rank) return v;
    }
    return 255;
}

// Median brightness of a top-down BGRA pixel block. stride in bytes.
inline int regionMedianBGRA(const uint8_t* px, int stride, int w, int h) {
    uint32_t hist[256] = {};
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = px + static_cast<size_t>(y) * stride;
        for (int x = 0; x < w; ++x, row += 4) ++hist[luma(row[2], row[1], row[0])];
    }
    return medianFromHistogram(hist, static_cast<uint32_t>(w) * h);
}

// Weighted mean of region medians. Returns false if every weight is 0.
inline bool weightedBrightness(const int medians[kRegionCount], const int weights[kRegionCount],
                               double& out) {
    double sum = 0, wsum = 0;
    for (int i = 0; i < kRegionCount; ++i) {
        const int w = std::clamp(weights[i], 0, kMaxWeight);
        sum += static_cast<double>(w) * medians[i];
        wsum += w;
    }
    if (wsum <= 0) return false;
    out = sum / wsum;
    return true;
}

// Robust weighted mean: computes the median of active regions first, then ignores
// isolated outlier regions deviating by more than `outlierThreshold` luma units
// (e.g., a flashlight, muzzle flash, or stray HUD element). Falls back to plain
// weightedBrightness if fewer than 3 regions are active or all are rejected.
inline bool robustWeightedBrightness(const int medians[kRegionCount], const int weights[kRegionCount],
                                     double& out, int outlierThreshold = 60) {
    int activeVals[kRegionCount];
    int activeCount = 0;
    for (int i = 0; i < kRegionCount; ++i) {
        if (std::clamp(weights[i], 0, kMaxWeight) > 0) activeVals[activeCount++] = medians[i];
    }
    if (activeCount == 0) return false;
    if (activeCount < 3 || outlierThreshold <= 0) return weightedBrightness(medians, weights, out);

    for (int i = 1; i < activeCount; ++i) {
        const int key = activeVals[i];
        int j = i - 1;
        while (j >= 0 && activeVals[j] > key) { activeVals[j + 1] = activeVals[j]; --j; }
        activeVals[j + 1] = key;
    }
    const int refMedian = activeVals[activeCount / 2];

    double sum = 0, wsum = 0;
    for (int i = 0; i < kRegionCount; ++i) {
        const int w = std::clamp(weights[i], 0, kMaxWeight);
        if (w == 0) continue;
        if (std::abs(medians[i] - refMedian) <= outlierThreshold) {
            sum += static_cast<double>(w) * medians[i];
            wsum += w;
        }
    }
    if (wsum <= 0) return weightedBrightness(medians, weights, out);
    out = sum / wsum;
    return true;
}

// Map 0-255 brightness to 0-100 % using calibration: dark -> 0 %, bright -> 100 %.
inline double normalizePercent(double value, int calDark, int calBright) {
    if (calBright <= calDark) return 0.0;
    return std::clamp((value - calDark) / double(calBright - calDark), 0.0, 1.0) * 100.0;
}

// ---- Profiles --------------------------------------------------------------
inline double lerp(double a, double b, double t) { return a + (b - a) * t; }

// percent 0 -> dark profile, 100 -> bright profile; linear per parameter.
inline Profile interpolate(const Profile& dark, const Profile& bright, double percent) {
    const double t = std::clamp(percent, 0.0, 100.0) / 100.0;
    return {lerp(dark.gamma, bright.gamma, t),
            lerp(dark.contrast, bright.contrast, t),
            lerp(dark.vibrance, bright.vibrance, t),
            lerp(dark.shadowBoost, bright.shadowBoost, t)};
}

inline bool profileChanged(const Profile& a, const Profile& b, const Thresholds& t) {
    return std::fabs(a.gamma - b.gamma) >= t.gamma ||
           std::fabs(a.contrast - b.contrast) >= t.contrast ||
           std::fabs(a.vibrance - b.vibrance) >= t.vibrance ||
           std::fabs(a.shadowBoost - b.shadowBoost) >= t.shadowBoost;
}

// ---- Gamma ramp ------------------------------------------------------------
// 1. Gamma: y = x^(1/gamma)
// 2. Shadow Boost (when > 0): localized shadow-toe lift that raises deep darks
//    while pinning pure black (x=0 -> 0) and tapering to 0 in highlights.
// 3. Contrast: y = (y - 0.5)*contrast + 0.5
// 4. Lookup in user's saved baseline ramp (preserving ICC/DisplayCAL).
// 5. Monotonicity guard so Windows SetDeviceGammaRamp never rejects the ramp.
inline void buildRamp(const Profile& p, const uint16_t base[3][256], uint16_t out[3][256]) {
    const double g = p.gamma > 0.01 ? p.gamma : 0.01;
    const double sb = std::clamp(p.shadowBoost, 0.0, 100.0) / 100.0;
    for (int i = 0; i < 256; ++i) {
        double y = std::pow(i / 255.0, 1.0 / g);
        if (sb > 0.0) {
            const double lift = sb * 0.30 * std::pow(1.0 - y, 2.5) * (1.0 - std::exp(-y * 14.0));
            y = std::min(1.0, y + lift);
        }
        y = std::clamp((y - 0.5) * p.contrast + 0.5, 0.0, 1.0);
        const double pos = y * 255.0;
        const int lo = std::min(255, static_cast<int>(std::floor(pos + 1e-9)));
        const int hi = std::min(255, lo + 1);
        const double f = std::clamp(pos - lo, 0.0, 1.0);
        for (int c = 0; c < 3; ++c) {
            uint16_t val = static_cast<uint16_t>(std::lround(base[c][lo] * (1.0 - f) + base[c][hi] * f));
            if (i > 0 && val < out[c][i - 1]) val = out[c][i - 1];
            out[c][i] = val;
        }
    }
}

}  // namespace rr
