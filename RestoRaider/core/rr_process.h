// Resto Raider - OS-independent ARC Raiders process-gate state machine.
#pragma once
#include <cwctype>
#include <string_view>

namespace rr {

inline constexpr wchar_t kTargetProcessExe[] = L"PioneerGame.exe";

// Extracts filename from a path and compares case-insensitively (exact match).
inline bool exeNameEquals(std::wstring_view pathOrName, std::wstring_view targetExe) {
    const size_t slash = pathOrName.find_last_of(L"\\/");
    if (slash != std::wstring_view::npos) pathOrName.remove_prefix(slash + 1);
    if (pathOrName.size() != targetExe.size() || pathOrName.empty()) return false;
    for (size_t i = 0; i < pathOrName.size(); ++i) {
        if (std::towlower(pathOrName[i]) != std::towlower(targetExe[i])) return false;
    }
    return true;
}

enum class ProcessTransition { None, Started, Exited };

// Tracks whether PioneerGame.exe is running and reports transitions cleanly
// so the caller can reset the smoothing engine and restore display settings
// immediately on game exit or crash.
class ProcessGate {
public:
    ProcessTransition update(bool targetRunning) {
        if (targetRunning == running_) return ProcessTransition::None;
        running_ = targetRunning;
        return running_ ? ProcessTransition::Started : ProcessTransition::Exited;
    }

    bool isTargetRunning() const { return running_; }

    // Engine may only run when user enabled it AND (either ARC-Raiders-only is
    // disabled or PioneerGame.exe is currently running).
    bool shouldEngineRun(bool userEnabled, bool arcRaidersOnly) const {
        if (!userEnabled) return false;
        return !arcRaidersOnly || running_;
    }

    void reset() { running_ = false; }

private:
    bool running_ = false;
};

}  // namespace rr
