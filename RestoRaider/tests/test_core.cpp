// Resto Raider core tests. Plain asserts, no framework, runs on any OS.
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "../core/rr_engine.h"
#include "../core/rr_process.h"
#include "../core/rr_tray.h"

static int g_fail = 0, g_run = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_run;                                                                 \
        if (!(cond)) { ++g_fail; std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)
#define NEAR(a, b, eps) CHECK(std::fabs((a) - (b)) <= (eps))
#define TEST(name) static void name(); struct R_##name { R_##name() { tests().push_back({#name, name}); } } r_##name; static void name()

struct T { const char* n; void (*f)(); };
static std::vector<T>& tests() { static std::vector<T> v; return v; }

using namespace rr;
namespace fs = std::filesystem;

static void fillBGRA(std::vector<uint8_t>& b, int n, uint8_t gray) {
    b.assign(static_cast<size_t>(n) * 4, 0);
    for (int i = 0; i < n; ++i) { b[i*4] = b[i*4+1] = b[i*4+2] = gray; b[i*4+3] = 255; }
}

static Settings instantSettings() {
    Settings s;
    s.calDark = 20;
    s.calBright = 180;
    s.tauDarkenSec = 0.0;
    s.tauBrightenSec = 0.0;
    s.deadband = 0.0;
    s.maxGammaPerSec = 10.0;
    s.maxContrastPerSec = 5.0;
    s.maxVibrancePerSec = 200.0;
    s.maxShadowPerSec = 200.0;
    s.dark.gamma = 1.6;
    s.outlierRejection = false;
    return s;
}

TEST(regions_are_five_32x32_and_inside_screen) {
    const int res[][2] = {{1920,1080},{2560,1440},{3840,2160},{1366,768},{800,600}};
    for (auto& r : res) {
        for (SamplingMode mode : {SamplingMode::HudSafe, SamplingMode::LegacyCorners}) {
            auto reg = computeRegions(r[0], r[1], mode, 32);
            CHECK(reg.size() == 5);
            for (int i = 0; i < 5; ++i) {
                CHECK(reg[i].w == 32 && reg[i].h == 32);
                CHECK(reg[i].x >= 0 && reg[i].y >= 0);
                CHECK(reg[i].x + 32 <= r[0] && reg[i].y + 32 <= r[1]);
            }
            CHECK(reg[TopLeft].x < reg[Center].x && reg[Center].x < reg[TopRight].x);
            CHECK(reg[TopLeft].y < reg[Center].y && reg[Center].y < reg[BottomLeft].y);
            CHECK(reg[TopLeft].x == reg[BottomLeft].x && reg[TopRight].x == reg[BottomRight].x);
            CHECK(std::abs(reg[Center].x + 16 - r[0] / 2) <= 1);
            if (mode == SamplingMode::LegacyCorners) CHECK(std::abs(reg[Center].y + 16 - r[1] / 2) <= 1);
        }
    }
}

TEST(hud_safe_regions_avoid_bottom_corners_and_scale_size) {
    auto safe = computeRegions(1920, 1080, SamplingMode::HudSafe, 24);
    auto legacy = computeRegions(1920, 1080, SamplingMode::LegacyCorners, 32);
    CHECK(safe[BottomLeft].w == 24 && safe[BottomLeft].h == 24);
    // HudSafe bottom regions sit well above the bottom-left/right HUD corners
    CHECK(safe[BottomLeft].y < legacy[BottomLeft].y - 200);
    CHECK(safe[BottomRight].y < legacy[BottomRight].y - 200);
    CHECK(safe[BottomLeft].x > legacy[BottomLeft].x);
    CHECK(safe[BottomRight].x < legacy[BottomRight].x);
}

