#pragma once

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <string>
#include <string_view>
#include <vector>

namespace winrings
{
    inline constexpr uint64_t kFolderCacheMaxAgeMs = 15000ull;
    inline constexpr uint64_t kRecycleBinCacheTtlMs = 5000ull;
    inline constexpr uint64_t kSystemThemeCacheTtlMs = 1500ull;
    inline constexpr uint32_t kLiveSlotRefreshDebounceMs = 90u;

    // Losslessly packs signed 32-bit physical screen coordinates (including negative multi-monitor
    // coordinates) into a single 64-bit integer for lock-free atomic pointer coalescing.
    inline constexpr uint64_t PackPointerCoords(int32_t x, int32_t y) noexcept
    {
        return (static_cast<uint64_t>(static_cast<uint32_t>(x))) |
            (static_cast<uint64_t>(static_cast<uint32_t>(y)) << 32);
    }

    inline constexpr void UnpackPointerCoords(uint64_t packed, int32_t& outX, int32_t& outY) noexcept
    {
        outX = static_cast<int32_t>(static_cast<uint32_t>(packed & 0xFFFFFFFFull));
        outY = static_cast<int32_t>(static_cast<uint32_t>((packed >> 32) & 0xFFFFFFFFull));
    }

    // Reuses a cached folder listing when the directory's last-write timestamp is unchanged and
    // within maxAgeMs; immediately invalidates if the folder changed or tick clock rolled backward.
    inline constexpr bool ShouldReuseFolderCache(
        bool hasCached,
        uint64_t cachedWriteTime,
        uint64_t currentWriteTime,
        uint64_t nowTickMs,
        uint64_t cachedTickMs,
        uint64_t maxAgeMs = kFolderCacheMaxAgeMs) noexcept
    {
        if (!hasCached || currentWriteTime == 0ull || cachedWriteTime != currentWriteTime)
            return false;
        if (nowTickMs < cachedTickMs)
            return false;
        return (nowTickMs - cachedTickMs) < maxAgeMs;
    }

    // Reuses a TTL-cached query (Recycle Bin state, Windows Light/Dark & Accent registry values)
    // when populated and younger than ttlMs.
    inline constexpr bool ShouldReuseTtlCache(
        bool hasCached,
        uint64_t nowTickMs,
        uint64_t cachedTickMs,
        uint64_t ttlMs) noexcept
    {
        if (!hasCached || nowTickMs < cachedTickMs)
            return false;
        return (nowTickMs - cachedTickMs) < ttlMs;
    }

    namespace perf_detail
    {
        inline wchar_t ToLowerAsciiW(wchar_t ch) noexcept
        {
            return (ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch - L'A' + L'a') : ch;
        }

        inline bool StartsWithIgnoreCaseW(std::wstring_view text, std::wstring_view prefix) noexcept
        {
            if (text.size() < prefix.size())
                return false;
            for (size_t i = 0; i < prefix.size(); ++i)
            {
                if (ToLowerAsciiW(text[i]) != ToLowerAsciiW(prefix[i]))
                    return false;
            }
            return true;
        }

        inline bool EqualsIgnoreCaseW(std::wstring_view a, std::wstring_view b) noexcept
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
            {
                if (ToLowerAsciiW(a[i]) != ToLowerAsciiW(b[i]))
                    return false;
            }
            return true;
        }

        inline uint64_t MixHash64(uint64_t h, uint64_t v) noexcept
        {
            h ^= v + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
            return h;
        }

