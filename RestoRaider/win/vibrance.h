// Resto Raider - modular GPU Vibrance / Saturation backend.
// Uses legitimate, documented APIs loaded dynamically at runtime
// (no external SDK headers required at build time, no game hooks/injection):
//   1. NVIDIA: nvapi64.dll (NvAPI_GetDVCInfoEx / NvAPI_SetDVCLevelEx)
//   2. AMD:    atiadlxx.dll (ADL_Display_Color_Get / ADL_Display_Color_Set)
//   3. Windows Magnification API fallback: Magnification.dll
//      (MagSetFullscreenColorEffect) for Intel iGPUs & NVIDIA Optimus laptops.
#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace rr_win {

class IVibranceBackend {
public:
    virtual ~IVibranceBackend() = default;
    virtual bool isSupported() const = 0;
    virtual const wchar_t* vendorName() const = 0;
    virtual const wchar_t* statusMessage() const = 0;
    virtual bool applyPercent(double percent) = 0;
    virtual void restore() = 0;
};

// Map UI percent [0, 50, 100] -> driver range [minVal, defVal, maxVal].
inline int mapVibrancePercent(double percent, int minVal, int defVal, int maxVal) {
    const double p = std::clamp(percent, 0.0, 100.0);
    double v = defVal;
    if (p < 50.0) {
        const double t = p / 50.0;
        v = minVal + (defVal - minVal) * t;
    } else {
        const double t = (p - 50.0) / 50.0;
        v = defVal + (maxVal - defVal) * t;
    }
    return std::clamp(static_cast<int>(std::lround(v)), minVal, maxVal);
}

// ---- NVIDIA NVAPI backend --------------------------------------------------
class NvApiVibranceBackend final : public IVibranceBackend {
public:
    ~NvApiVibranceBackend() override { shutdown(); }

    bool init() {
#ifdef _WIN64
        dll_ = LoadLibraryW(L"nvapi64.dll");
#else
        dll_ = LoadLibraryW(L"nvapi.dll");
#endif
        if (!dll_) return false;

        using QueryFn = void*(__cdecl*)(uint32_t);
        auto query = reinterpret_cast<QueryFn>(GetProcAddress(dll_, "nvapi_QueryInterface"));
        if (!query) { shutdown(); return false; }

        fnInit_     = reinterpret_cast<InitFn>(query(0x0150E828u));
        fnUnload_   = reinterpret_cast<UnloadFn>(query(0xD22BDD7Eu));
        fnEnumDisp_ = reinterpret_cast<EnumDispFn>(query(0x9ABDD40Du));
        fnGetDvc_   = reinterpret_cast<DvcFn>(query(0x0E45002Du));
        fnSetDvc_   = reinterpret_cast<DvcFn>(query(0x4A82C2B1u));

        if (!fnInit_ || !fnEnumDisp_ || !fnGetDvc_ || !fnSetDvc_) {
            shutdown();
            return false;
        }
        if (fnInit_() != 0) { shutdown(); return false; }
        initialized_ = true;

        void* disp = nullptr;
        if (fnEnumDisp_(0, &disp) != 0 || !disp) {
            shutdown();
            return false;
        }
        display_ = disp;

        DvcInfoEx info{};
        info.version = static_cast<uint32_t>(sizeof(DvcInfoEx)) | (1u << 16);
        if (fnGetDvc_(display_, 0, &info) != 0 || info.maxLevel <= info.minLevel) {
            shutdown();
            return false;
        }
        originalLevel_ = info.currentLevel;
        minLevel_ = info.minLevel;
        maxLevel_ = info.maxLevel;
        defaultLevel_ = info.defaultLevel;
        supported_ = true;
        return true;
    }

    bool isSupported() const override { return supported_; }
    const wchar_t* vendorName() const override { return L"NVIDIA (NVAPI)"; }
    const wchar_t* statusMessage() const override {
        return supported_
            ? L"Vibrance: NVIDIA NVAPI active (applied on primary display)."
            : L"Vibrance: NVIDIA NVAPI unavailable on this display.";
    }