TEST(median_basic_and_outlier_robustness) {
    uint32_t h[256] = {};
    h[10] = 3; h[20] = 1; h[30] = 3;
    CHECK(medianFromHistogram(h, 7) == 20);
    uint32_t h2[256] = {};
    h2[100] = 1000; h2[255] = 24;
    CHECK(medianFromHistogram(h2, 1024) == 100);
    uint32_t h3[256] = {};
    h3[5] = 2; h3[9] = 2;
    CHECK(medianFromHistogram(h3, 4) == 5);
    uint32_t h4[256] = {};
    CHECK(medianFromHistogram(h4, 0) == 0);
}

TEST(median_is_not_the_mean) {
    std::vector<uint8_t> b(1024 * 4, 0);
    for (int i = 600; i < 1024; ++i) { b[i*4] = b[i*4+1] = b[i*4+2] = 255; }
    CHECK(regionMedianBGRA(b.data(), 32 * 4, 32, 32) == 0);
}

TEST(region_median_uniform_and_channel_order) {
    std::vector<uint8_t> b;
    fillBGRA(b, 1024, 77);
    CHECK(regionMedianBGRA(b.data(), 128, 32, 32) == 77);
    for (int i = 0; i < 1024; ++i) { b[i*4] = 0; b[i*4+1] = 0; b[i*4+2] = 255; }
    CHECK(regionMedianBGRA(b.data(), 128, 32, 32) == luma(255, 0, 0));
    CHECK(luma(255, 0, 0) == 76 && luma(0, 255, 0) == 150 && luma(0, 0, 255) == 29);
    CHECK(luma(255,255,255) == 255 && luma(0,0,0) == 0);
}

TEST(region_median_respects_stride) {
    const int stride = 40 * 4;
    std::vector<uint8_t> b(static_cast<size_t>(stride) * 32, 255);
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 32; ++x) { uint8_t* p = &b[y*stride + x*4]; p[0]=p[1]=p[2]=77; p[3]=255; }
    CHECK(regionMedianBGRA(b.data(), stride, 32, 32) == 77);
}

TEST(weighted_brightness_defaults_and_weights_0_to_10) {
    const int def[5] = {1, 1, 2, 1, 1};
    const int m[5] = {10, 20, 100, 30, 40};
    double v = 0;
    CHECK(weightedBrightness(m, def, v));
    NEAR(v, (10 + 20 + 200 + 30 + 40) / 6.0, 1e-9);
    const int w0[5] = {0, 1, 2, 1, 1};
    CHECK(weightedBrightness(m, w0, v));
    NEAR(v, (20 + 200 + 30 + 40) / 5.0, 1e-9);
    const int c[5] = {0, 0, 5, 0, 0};
    CHECK(weightedBrightness(m, c, v)); NEAR(v, 100.0, 1e-9);
    const int w10[5] = {10, 10, 10, 10, 10};
    CHECK(weightedBrightness(m, w10, v)); NEAR(v, 40.0, 1e-9);
    const int bad[5] = {-5, 0, 99, 0, 0};
    CHECK(weightedBrightness(m, bad, v)); NEAR(v, 100.0, 1e-9);
    const int z[5] = {0, 0, 0, 0, 0};
    CHECK(!weightedBrightness(m, z, v));
    for (int w = 0; w <= 10; ++w) {
        const int ww[5] = {1, 1, w, 1, 1};
        CHECK(weightedBrightness(m, ww, v));
        NEAR(v, (10 + 20 + 100.0 * w + 30 + 40) / (4 + w), 1e-9);
    }
}

TEST(robust_weighted_brightness_rejects_hud_or_flash_outlier) {
    const int w[5] = {1, 1, 2, 1, 1};
    // Dark Metro scene where BottomLeft hits a bright 220 HUD/flash spike
    const int m[5] = {7, 4, 7, 220, 7};
    double plain = 0, robust = 0;
    CHECK(weightedBrightness(m, w, plain));
    CHECK(robustWeightedBrightness(m, w, robust, 60));
    CHECK(plain > 40.0);
    NEAR(robust, (7 + 4 + 14 + 7) / 5.0, 1e-9);  // 6.4, outlier 220 excluded
}

