// Resto Raider - lightweight Windows process detector for ARC Raiders (PioneerGame.exe).
// Caches the foreground HWND so CreateToolhelp32Snapshot only runs when the active
// window actually changes (zero snapshot overhead during gameplay; no OpenProcess/hooks).
#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>

#include "../core/rr_process.h"

namespace rr_win {

inline bool isProcessRunning(const wchar_t* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (rr::exeNameEquals(pe.szExeFile, exeName)) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

inline bool isPidExe(DWORD pid, const wchar_t* exeName) {
    if (pid == 0) return false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == pid && rr::exeNameEquals(pe.szExeFile, exeName)) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

class ArcRaidersMonitor {
public:
    rr::ProcessTransition poll(bool foregroundOnly = true) {
        bool active = false;
        if (foregroundOnly) {
            HWND fg = GetForegroundWindow();
            if (fg == nullptr) {
                lastFg_ = nullptr;
                lastFgMatch_ = false;
            } else if (fg == lastFg_ && IsWindow(fg)) {
                active = lastFgMatch_;  // zero-cost fast path while staying in the same window
            } else {
                DWORD pid = 0;
                GetWindowThreadProcessId(fg, &pid);
                lastFg_ = fg;
                lastFgMatch_ = isPidExe(pid, rr::kTargetProcessExe);
                active = lastFgMatch_;
            }
        } else {
            lastFg_ = nullptr;
            active = isProcessRunning(rr::kTargetProcessExe);
        }
        return gate_.update(active);
    }
    bool isRunning() const { return gate_.isTargetRunning(); }
    bool shouldEngineRun(bool userEnabled, bool arcRaidersOnly) const {
        return gate_.shouldEngineRun(userEnabled, arcRaidersOnly);
    }
    void reset() {
        gate_.reset();
        lastFg_ = nullptr;
        lastFgMatch_ = false;
    }

private:
    rr::ProcessGate gate_;
    HWND lastFg_ = nullptr;
    bool lastFgMatch_ = false;
};

}  // namespace rr_win