    bool applyPercent(double percent) override {
        if (!supported_ || !fnSetDvc_) return false;
        const int level = mapVibrancePercent(percent, minLevel_, defaultLevel_, maxLevel_);
        if (modified_ && level == lastSetLevel_) return true;

        DvcInfoEx info{};
        info.version = static_cast<uint32_t>(sizeof(DvcInfoEx)) | (1u << 16);
        info.currentLevel = level;
        if (fnSetDvc_(display_, 0, &info) != 0) return false;
        lastSetLevel_ = level;
        modified_ = true;
        return true;
    }

    void restore() override {
        if (!supported_ || !modified_ || !fnSetDvc_) return;
        DvcInfoEx info{};
        info.version = static_cast<uint32_t>(sizeof(DvcInfoEx)) | (1u << 16);
        info.currentLevel = originalLevel_;
        fnSetDvc_(display_, 0, &info);
        lastSetLevel_ = originalLevel_;
        modified_ = false;
    }

private:
    struct DvcInfoEx {
        uint32_t version;
        int32_t currentLevel;
        int32_t minLevel;
        int32_t maxLevel;
        int32_t defaultLevel;
    };
    using InitFn     = int(__cdecl*)();
    using UnloadFn   = int(__cdecl*)();
    using EnumDispFn = int(__cdecl*)(uint32_t, void**);
    using DvcFn      = int(__cdecl*)(void*, uint32_t, DvcInfoEx*);

    void shutdown() {
        restore();
        if (initialized_ && fnUnload_) fnUnload_();
        initialized_ = false;
        supported_ = false;
        display_ = nullptr;
        if (dll_) { FreeLibrary(dll_); dll_ = nullptr; }
    }

    HMODULE dll_ = nullptr;
    InitFn fnInit_ = nullptr;
    UnloadFn fnUnload_ = nullptr;
    EnumDispFn fnEnumDisp_ = nullptr;
    DvcFn fnGetDvc_ = nullptr;
    DvcFn fnSetDvc_ = nullptr;
    void* display_ = nullptr;
    int originalLevel_ = 50, minLevel_ = 0, maxLevel_ = 100, defaultLevel_ = 50, lastSetLevel_ = 50;
    bool initialized_ = false, supported_ = false, modified_ = false;
};

// ---- AMD ADL backend -------------------------------------------------------
class AdlVibranceBackend final : public IVibranceBackend {
public:
    ~AdlVibranceBackend() override { shutdown(); }