TEST(normalize_and_calibration) {
    NEAR(normalizePercent(20, 20, 180), 0.0, 1e-9);
    NEAR(normalizePercent(180, 20, 180), 100.0, 1e-9);
    NEAR(normalizePercent(100, 20, 180), 50.0, 1e-9);
    NEAR(normalizePercent(0, 20, 180), 0.0, 1e-9);
    NEAR(normalizePercent(255, 20, 180), 100.0, 1e-9);
    NEAR(normalizePercent(50, 0, 255), 50.0 / 255.0 * 100.0, 1e-9);
    CHECK(normalizePercent(100, 180, 20) == 0.0);
    CHECK(normalizePercent(110, 100, 120) > normalizePercent(110, 0, 255));
}

TEST(profile_interpolation_gamma_contrast_vibrance_shadow) {
    Profile d{2.0, 1.2, 80, 40}, b{1.0, 1.0, 40, 0};
    auto p0 = interpolate(d, b, 0), p100 = interpolate(d, b, 100), p50 = interpolate(d, b, 50),
         p25 = interpolate(d, b, 25);
    NEAR(p0.gamma, 2.0, 1e-12);  NEAR(p0.contrast, 1.2, 1e-12);  NEAR(p0.vibrance, 80, 1e-12);  NEAR(p0.shadowBoost, 40, 1e-12);
    NEAR(p100.gamma, 1.0, 1e-12); NEAR(p100.contrast, 1.0, 1e-12); NEAR(p100.vibrance, 40, 1e-12); NEAR(p100.shadowBoost, 0, 1e-12);
    NEAR(p50.gamma, 1.5, 1e-12);  NEAR(p50.contrast, 1.1, 1e-12);  NEAR(p50.vibrance, 60, 1e-12);  NEAR(p50.shadowBoost, 20, 1e-12);
    NEAR(p25.gamma, 1.75, 1e-12); NEAR(p25.contrast, 1.15, 1e-12); NEAR(p25.vibrance, 70, 1e-12); NEAR(p25.shadowBoost, 30, 1e-12);
    NEAR(interpolate(d, b, -50).gamma, 2.0, 1e-12);
    NEAR(interpolate(d, b, 500).gamma, 1.0, 1e-12);
    double prev = 1e9;
    for (int i = 0; i <= 100; ++i) { double g = interpolate(d, b, i).gamma; CHECK(g <= prev + 1e-12); prev = g; }
}

TEST(dark_bright_profile_selection_end_to_end) {
    Settings s = instantSettings();
    Engine e(s);
    int dark[5] = {20,20,20,20,20}, bright[5] = {180,180,180,180,180}, mid[5] = {100,100,100,100,100};
    auto rd = e.process(dark);   CHECK(rd.measured && rd.darkLeaning);  NEAR(rd.target.gamma, s.dark.gamma, 1e-12);
    auto rb = e.process(bright); CHECK(rb.measured && !rb.darkLeaning); NEAR(rb.target.gamma, s.bright.gamma, 1e-12);
    auto rm = e.process(mid);    NEAR(rm.percent, 50.0, 1e-9);
    NEAR(rm.target.gamma, (s.dark.gamma + s.bright.gamma) / 2, 1e-12);

    Settings s2 = s; s2.weights[Center] = 10; s2.weights[0] = s2.weights[1] = s2.weights[3] = s2.weights[4] = 0;
    Engine e2(s2);
    int m2[5] = {180, 180, 20, 180, 180};
    CHECK(e2.process(m2).darkLeaning);
    Settings s3 = s; for (int& w : s3.weights) w = 0;
    CHECK(!Engine(s3).process(mid).measured);
}

