// Resto Raider - settings, validation, persistence, and smooth tick engine.
#pragma once
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <system_error>

#include "rr_core.h"

namespace rr {

constexpr int kConfigVersion = 2;

struct Settings {
    bool enabled = false;                 // off until the user turns it on
    bool arcRaidersOnly = true;           // strict: only activate when PioneerGame.exe runs
    bool foregroundOnly = true;           // reset immediately on Alt+Tab to Discord/browser/desktop
    int intervalMs = 1000;                 // 500 ms default for responsive yet lightweight sampling
    SamplingMode samplingMode = SamplingMode::HudSafe;
    int regionSize = kRegionSize;         // 32x32 default (16..64)
    bool outlierRejection = true;         // ignore isolated HUD/flash spikes across regions
    int outlierThreshold = 60;            // luma units from inter-region median
    int weights[kRegionCount] = {1, 1, 1, 1, 1};  // TL, TR, Center, BL, BR (0-10)

    // Calibrated from reference Brighter (2.00/1.10/70) + Metro luma (~7)
    // and reference Normal (1.00/1.00/50) for outdoor neutral.
    Profile dark{1.30, 1.10, 70.0, 35.0};
    Profile bright{1.00, 1.00, 50.0, 0.0};
    int calDark = 15;                     // 0-255 value that maps to 0 %
    int calBright = 50;                  // 0-255 value that maps to 100 %

    // Temporal smoothing & outdoor stability
    double tauDarkenSec = 0.8;            // EMA time constant when entering dark scenes
    double tauBrightenSec = 1.5;          // slower EMA when brightening outdoors (anti-pumping)
    double deadband = 6.0;                // luma deadband/hysteresis around committed brightness
    double maxGammaPerSec = 0.80;         // slew-rate cap (gamma units / sec)
    double maxContrastPerSec = 0.25;      // slew-rate cap (contrast units / sec)
    double maxVibrancePerSec = 20.0;      // slew-rate cap (vibrance % / sec)
    double maxShadowPerSec = 40.0;        // slew-rate cap (shadow boost / sec)