    bool init() {
        dll_ = LoadLibraryW(L"atiadlxx.dll");
        if (!dll_) return false;

        fnCreate_       = reinterpret_cast<CreateFn>(GetProcAddress(dll_, "ADL_Main_Control_Create"));
        fnDestroy_      = reinterpret_cast<DestroyFn>(GetProcAddress(dll_, "ADL_Main_Control_Destroy"));
        fnNumAdapters_  = reinterpret_cast<NumAdaptersFn>(GetProcAddress(dll_, "ADL_Adapter_NumberOfAdapters_Get"));
        fnAdapterInfo_  = reinterpret_cast<AdapterInfoFn>(GetProcAddress(dll_, "ADL_Adapter_AdapterInfo_Get"));
        fnDisplayInfo_  = reinterpret_cast<DisplayInfoFn>(GetProcAddress(dll_, "ADL_Display_DisplayInfo_Get"));
        fnColorCaps_    = reinterpret_cast<ColorCapsFn>(GetProcAddress(dll_, "ADL_Display_ColorCaps_Get"));
        fnColorGet_     = reinterpret_cast<ColorGetFn>(GetProcAddress(dll_, "ADL_Display_Color_Get"));
        fnColorSet_     = reinterpret_cast<ColorSetFn>(GetProcAddress(dll_, "ADL_Display_Color_Set"));

        if (!fnCreate_ || !fnDestroy_ || !fnNumAdapters_ || !fnAdapterInfo_ ||
            !fnDisplayInfo_ || !fnColorCaps_ || !fnColorGet_ || !fnColorSet_) {
            shutdown();
            return false;
        }
        if (fnCreate_(adlAlloc, 1) != 0) { shutdown(); return false; }
        initialized_ = true;

        int numAdapters = 0;
        if (fnNumAdapters_(&numAdapters) != 0 || numAdapters <= 0) { shutdown(); return false; }

        std::vector<AdlAdapterInfo> adapters(static_cast<size_t>(numAdapters));
        if (fnAdapterInfo_(adapters.data(), static_cast<int>(adapters.size() * sizeof(AdlAdapterInfo))) != 0) {
            shutdown();
            return false;
        }

        constexpr int kAdlDisplayColorSaturation = (1 << 2);
        for (const auto& ad : adapters) {
            if (ad.iPresent == 0) continue;
            int numDisplays = 0;
            AdlDisplayInfo* dispList = nullptr;
            if (fnDisplayInfo_(ad.iAdapterIndex, &numDisplays, &dispList, 1) != 0 || !dispList) continue;
            for (int i = 0; i < numDisplays; ++i) {
                const auto& di = dispList[i];
                if ((di.iDisplayInfoValue & 0x3) != 0x3) continue;
                int validCaps = 0, defaultCaps = 0;
                if (fnColorCaps_(ad.iAdapterIndex, di.displayID.iDisplayLogicalIndex, &validCaps, &defaultCaps) != 0)
                    continue;
                if ((validCaps & kAdlDisplayColorSaturation) == 0) continue;

                int cur = 0, def = 0, mn = 0, mx = 0, step = 1;
                if (fnColorGet_(ad.iAdapterIndex, di.displayID.iDisplayLogicalIndex, kAdlDisplayColorSaturation,
                                &cur, &def, &mn, &mx, &step) == 0 && mx > mn) {
                    adapterIdx_ = ad.iAdapterIndex;
                    displayIdx_ = di.displayID.iDisplayLogicalIndex;
                    originalLevel_ = cur;
                    defaultLevel_ = def;
                    minLevel_ = mn;
                    maxLevel_ = mx;
                    supported_ = true;
                    break;
                }
            }
            std::free(dispList);
            if (supported_) break;
        }

        if (!supported_) { shutdown(); return false; }
        return true;
    }

    bool isSupported() const override { return supported_; }
    const wchar_t* vendorName() const override { return L"AMD (ADL)"; }
    const wchar_t* statusMessage() const override {
        return supported_
            ? L"Vibrance: AMD ADL saturation active (applied on primary display)."
            : L"Vibrance: AMD ADL saturation unavailable.";
    }

    bool applyPercent(double percent) override {
        if (!supported_ || !fnColorSet_) return false;
        constexpr int kAdlDisplayColorSaturation = (1 << 2);
        const int level = mapVibrancePercent(percent, minLevel_, defaultLevel_, maxLevel_);
        if (modified_ && level == lastSetLevel_) return true;
        if (fnColorSet_(adapterIdx_, displayIdx_, kAdlDisplayColorSaturation, level) != 0) return false;
        lastSetLevel_ = level;
        modified_ = true;
        return true;
    }

    void restore() override {
        if (!supported_ || !modified_ || !fnColorSet_) return;
        constexpr int kAdlDisplayColorSaturation = (1 << 2);
        fnColorSet_(adapterIdx_, displayIdx_, kAdlDisplayColorSaturation, originalLevel_);
        lastSetLevel_ = originalLevel_;
        modified_ = false;
    }

private:
    static void* __stdcall adlAlloc(int iSize) { return std::malloc(static_cast<size_t>(iSize)); }