TEST(gpu_update_suppression) {
    Settings s = instantSettings();
    Engine e(s);
    int m[5] = {100,100,100,100,100};
    auto r1 = e.process(m);
    CHECK(r1.applyNeeded);
    e.notifyApplied(r1.target);
    for (int i = 0; i < 50; ++i) { auto r = e.process(m); CHECK(!r.applyNeeded); }
    int tiny[5] = {101,101,101,101,101};
    CHECK(!e.process(tiny).applyNeeded);
    int big[5] = {30,30,30,30,30};
    auto rbg = e.process(big);
    CHECK(rbg.applyNeeded);
    CHECK(e.process(big).applyNeeded);
    e.notifyApplied(rbg.target);
    CHECK(!e.process(big).applyNeeded);
    bool applied = false;
    for (int v = 30; v <= 120 && !applied; ++v) { int d[5] = {v,v,v,v,v}; applied = e.process(d).applyNeeded; }
    CHECK(applied);
}

TEST(smoothing_asymmetric_deadband_and_outdoor_stability) {
    Settings s; // defaults: intervalMs=500, tauDarken=2.5, tauBrighten=4.5, deadband=6.0, maxGammaPerSec=0.35
    Engine e(s);

    // 1. Start outdoors at brightness 140
    int out140[5] = {74,74,74,74,74};
    auto r0 = e.process(out140);
    CHECK(r0.applyNeeded);
    e.notifyApplied(r0.target);

    // 2. Outdoor camera pan jitter within +/- 5 luma (inside deadband=6) -> zero updates
    for (int step = 0; step < 30; ++step) {
        int v = (step % 2 == 0) ? 70 : 78;
        int jitter[5] = {v, v, v, v, v};
        auto rj = e.process(jitter);
        CHECK(!rj.applyNeeded);
    }

    // 3. Enter dark Metro (luma=10): smooth & rate-limited, never jumps in 1 tick
    int metro[5] = {10,10,10,10,10};
    auto rDark1 = e.process(metro);
    CHECK(rDark1.target.gamma > r0.target.gamma);
    CHECK(rDark1.target.gamma - r0.target.gamma <= s.maxGammaPerSec * (s.intervalMs / 1000.0) + 1e-9);

    // Converges smoothly to dark profile over ~20 seconds (40 ticks at 500ms)
    double g = rDark1.target.gamma;
    for (int i = 0; i < 60; ++i) g = e.process(metro).target.gamma;
    NEAR(g, s.dark.gamma, 0.02);

    // 4. Asymmetric speed: darkening from 150->12 is faster than brightening 12->150
    Engine eDark(s), eBright(s);
    int b150[5] = {150,150,150,150,150}, b12[5] = {12,12,12,12,12};
    eDark.process(b150);
    eBright.process(b12);
    double dStep = 0, bStep = 0;
    for (int i = 0; i < 4; ++i) {
        dStep = std::fabs(eDark.process(b12).filteredBrightness - 150.0);
        bStep = std::fabs(eBright.process(b150).filteredBrightness - 12.0);
    }
    CHECK(dStep > bStep);
}

TEST(ramp_neutral_reproduces_baseline_and_preserves_calibration) {
    uint16_t base[3][256], out[3][256];
    for (int i = 0; i < 256; ++i) { base[0][i] = static_cast<uint16_t>(i * 257); base[1][i] = static_cast<uint16_t>(std::min(65535, i * 257 + 300)); base[2][i] = static_cast<uint16_t>((i * 257) / 2 + 100); }
    buildRamp(Profile{1.0, 1.0, 50, 0.0}, base, out);
    for (int c = 0; c < 3; ++c) for (int i = 0; i < 256; ++i) CHECK(out[c][i] == base[c][i]);
}

