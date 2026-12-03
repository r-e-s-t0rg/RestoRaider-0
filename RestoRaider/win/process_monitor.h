// Resto Raider - lightweight Windows process detector for ARC Raiders (PioneerGame.exe).
// Uses GetForegroundWindow + CreateToolhelp32Snapshot (no OpenProcess,
// no memory access, no hooks, no window-title heuristics).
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

inline bool isProcessForeground(const wchar_t* exeName) {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    if (fgPid == 0) return false;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == fgPid && rr::exeNameEquals(pe.szExeFile, exeName)) {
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
        const bool active = foregroundOnly
            ? isProcessForeground(rr::kTargetProcessExe)
            : isProcessRunning(rr::kTargetProcessExe);
        return gate_.update(active);
    }
    bool isRunning() const { return gate_.isTargetRunning(); }
    bool shouldEngineRun(bool userEnabled, bool arcRaidersOnly) const {
        return gate_.shouldEngineRun(userEnabled, arcRaidersOnly);
    }
    void reset() { gate_.reset(); }

private:
    rr::ProcessGate gate_;
};

}  // namespace rr_win