    struct AdlAdapterInfo {
        int iSize;
        int iAdapterIndex;
        char strUDID[256];
        int iBusNumber;
        int iDeviceNumber;
        int iFunctionNumber;
        int iVendorID;
        char strAdapterName[256];
        char strDisplayName[256];
        int iPresent;
        int iExist;
        char strDriverPath[256];
        char strDriverPathExt[256];
        char strPNPString[256];
        int iOSDisplayIndex;
    };
    struct AdlDisplayID {
        int iDisplayLogicalIndex;
        int iDisplayPhysicalIndex;
        int iDisplayLogicalAdapterIndex;
        int iDisplayPhysicalAdapterIndex;
    };
    struct AdlDisplayInfo {
        AdlDisplayID displayID;
        int iDisplayControllerIndex;
        char strDisplayName[256];
        char strDisplayManufacturerName[256];
        int iDisplayType;
        int iDisplayOutputType;
        int iDisplayConnector;
        int iDisplayInfoMask;
        int iDisplayInfoValue;
    };

    using AllocCb       = void*(__stdcall*)(int);
    using CreateFn      = int(__cdecl*)(AllocCb, int);
    using DestroyFn     = int(__cdecl*)();
    using NumAdaptersFn = int(__cdecl*)(int*);
    using AdapterInfoFn = int(__cdecl*)(AdlAdapterInfo*, int);
    using DisplayInfoFn = int(__cdecl*)(int, int*, AdlDisplayInfo**, int);
    using ColorCapsFn   = int(__cdecl*)(int, int, int*, int*);
    using ColorGetFn    = int(__cdecl*)(int, int, int, int*, int*, int*, int*, int*);
    using ColorSetFn    = int(__cdecl*)(int, int, int, int);

    void shutdown() {
        restore();
        if (initialized_ && fnDestroy_) fnDestroy_();
        initialized_ = false;
        supported_ = false;
        if (dll_) { FreeLibrary(dll_); dll_ = nullptr; }
    }

    HMODULE dll_ = nullptr;
    CreateFn fnCreate_ = nullptr;
    DestroyFn fnDestroy_ = nullptr;
    NumAdaptersFn fnNumAdapters_ = nullptr;
    AdapterInfoFn fnAdapterInfo_ = nullptr;
    DisplayInfoFn fnDisplayInfo_ = nullptr;
    ColorCapsFn fnColorCaps_ = nullptr;
    ColorGetFn fnColorGet_ = nullptr;
    ColorSetFn fnColorSet_ = nullptr;
    int adapterIdx_ = 0, displayIdx_ = 0;
    int originalLevel_ = 100, defaultLevel_ = 100, minLevel_ = 0, maxLevel_ = 200, lastSetLevel_ = 100;
    bool initialized_ = false, supported_ = false, modified_ = false;
};

// ---- Windows Magnification API backend (Intel / Optimus / universal SDR) ---
class MagVibranceBackend final : public IVibranceBackend {
public:
    ~MagVibranceBackend() override { shutdown(); }

    bool init() {
        dll_ = LoadLibraryW(L"Magnification.dll");
        if (!dll_) return false;

        fnInit_      = reinterpret_cast<InitFn>(GetProcAddress(dll_, "MagInitialize"));
        fnUninit_    = reinterpret_cast<UninitFn>(GetProcAddress(dll_, "MagUninitialize"));
        fnGetEffect_ = reinterpret_cast<EffectFn>(GetProcAddress(dll_, "MagGetFullscreenColorEffect"));
        fnSetEffect_ = reinterpret_cast<EffectFn>(GetProcAddress(dll_, "MagSetFullscreenColorEffect"));
        if (!fnInit_ || !fnUninit_ || !fnSetEffect_) { shutdown(); return false; }

        if (!fnInit_()) { shutdown(); return false; }
        initialized_ = true;

        original_ = identityMatrix();
        if (fnGetEffect_) fnGetEffect_(&original_);
        // Verify MagSetFullscreenColorEffect is accepted by DWM
        if (!fnSetEffect_(&original_)) { shutdown(); return false; }
        supported_ = true;
        return true;
    }