TEST(ramp_gamma_contrast_and_shadow_boost_behaviour) {
    uint16_t base[3][256], out[3][256], o2[3][256], oShadow[3][256];
    for (int i = 0; i < 256; ++i) base[0][i] = base[1][i] = base[2][i] = static_cast<uint16_t>(i * 257);
    buildRamp(Profile{2.0, 1.0, 50, 0.0}, base, out);
    CHECK(out[0][0] == 0 && out[0][255] == 65535);
    CHECK(out[0][128] > base[0][128]);
    for (int i = 1; i < 256; ++i) CHECK(out[0][i] >= out[0][i-1]);

    // Shadow boost lifts deep darks (i=10) much more than gamma alone, preserves pure black (i=0)
    buildRamp(Profile{2.0, 1.0, 50, 35.0}, base, oShadow);
    CHECK(oShadow[0][0] == 0);
    CHECK(oShadow[0][10] > out[0][10]);
    CHECK(oShadow[0][255] == 65535);
    for (int i = 1; i < 256; ++i) CHECK(oShadow[0][i] >= oShadow[0][i-1]);

    buildRamp(Profile{1.0, 1.4, 50, 0.0}, base, o2);
    CHECK(o2[0][64] < base[0][64] && o2[0][192] > base[0][192]);
    for (int i = 1; i < 256; ++i) CHECK(o2[0][i] >= o2[0][i-1]);
}