    bool startWithWindows = false;        // off by default
    bool backgroundMode = true;           // close button hides to tray
};

constexpr double kGammaMin = 0.5, kGammaMax = 3.0;
constexpr double kContrastMin = 0.5, kContrastMax = 1.5;
constexpr double kVibMin = 0.0, kVibMax = 100.0;
constexpr double kShadowMin = 0.0, kShadowMax = 100.0;

inline double sane(double v, double lo, double hi, double dflt) {
    if (!std::isfinite(v)) return dflt;
    return std::clamp(v, lo, hi);
}

// Clamp every field into its valid range. Returns true if anything was changed.
inline bool sanitize(Settings& s) {
    const Settings before = s;
    const Settings d;
    s.intervalMs = std::clamp(s.intervalMs, kMinIntervalMs, kMaxIntervalMs);
    s.regionSize = std::clamp(s.regionSize, kMinRegionSize, kMaxRegionSize);
    s.outlierThreshold = std::clamp(s.outlierThreshold, 10, 255);
    for (int i = 0; i < kRegionCount; ++i) s.weights[i] = std::clamp(s.weights[i], 0, kMaxWeight);
    auto fix = [](Profile& p, const Profile& dp) {
        p.gamma = sane(p.gamma, kGammaMin, kGammaMax, dp.gamma);
        p.contrast = sane(p.contrast, kContrastMin, kContrastMax, dp.contrast);
        p.vibrance = sane(p.vibrance, kVibMin, kVibMax, dp.vibrance);
        p.shadowBoost = sane(p.shadowBoost, kShadowMin, kShadowMax, dp.shadowBoost);
    };
    fix(s.dark, d.dark);
    fix(s.bright, d.bright);
    s.calDark = std::clamp(s.calDark, 0, 255);
    s.calBright = std::clamp(s.calBright, 0, 255);
    if (s.calBright - s.calDark < 10) { s.calDark = d.calDark; s.calBright = d.calBright; }

    s.tauDarkenSec = sane(s.tauDarkenSec, 0.0, 30.0, d.tauDarkenSec);
    s.tauBrightenSec = sane(s.tauBrightenSec, 0.0, 30.0, d.tauBrightenSec);
    s.deadband = sane(s.deadband, 0.0, 40.0, d.deadband);
    s.maxGammaPerSec = sane(s.maxGammaPerSec, 0.05, 10.0, d.maxGammaPerSec);
    s.maxContrastPerSec = sane(s.maxContrastPerSec, 0.02, 5.0, d.maxContrastPerSec);
    s.maxVibrancePerSec = sane(s.maxVibrancePerSec, 1.0, 200.0, d.maxVibrancePerSec);
    s.maxShadowPerSec = sane(s.maxShadowPerSec, 1.0, 200.0, d.maxShadowPerSec);

    const bool same =
        before.intervalMs == s.intervalMs && before.regionSize == s.regionSize &&
        before.outlierThreshold == s.outlierThreshold &&
        before.calDark == s.calDark && before.calBright == s.calBright &&
        before.tauDarkenSec == s.tauDarkenSec && before.tauBrightenSec == s.tauBrightenSec &&
        before.deadband == s.deadband && before.maxGammaPerSec == s.maxGammaPerSec &&
        before.maxContrastPerSec == s.maxContrastPerSec &&
        before.maxVibrancePerSec == s.maxVibrancePerSec &&
        before.maxShadowPerSec == s.maxShadowPerSec &&
        before.dark.gamma == s.dark.gamma && before.dark.contrast == s.dark.contrast &&
        before.dark.vibrance == s.dark.vibrance && before.dark.shadowBoost == s.dark.shadowBoost &&
        before.bright.gamma == s.bright.gamma && before.bright.contrast == s.bright.contrast &&
        before.bright.vibrance == s.bright.vibrance && before.bright.shadowBoost == s.bright.shadowBoost &&
        std::equal(before.weights, before.weights + kRegionCount, s.weights);
    return !same;
}

// ---- Persistence -----------------------------------------------------------
enum class LoadStatus { Ok, Missing, Repaired, Corrupt, NewerVersion };

inline std::string serialize(const Settings& s) {
    std::ostringstream o;
    o.imbue(std::locale::classic());
    o << "# Resto Raider settings\n"
      << "version=" << kConfigVersion << "\n"
      << "enabled=" << s.enabled << "\n"
      << "arc_raiders_only=" << s.arcRaidersOnly << "\n"
      << "foreground_only=" << s.foregroundOnly << "\n"
      << "interval_ms=" << s.intervalMs << "\n"
      << "sampling_mode=" << (s.samplingMode == SamplingMode::HudSafe ? "hud_safe" : "legacy_corners") << "\n"
      << "region_size=" << s.regionSize << "\n"
      << "outlier_rejection=" << s.outlierRejection << "\n"
      << "outlier_threshold=" << s.outlierThreshold << "\n"
      << "weight_tl=" << s.weights[TopLeft] << "\nweight_tr=" << s.weights[TopRight]
      << "\nweight_center=" << s.weights[Center] << "\nweight_bl=" << s.weights[BottomLeft]
      << "\nweight_br=" << s.weights[BottomRight] << "\n"
      << "dark_gamma=" << s.dark.gamma << "\ndark_contrast=" << s.dark.contrast
      << "\ndark_vibrance=" << s.dark.vibrance << "\ndark_shadow_boost=" << s.dark.shadowBoost << "\n"
      << "bright_gamma=" << s.bright.gamma << "\nbright_contrast=" << s.bright.contrast
      << "\nbright_vibrance=" << s.bright.vibrance << "\nbright_shadow_boost=" << s.bright.shadowBoost << "\n"
      << "cal_dark=" << s.calDark << "\ncal_bright=" << s.calBright << "\n"
      << "tau_darken_sec=" << s.tauDarkenSec << "\ntau_brighten_sec=" << s.tauBrightenSec << "\n"
      << "deadband=" << s.deadband << "\n"
      << "max_gamma_per_sec=" << s.maxGammaPerSec << "\nmax_contrast_per_sec=" << s.maxContrastPerSec << "\n"
      << "max_vibrance_per_sec=" << s.maxVibrancePerSec << "\nmax_shadow_per_sec=" << s.maxShadowPerSec << "\n"
      << "start_with_windows=" << s.startWithWindows << "\n"
      << "background_mode=" << s.backgroundMode << "\n";
    return o.str();
}

inline bool parseInt(const std::string& v, int& out) {
    int x = 0;
    auto r = std::from_chars(v.data(), v.data() + v.size(), x);
    if (r.ec != std::errc() || r.ptr != v.data() + v.size()) return false;
    out = x;
    return true;
}
inline bool parseDouble(const std::string& v, double& out) {
    double x = 0;
    auto r = std::from_chars(v.data(), v.data() + v.size(), x);
    if (r.ec != std::errc() || r.ptr != v.data() + v.size() || !std::isfinite(x)) return false;
    out = x;
    return true;
}

// Parses settings text (supports v1 and v2). `bad` counts unparsable values.
inline LoadStatus parseSettings(const std::string& text, Settings& s, int& bad) {
    bad = 0;
    s = Settings{};
    if (text.size() > 65536 || text.find('\0') != std::string::npos) return LoadStatus::Corrupt;
    std::map<std::string, std::string> kv;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        kv[line.substr(0, eq)] = line.substr(eq + 1);
    }
    int ver = 0;
    if (!kv.count("version") || !parseInt(kv["version"], ver) || ver < 1) return LoadStatus::Corrupt;
    if (ver > kConfigVersion) return LoadStatus::NewerVersion;