        inline uint64_t HashWideString64(uint64_t h, std::wstring_view s) noexcept
        {
            h = MixHash64(h, static_cast<uint64_t>(s.size()));
            for (wchar_t ch : s)
                h = MixHash64(h, static_cast<uint64_t>(ch));
            return h;
        }
    } // namespace perf_detail

    // Filters out Windows shell chrome, internal WinRings overlay/control windows, and custom
    // replacement shell UI classes (e.g. WinRust), while explicitly keeping user-facing windows
    // such as WinRings.SettingsWindow.v1 visible and switchable on the Ring.
    inline bool IsIgnoredShellWindowClass(std::wstring_view cls) noexcept
    {
        if (cls.empty())
            return false;
        return perf_detail::EqualsIgnoreCaseW(cls, L"Progman") ||
            perf_detail::EqualsIgnoreCaseW(cls, L"WorkerW") ||
            perf_detail::EqualsIgnoreCaseW(cls, L"Shell_TrayWnd") ||
            perf_detail::EqualsIgnoreCaseW(cls, L"Shell_SecondaryTrayWnd") ||
            perf_detail::EqualsIgnoreCaseW(cls, L"Windows.UI.Core.CoreWindow") ||
            perf_detail::EqualsIgnoreCaseW(cls, L"WinRings.Overlay.v1") ||
            perf_detail::EqualsIgnoreCaseW(cls, L"WinRings.TrayFlyout.v1") ||
            perf_detail::EqualsIgnoreCaseW(cls, L"WinRings.ContextFlyout.v1") ||
            perf_detail::EqualsIgnoreCaseW(cls, L"WinRings.ThumbCard.v1") ||
            perf_detail::EqualsIgnoreCaseW(cls, L"WinRings.Host.Window.v1") ||
            perf_detail::EqualsIgnoreCaseW(cls, L"WinRings.Shell.Control.v1") ||
            perf_detail::EqualsIgnoreCaseW(cls, L"WinRings.Preview.Control.v1") ||
            perf_detail::StartsWithIgnoreCaseW(cls, L"WinRust");
    }

    // Identifies replacement shell chrome executables whose auxiliary windows should not be treated
    // as normal switchable user applications when they lack WS_EX_TOOLWINDOW.
    inline bool IsIgnoredShellChromeExeName(std::wstring_view exeFileName) noexcept
    {
        if (exeFileName.empty())
            return false;
        return perf_detail::EqualsIgnoreCaseW(exeFileName, L"winrust.exe") ||
            perf_detail::EqualsIgnoreCaseW(exeFileName, L"winrust-shell.exe") ||
            perf_detail::EqualsIgnoreCaseW(exeFileName, L"winrust_shell.exe");
    }

    // Gates automatic live slot refreshes so active user drags, reorders, orbital menus, or popups
    // are never interrupted mid-interaction.
    inline constexpr bool ShouldRunLiveSlotRefresh(
        bool isRingOpen,
        bool isDragOrReorderActive,
        bool isOrbitalMenuOpen,
        bool isContextMenuOpen) noexcept
    {
        return isRingOpen && !isDragOrReorderActive && !isOrbitalMenuOpen && !isContextMenuOpen;
    }

    struct LiveSlotDigest
    {
        std::wstring_view id;
        std::wstring_view label;
        bool isPinned = false;
        bool isFrontmost = false;
        uint32_t windowCount = 0;
        uint64_t windowsHash = 0;
    };

    inline uint64_t ComputeLiveSlotListSignature(const std::vector<LiveSlotDigest>& slots) noexcept
    {
        uint64_t h = 0x517CC1B727220A95ULL;
        h = perf_detail::MixHash64(h, static_cast<uint64_t>(slots.size()));
        for (const auto& s : slots)
        {
            h = perf_detail::HashWideString64(h, s.id);
            h = perf_detail::HashWideString64(h, s.label);
            const uint64_t flags =
                (s.isPinned ? 1ull : 0ull) |
                (s.isFrontmost ? 2ull : 0ull) |
                (static_cast<uint64_t>(s.windowCount) << 4);
            h = perf_detail::MixHash64(h, flags);
            h = perf_detail::MixHash64(h, s.windowsHash);
        }
        return h;
    }

    // Preserves the user's hovered/selected slot across a live background slot update when apps
    // open or close while the Ring is visible.
    inline int ResolveSelectedIndexAfterLiveSync(
        std::wstring_view prevSelectedId,
        const std::vector<std::wstring>& newSlotIds) noexcept
    {
        if (prevSelectedId.empty())
            return -1;
        for (size_t i = 0; i < newSlotIds.size(); ++i)
        {
            if (newSlotIds[i] == prevSelectedId)
                return static_cast<int>(i);
        }
        return -1;
    }

    // Computes an animation timer interval (ms) matched to the active display's refresh rate
    // (e.g. 6ms for 165Hz, 7ms for 144Hz, 8ms for 120Hz, 16ms for 60Hz), clamped to [4, 16] ms.
    inline uint32_t ComputeAnimTimerIntervalMs(uint32_t displayRefreshHz) noexcept
    {
        if (displayRefreshHz < 30u || displayRefreshHz > 500u)
            return 16u;
        const double rawMs = 1000.0 / static_cast<double>(displayRefreshHz);
        const int rounded = static_cast<int>(std::lround(rawMs));
        return static_cast<uint32_t>(std::clamp(rounded, 4, 16));
    }

    // Frame-rate-independent exponential smoothing factor: 1 - exp(-ratePerSec * dtSeconds).
    // Produces identical visual speed at 60 Hz, 120 Hz, 144 Hz, 165 Hz, and 240 Hz.
    inline double ComputeExpSmoothingAlpha(double dtSeconds, double ratePerSec) noexcept
    {
        if (ratePerSec <= 0.0)
            return 0.0;
        const double dt = std::clamp(dtSeconds, 0.0005, 0.05);
        return std::clamp(1.0 - std::exp(-ratePerSec * dt), 0.0, 1.0);
    }
} // namespace winrings
