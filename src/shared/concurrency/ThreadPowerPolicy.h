#pragma once

#include <QtGlobal>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <algorithm>
#include <cstring>
#include <vector>
#endif

namespace VaporView
{
#ifdef Q_OS_WIN
namespace ThreadPowerPolicy
{
struct CpuSet
{
    ULONG id;
    BYTE efficiencyClass;
    BYTE lastLevelCacheIndex;
    WORD group;
    bool allowed = true;
};

struct CoreSelection
{
    bool heterogeneous = false;
    std::vector<ULONG> performance;
    std::vector<ULONG> efficiency;
    std::vector<ULONG> recording;
};

inline CoreSelection selectCores(const std::vector<CpuSet>& allCpuSets)
{
    CoreSelection selection;
    if (allCpuSets.empty()) return selection;
    const auto [lowest, highest] = std::minmax_element(allCpuSets.begin(), allCpuSets.end(),
        [](const CpuSet& a, const CpuSet& b) { return a.efficiencyClass < b.efficiencyClass; });
    const auto minClass = lowest->efficiencyClass;
    const auto maxClass = highest->efficiencyClass;
    if (minClass == maxClass) return selection;
    selection.heterogeneous = true;

    const bool hasIntermediateClass = std::any_of(allCpuSets.begin(), allCpuSets.end(),
        [=](const CpuSet& cpu) { return minClass < cpu.efficiencyClass && cpu.efficiencyClass < maxClass; });
    const auto sharesPerformanceCache = [&](const CpuSet& cpu) {
        return std::any_of(allCpuSets.begin(), allCpuSets.end(), [&](const CpuSet& other) {
            return other.efficiencyClass == maxClass && other.group == cpu.group
                && other.lastLevelCacheIndex == cpu.lastLevelCacheIndex;
        });
    };
    // Some systems report both E-core variants as one class.
    bool mixedEfficiencyCache = false;
    if (!hasIntermediateClass) {
        bool hasSharedCache = false;
        bool hasSeparateCache = false;
        for (const auto& cpu : allCpuSets) {
            if (cpu.efficiencyClass == maxClass) continue;
            if (sharesPerformanceCache(cpu)) hasSharedCache = true;
            else hasSeparateCache = true;
        }
        mixedEfficiencyCache = hasSharedCache && hasSeparateCache;
    }

    for (const auto& cpu : allCpuSets) {
        if (!cpu.allowed) continue;
        if (cpu.efficiencyClass == maxClass) {
            selection.performance.push_back(cpu.id);
        } else {
            selection.efficiency.push_back(cpu.id);
            const bool recordingCandidate = hasIntermediateClass ? cpu.efficiencyClass > minClass
                : !mixedEfficiencyCache || sharesPerformanceCache(cpu);
            if (recordingCandidate) selection.recording.push_back(cpu.id);
        }
    }
    return selection;
}

struct WindowsApi
{
    using QueryCpuSets = BOOL (WINAPI *)(PSYSTEM_CPU_SET_INFORMATION, ULONG, PULONG, HANDLE, ULONG);
    using SelectCpuSets = BOOL (WINAPI *)(HANDLE, const ULONG*, ULONG);
    using SetThreadInfo = BOOL (WINAPI *)(HANDLE, THREAD_INFORMATION_CLASS, LPVOID, DWORD);

    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    QueryCpuSets query = kernel ? reinterpret_cast<QueryCpuSets>(GetProcAddress(kernel, "GetSystemCpuSetInformation")) : nullptr;
    SelectCpuSets select = kernel ? reinterpret_cast<SelectCpuSets>(GetProcAddress(kernel, "SetThreadSelectedCpuSets")) : nullptr;
    SetThreadInfo set = kernel ? reinterpret_cast<SetThreadInfo>(GetProcAddress(kernel, "SetThreadInformation")) : nullptr;
};

inline const WindowsApi& windowsApi()
{
    static const WindowsApi api;
    return api;
}

inline CoreSelection queryCoreSelection()
{
    const auto& api = windowsApi();
    if (!api.query || !api.select) return {};
    const HANDLE process = GetCurrentProcess();
    ULONG bytes = 0;
    api.query(nullptr, 0, &bytes, process, 0);
    if (!bytes) return {};

    std::vector<SYSTEM_CPU_SET_INFORMATION> buffer((bytes - 1) / sizeof(SYSTEM_CPU_SET_INFORMATION) + 1);
    if (!api.query(buffer.data(), bytes, &bytes, process, 0)) return {};

    std::vector<CpuSet> cpuSets;
    const auto* data = reinterpret_cast<const unsigned char*>(buffer.data());
    for (size_t offset = 0; bytes - offset >= sizeof(DWORD);) {
        DWORD size;
        std::memcpy(&size, data + offset, sizeof(size));
        if (size < sizeof(DWORD) || size > bytes - offset) return {};
        if (size >= sizeof(SYSTEM_CPU_SET_INFORMATION)) {
            SYSTEM_CPU_SET_INFORMATION entry;
            std::memcpy(&entry, data + offset, sizeof(entry));
            if (entry.Type == CpuSetInformation) {
                const auto& cpu = entry.CpuSet;
                cpuSets.push_back({cpu.Id, cpu.EfficiencyClass, cpu.LastLevelCacheIndex, cpu.Group,
                                   !cpu.Allocated || cpu.AllocatedToTargetProcess});
            }
        }
        offset += size;
    }
    return selectCores(cpuSets);
}

inline const CoreSelection& coreSelection()
{
    static const auto selection = queryCoreSelection();
    return selection;
}

inline bool applyCpuSets(const std::vector<ULONG>& ids)
{
    const auto select = windowsApi().select;
    return !ids.empty() && select &&
        select(GetCurrentThread(), ids.data(), static_cast<ULONG>(ids.size())) != FALSE;
}

inline bool setExecutionSpeedThrottling(bool enabled)
{
    const auto set = windowsApi().set;
    if (!set) return false;
#ifdef THREAD_POWER_THROTTLING_CURRENT_VERSION
    constexpr auto informationClass = ThreadPowerThrottling;
    constexpr ULONG executionSpeed = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    THREAD_POWER_THROTTLING_STATE state{THREAD_POWER_THROTTLING_CURRENT_VERSION, executionSpeed,
                                       enabled ? executionSpeed : 0};
#else
    // The Win32 ABI is available at runtime even with older SDK headers.
    constexpr auto informationClass = static_cast<THREAD_INFORMATION_CLASS>(3);
    constexpr ULONG executionSpeed = 1;
    struct { ULONG version, controlMask, stateMask; } state{1, executionSpeed, enabled ? executionSpeed : 0};
#endif
    return set(GetCurrentThread(), informationClass, &state, sizeof(state)) != FALSE;
}
}
#endif

inline void preferPerformanceCoresForCurrentThread()
{
#ifdef Q_OS_WIN
    const auto& selection = ThreadPowerPolicy::coreSelection();
    if (selection.heterogeneous && ThreadPowerPolicy::applyCpuSets(selection.performance))
        ThreadPowerPolicy::setExecutionSpeedThrottling(false);
#endif
}

inline void preferEfficiencyCoresForRecordingThread()
{
#ifdef Q_OS_WIN
    const auto& selection = ThreadPowerPolicy::coreSelection();
    if (selection.heterogeneous && ThreadPowerPolicy::applyCpuSets(selection.recording))
        ThreadPowerPolicy::setExecutionSpeedThrottling(false);
#endif
}

inline void applyBackgroundEcoQosToCurrentThread()
{
#ifdef Q_OS_WIN
    const auto& selection = ThreadPowerPolicy::coreSelection();
    if (selection.heterogeneous && ThreadPowerPolicy::applyCpuSets(selection.efficiency))
        ThreadPowerPolicy::setExecutionSpeedThrottling(true);
#endif
}
}