    auto geti = [&](const char* k, int& dst) {
        auto it = kv.find(k);
        if (it == kv.end()) return;
        int x;
        if (parseInt(it->second, x)) dst = x; else ++bad;
    };
    auto getd = [&](const char* k, double& dst) {
        auto it = kv.find(k);
        if (it == kv.end()) return;
        double x;
        if (parseDouble(it->second, x)) dst = x; else ++bad;
    };
    auto getb = [&](const char* k, bool& dst) {
        int x = dst;
        geti(k, x);
        dst = x != 0;
    };
    getb("enabled", s.enabled);
    getb("arc_raiders_only", s.arcRaidersOnly);
    getb("foreground_only", s.foregroundOnly);
    geti("interval_ms", s.intervalMs);
    if (auto it = kv.find("sampling_mode"); it != kv.end()) {
        if (it->second == "hud_safe") s.samplingMode = SamplingMode::HudSafe;
        else if (it->second == "legacy_corners") s.samplingMode = SamplingMode::LegacyCorners;
        else ++bad;
    }
    geti("region_size", s.regionSize);
    getb("outlier_rejection", s.outlierRejection);
    geti("outlier_threshold", s.outlierThreshold);
    geti("weight_tl", s.weights[TopLeft]);
    geti("weight_tr", s.weights[TopRight]);
    geti("weight_center", s.weights[Center]);
    geti("weight_bl", s.weights[BottomLeft]);
    geti("weight_br", s.weights[BottomRight]);
    getd("dark_gamma", s.dark.gamma);
    getd("dark_contrast", s.dark.contrast);
    getd("dark_vibrance", s.dark.vibrance);
    getd("dark_shadow_boost", s.dark.shadowBoost);
    getd("bright_gamma", s.bright.gamma);
    getd("bright_contrast", s.bright.contrast);
    getd("bright_vibrance", s.bright.vibrance);
    getd("bright_shadow_boost", s.bright.shadowBoost);
    geti("cal_dark", s.calDark);
    geti("cal_bright", s.calBright);
    getd("tau_darken_sec", s.tauDarkenSec);
    getd("tau_brighten_sec", s.tauBrightenSec);
    getd("deadband", s.deadband);
    getd("max_gamma_per_sec", s.maxGammaPerSec);
    getd("max_contrast_per_sec", s.maxContrastPerSec);
    getd("max_vibrance_per_sec", s.maxVibrancePerSec);
    getd("max_shadow_per_sec", s.maxShadowPerSec);
    getb("start_with_windows", s.startWithWindows);
    getb("background_mode", s.backgroundMode);
    const bool clamped = sanitize(s);
    return (bad > 0 || clamped) ? LoadStatus::Repaired : LoadStatus::Ok;
}

inline bool readFile(const std::filesystem::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

// Atomic save: write temp file, then rename over the target.
inline bool saveSettings(const std::filesystem::path& path, const Settings& s) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << serialize(s);
        if (!f.good()) return false;
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        std::filesystem::rename(tmp, path, ec);
    }
    return !ec;
}

inline LoadStatus loadSettings(const std::filesystem::path& path, Settings& s) {
    std::string text;
    if (!readFile(path, text)) { s = Settings{}; return LoadStatus::Missing; }
    int bad = 0;
    const LoadStatus st = parseSettings(text, s, bad);
    if (st == LoadStatus::Corrupt || st == LoadStatus::NewerVersion) {
        s = Settings{};
        auto aside = path;
        aside += (st == LoadStatus::Corrupt) ? ".corrupt" : ".newer";
        std::error_code ec;
        std::filesystem::remove(aside, ec);
        std::filesystem::rename(path, aside, ec);
    }
    return st;
}