TEST(process_gate_pioneergame_matching_and_transitions) {
    CHECK(exeNameEquals(L"PioneerGame.exe", kTargetProcessExe));
    CHECK(exeNameEquals(L"pioneergame.EXE", kTargetProcessExe));
    CHECK(exeNameEquals(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Arc Raiders\\PioneerGame.exe", kTargetProcessExe));
    CHECK(!exeNameEquals(L"PioneerGameLauncher.exe", kTargetProcessExe));
    CHECK(!exeNameEquals(L"explorer.exe", kTargetProcessExe));
    CHECK(!exeNameEquals(L"", kTargetProcessExe));

    ProcessGate gate;
    CHECK(!gate.isTargetRunning());
    CHECK(!gate.shouldEngineRun(true, true));    // desktop: must NOT run
    CHECK(gate.shouldEngineRun(true, false));    // only if user explicitly disables ARC-only

    CHECK(gate.update(true) == ProcessTransition::Started);
    CHECK(gate.update(true) == ProcessTransition::None);
    CHECK(gate.shouldEngineRun(true, true));
    CHECK(!gate.shouldEngineRun(false, true));

    CHECK(gate.update(false) == ProcessTransition::Exited);
    CHECK(!gate.shouldEngineRun(true, true));    // exited/crashed: must stop immediately
}

TEST(sanitize_clamps_everything) {
    Settings s;
    s.intervalMs = 5; s.regionSize = 999;
    for (int& w : s.weights) w = 99;
    s.dark.gamma = 99; s.dark.contrast = -3; s.dark.shadowBoost = 500;
    s.bright.vibrance = 1e9; s.calDark = -4; s.calBright = 900;
    s.tauDarkenSec = -1; s.deadband = 999; s.maxGammaPerSec = 0;
    CHECK(sanitize(s));
    CHECK(s.intervalMs == kMinIntervalMs);
    CHECK(s.regionSize == kMaxRegionSize);
    for (int w : s.weights) CHECK(w == 10);
    CHECK(s.dark.gamma == kGammaMax && s.dark.contrast == kContrastMin && s.dark.shadowBoost == kShadowMax);
    CHECK(s.bright.vibrance == kVibMax);
    CHECK(s.calDark == 0 && s.calBright == 255);
    CHECK(s.tauDarkenSec == 0.0 && s.deadband == 40.0 && s.maxGammaPerSec == 0.05);
    s = Settings{}; s.intervalMs = 20000; sanitize(s); CHECK(s.intervalMs == kMaxIntervalMs);
    s = Settings{}; s.calDark = 100; s.calBright = 105; sanitize(s);
    CHECK(s.calBright - s.calDark >= 10);
    s = Settings{}; s.dark.gamma = std::nan(""); sanitize(s); CHECK(std::isfinite(s.dark.gamma));
    s = Settings{}; CHECK(!sanitize(s));
}

TEST(sampling_interval_bounds) {
    Settings s; s.intervalMs = 200; sanitize(s); CHECK(s.intervalMs == 200);
    s.intervalMs = 199; sanitize(s); CHECK(s.intervalMs == 200);
    s.intervalMs = 500; sanitize(s); CHECK(s.intervalMs == 1000);
    CHECK(Settings{}.intervalMs == 1000);
    CHECK(Settings{}.arcRaidersOnly);
    CHECK(!Settings{}.startWithWindows);
}

static fs::path tmpdir(const char* name) {
    auto p = fs::temp_directory_path() / (std::string("restoraider_test_") + name);
    std::error_code ec; fs::remove_all(p, ec); fs::create_directories(p, ec);
    return p;
}

TEST(config_roundtrip_and_v1_compat) {
    auto dir = tmpdir("rt"); auto f = dir / "settings.ini";
    Settings s; s.enabled = true; s.arcRaidersOnly = false; s.intervalMs = 350;
    s.samplingMode = SamplingMode::LegacyCorners; s.regionSize = 24;
    s.weights[Center] = 7; s.weights[TopLeft] = 0;
    s.dark = {2.25, 1.125, 70, 30}; s.bright = {1.05, 0.95, 45.5, 5};
    s.calDark = 33; s.calBright = 222;
    s.tauDarkenSec = 1.8; s.tauBrightenSec = 5.2; s.deadband = 8.5;
    s.maxGammaPerSec = 0.4; s.startWithWindows = true; s.backgroundMode = false;
    CHECK(saveSettings(f, s));
    Settings l; CHECK(loadSettings(f, l) == LoadStatus::Ok);
    CHECK(l.enabled && !l.arcRaidersOnly && l.intervalMs == 350);
    CHECK(l.samplingMode == SamplingMode::LegacyCorners && l.regionSize == 24);
    CHECK(l.weights[Center] == 7 && l.weights[TopLeft] == 0);
    NEAR(l.dark.gamma, 2.25, 1e-9); NEAR(l.dark.contrast, 1.125, 1e-9);
    NEAR(l.dark.shadowBoost, 30.0, 1e-9); NEAR(l.bright.vibrance, 45.5, 1e-9);
    NEAR(l.tauDarkenSec, 1.8, 1e-9); NEAR(l.tauBrightenSec, 5.2, 1e-9); NEAR(l.deadband, 8.5, 1e-9);
    CHECK(l.calDark == 33 && l.calBright == 222 && l.startWithWindows && !l.backgroundMode);
    CHECK(!fs::exists(f.string() + ".tmp"));

    // v1 config backward compatibility
    auto v1f = dir / "v1.ini";
    { std::ofstream o(v1f); o << "version=1\nenabled=1\ninterval_ms=1000\ndark_gamma=1.6\n"; }
    Settings lv1;
    CHECK(loadSettings(v1f, lv1) == LoadStatus::Ok);
    CHECK(lv1.enabled && lv1.intervalMs == 1000);
    NEAR(lv1.dark.gamma, 1.6, 1e-9);
}

TEST(config_missing_gives_defaults) {
    auto dir = tmpdir("missing"); Settings l; l.intervalMs = 777;
    CHECK(loadSettings(dir / "nope.ini", l) == LoadStatus::Missing);
    CHECK(l.intervalMs == 1000);
}

TEST(config_corrupt_recovery) {
    auto dir = tmpdir("corrupt"); auto f = dir / "settings.ini";
    { std::ofstream o(f, std::ios::binary); o << "\x01\x02garbage\0\xff not an ini"; o.write("\0\0", 2); }
    Settings l; CHECK(loadSettings(f, l) == LoadStatus::Corrupt);
    CHECK(l.intervalMs == 1000 && l.weights[Center] == 1);
    CHECK(!fs::exists(f) && fs::exists(f.string() + ".corrupt"));
    { std::ofstream o(f); o << "interval_ms=500\n"; }
    CHECK(loadSettings(f, l) == LoadStatus::Corrupt);
    { std::ofstream o(f); o << std::string(70000, 'a'); }
    CHECK(loadSettings(f, l) == LoadStatus::Corrupt);
    { std::ofstream o(f); }
    CHECK(loadSettings(f, l) == LoadStatus::Corrupt);
}

TEST(config_partial_bad_values_repaired) {
    auto dir = tmpdir("repair"); auto f = dir / "settings.ini";
    { std::ofstream o(f); o << "version=2\ninterval_ms=abc\nweight_center=99\ndark_gamma=nan\nunknown_key=5\ncal_dark=50\ncal_bright=60\n"; }
    Settings l; CHECK(loadSettings(f, l) == LoadStatus::Repaired);
    CHECK(l.intervalMs == 1000 && l.weights[Center] == 10);
    CHECK(std::isfinite(l.dark.gamma));
    CHECK(l.calBright - l.calDark >= 10);
    CHECK(fs::exists(f));
}

TEST(config_newer_version_is_not_overwritten) {
    auto dir = tmpdir("newer"); auto f = dir / "settings.ini";
    { std::ofstream o(f); o << "version=99\ninterval_ms=500\n"; }
    Settings l; CHECK(loadSettings(f, l) == LoadStatus::NewerVersion);
    CHECK(l.intervalMs == 1000 && fs::exists(f.string() + ".newer"));
}

TEST(locale_independent_serialization) {
    Settings s; s.dark.gamma = 1.75;
    const std::string t = serialize(s);
    CHECK(t.find("dark_gamma=1.75") != std::string::npos);
    CHECK(t.find(',') == std::string::npos);
}

TEST(tray_menu_reflects_actual_state) {
    auto a = trayMenuModel(false, true, false);
    CHECK(a.enableClickable && !a.disableClickable && !a.startWithWindowsChecked);
    auto b = trayMenuModel(true, true, true);
    CHECK(!b.enableClickable && b.disableClickable && b.startWithWindowsChecked);
    auto c = trayMenuModel(false, false, false);
    CHECK(!c.enableClickable && !c.disableClickable);
    for (int on = 0; on < 2; ++on) { auto m = trayMenuModel(on, true, false); CHECK(m.enableClickable != m.disableClickable); }
}

TEST(tray_tooltip_text_and_length) {
    CHECK(trayTooltip(true, true).find(L"ON") != std::wstring::npos);
    CHECK(trayTooltip(false, true).find(L"OFF") != std::wstring::npos);
    CHECK(trayTooltip(true, false).find(L"unavailable") != std::wstring::npos);
    CHECK(trayTooltip(true, true, true, false).find(L"Waiting") != std::wstring::npos);
    CHECK(trayTooltip(true, true, true, true).find(L"ON") != std::wstring::npos);
    for (int i = 0; i < 4; ++i) CHECK(trayTooltip(i & 1, i & 2).size() < 128);
}

TEST(autostart_command_line_quoted_and_minimized) {
    const std::wstring c = autostartCommandLine(L"C:\\Program Files\\Resto Raider\\RestoRaider.exe");
    CHECK(c == L"\"C:\\Program Files\\Resto Raider\\RestoRaider.exe\" --minimized");
    CHECK(c.front() == L'"');
}

TEST(command_line_arg_parsing) {
    CHECK(hasArg(L"--minimized", L"--minimized"));
    CHECK(hasArg(L"  --MINIMIZED  ", L"--minimized"));
    CHECK(hasArg(L"--foo --minimized", L"--minimized"));
    CHECK(!hasArg(L"--minimizedX", L"--minimized"));
    CHECK(!hasArg(L"", L"--minimized"));
    CHECK(!hasArg(L"\"--minimized now\"", L"--minimized"));
    auto t = splitArgs(L"a \"b c\" d");
    CHECK(t.size() == 3 && t[1] == L"b c");
}

TEST(close_hides_to_tray_only_when_icon_exists) {
    CHECK(closeHidesToTray(true));
    CHECK(!closeHidesToTray(false));
}

int main() {
    for (auto& t : tests()) {
        const int before = g_fail;
        t.f();
        std::printf("[%s] %s\n", g_fail == before ? " OK " : "FAIL", t.n);
    }
    std::printf("\n%d tests, %d checks, %d failed\n", (int)tests().size(), g_run, g_fail);
    return g_fail ? 1 : 0;
}