    bool isSupported() const override { return supported_; }
    const wchar_t* vendorName() const override { return L"Windows DWM (Magnification API)"; }
    const wchar_t* statusMessage() const override {
        return L"Vibrance: Windows DWM Color Matrix active (Intel/Optimus compatible).";
    }

    bool applyPercent(double percent) override {
        if (!supported_ || !fnSetEffect_) return false;
        const int rounded = static_cast<int>(std::lround(std::clamp(percent, 0.0, 100.0)));
        if (modified_ && rounded == lastPercent_) return true;

        // 50% -> 1.0 (neutral), 0% -> 0.0 (grayscale), 100% -> 2.0 (2x saturation)
        const float s = static_cast<float>(std::clamp(percent, 0.0, 100.0) / 50.0);
        const float inv = 1.0f - s;
        const float sr = inv * 0.2126f;
        const float sg = inv * 0.7152f;
        const float sb = inv * 0.0722f;

        MagColorEffect fx{};
        fx.transform[0][0] = sr + s; fx.transform[0][1] = sr;     fx.transform[0][2] = sr;
        fx.transform[1][0] = sg;     fx.transform[1][1] = sg + s; fx.transform[1][2] = sg;
        fx.transform[2][0] = sb;     fx.transform[2][1] = sb;     fx.transform[2][2] = sb + s;
        fx.transform[3][3] = 1.0f;
        fx.transform[4][4] = 1.0f;

        if (!fnSetEffect_(&fx)) return false;
        lastPercent_ = rounded;
        modified_ = true;
        return true;
    }

    void restore() override {
        if (!supported_ || !modified_ || !fnSetEffect_) return;
        fnSetEffect_(&original_);
        lastPercent_ = 50;
        modified_ = false;
    }

private:
    struct MagColorEffect {
        float transform[5][5];
    };
    static MagColorEffect identityMatrix() {
        MagColorEffect m{};
        for (int i = 0; i < 5; ++i) m.transform[i][i] = 1.0f;
        return m;
    }
    using InitFn   = BOOL(WINAPI*)();
    using UninitFn = BOOL(WINAPI*)();
    using EffectFn = BOOL(WINAPI*)(MagColorEffect*);

    void shutdown() {
        restore();
        if (initialized_ && fnUninit_) fnUninit_();
        initialized_ = false;
        supported_ = false;
        if (dll_) { FreeLibrary(dll_); dll_ = nullptr; }
    }

    HMODULE dll_ = nullptr;
    InitFn fnInit_ = nullptr;
    UninitFn fnUninit_ = nullptr;
    EffectFn fnGetEffect_ = nullptr;
    EffectFn fnSetEffect_ = nullptr;
    MagColorEffect original_{};
    int lastPercent_ = 50;
    bool initialized_ = false, supported_ = false, modified_ = false;
};

// ---- Honest Unsupported fallback -------------------------------------------
class UnsupportedVibranceBackend final : public IVibranceBackend {
public:
    explicit UnsupportedVibranceBackend(std::wstring vendor, std::wstring msg)
        : vendor_(std::move(vendor)), msg_(std::move(msg)) {}
    bool isSupported() const override { return false; }
    const wchar_t* vendorName() const override { return vendor_.c_str(); }
    const wchar_t* statusMessage() const override { return msg_.c_str(); }
    bool applyPercent(double) override { return false; }
    void restore() override {}

private:
    std::wstring vendor_, msg_;
};

inline std::unique_ptr<IVibranceBackend> createVibranceBackend() {
    auto nv = std::make_unique<NvApiVibranceBackend>();
    if (nv->init()) return nv;

    auto amd = std::make_unique<AdlVibranceBackend>();
    if (amd->init()) return amd;

    auto mag = std::make_unique<MagVibranceBackend>();
    if (mag->init()) return mag;

    return std::make_unique<UnsupportedVibranceBackend>(
        L"Unavailable",
        L"Vibrance unsupported: NVAPI, AMD ADL, and Windows Magnification API all unavailable.");
}

}  // namespace rr_win