// ---- Engine ----------------------------------------------------------------
struct TickResult {
    bool measured = false;         // false only if all weights are 0
    double rawBrightness = 0;      // instantaneous weighted 0-255
    double filteredBrightness = 0; // after asymmetric EMA
    double brightness = 0;         // committed brightness after deadband (0-255)
    double percent = 0;            // 0-100 after calibration
    Profile target{};              // values to display / apply (after slew-rate limiting)
    bool applyNeeded = false;      // true only if differs from last *applied* values
    bool darkLeaning = true;       // percent < 50
};

class Engine {
public:
    explicit Engine(const Settings& s = Settings{}) : s_(s) { sanitize(s_); }
    void setSettings(const Settings& s) { s_ = s; sanitize(s_); reset(); }
    const Settings& settings() const { return s_; }
    void reset() { hasCurrent_ = hasApplied_ = hasFilter_ = false; }

    TickResult process(const int medians[kRegionCount]) {
        TickResult r;
        const bool ok = s_.outlierRejection
            ? robustWeightedBrightness(medians, s_.weights, r.rawBrightness, s_.outlierThreshold)
            : weightedBrightness(medians, s_.weights, r.rawBrightness);
        if (!ok) return r;
        r.measured = true;

        const double dt = std::max(0.05, s_.intervalMs / 1000.0);

        // Stage 1: Asymmetric EMA on sampled brightness
        if (!hasFilter_) {
            filteredBrightness_ = r.rawBrightness;
            committedBrightness_ = r.rawBrightness;
            hasFilter_ = true;
        } else {
            const bool darkening = r.rawBrightness < filteredBrightness_;
            const double tau = darkening ? s_.tauDarkenSec : s_.tauBrightenSec;
            const double alpha = (tau <= 0.001) ? 1.0 : (1.0 - std::exp(-dt / tau));
            filteredBrightness_ += alpha * (r.rawBrightness - filteredBrightness_);

            // Stage 2: Deadband / hysteresis to suppress outdoor camera-pan jitter,
            // while still allowing full saturation at calDark / calBright endpoints.
            const double diff = filteredBrightness_ - committedBrightness_;
            if (filteredBrightness_ <= s_.calDark || filteredBrightness_ >= s_.calBright) {
                committedBrightness_ = filteredBrightness_;
            } else if (std::fabs(diff) > s_.deadband) {
                committedBrightness_ = filteredBrightness_ - (diff > 0 ? s_.deadband : -s_.deadband);
            }
        }

        r.filteredBrightness = filteredBrightness_;
        r.brightness = committedBrightness_;
        r.percent = normalizePercent(committedBrightness_, s_.calDark, s_.calBright);
        r.darkLeaning = r.percent < 50.0;

        Profile desired = interpolate(s_.dark, s_.bright, r.percent);

        // Stage 3: Slew-rate limiting per update
        Profile t = desired;
        if (hasCurrent_) {
            auto stepToward = [](double cur, double dst, double maxStep) {
                const double d = dst - cur;
                if (std::fabs(d) <= maxStep) return dst;
                return cur + (d > 0 ? maxStep : -maxStep);
            };
            t.gamma       = stepToward(current_.gamma,       desired.gamma,       s_.maxGammaPerSec * dt);
            t.contrast    = stepToward(current_.contrast,    desired.contrast,    s_.maxContrastPerSec * dt);
            t.vibrance    = stepToward(current_.vibrance,    desired.vibrance,    s_.maxVibrancePerSec * dt);
            t.shadowBoost = stepToward(current_.shadowBoost, desired.shadowBoost, s_.maxShadowPerSec * dt);
        }

        current_ = t;
        hasCurrent_ = true;
        r.target = t;
        r.applyNeeded = !hasApplied_ || profileChanged(t, lastApplied_, thr_);
        return r;
    }

    // Call only after the display backend accepted the values.
    void notifyApplied(const Profile& p) { lastApplied_ = p; hasApplied_ = true; }

private:
    Settings s_;
    Thresholds thr_;
    double filteredBrightness_ = 0.0, committedBrightness_ = 0.0;
    Profile current_{}, lastApplied_{};
    bool hasFilter_ = false, hasCurrent_ = false, hasApplied_ = false;
};

}  // namespace rr
