#pragma once

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <atomic>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace winrings
{
    struct WindowEntry
    {
        HWND hwnd = nullptr;
        DWORD pid = 0;
        std::wstring title;
        bool isMinimized = false;
    };

    struct AppWindowGroup
    {
        std::wstring normalizedKey;
        std::wstring exePath;
        std::wstring aumid;
        std::wstring processName;
        Microsoft::WRL::ComPtr<IWICBitmapSource> iconBitmap;
        std::vector<WindowEntry> windows;
    };

    class WindowTracker
    {
    public:
        WindowTracker() = default;
        ~WindowTracker();

        WindowTracker(const WindowTracker&) = delete;
        WindowTracker& operator=(const WindowTracker&) = delete;

        bool Initialize(HWND eventWindow, std::function<void()> onWindowsChanged = {});
        void Shutdown();

        void SetLiveWindowNotifyEnabled(bool enabled) noexcept;
        void OnWinEventForeground(HWND hwnd);
        void OnLaunchPromoteTimerTick() noexcept;
        void RecordForegroundBeforeOpen(HWND ignoreOverlayHwnd);

        HWND LastActiveWindow() const noexcept { return m_lastActiveWindow; }
        HWND PreviousActiveWindow() const noexcept { return m_previousActiveWindow; }
        HWND ResolvePreviousSwitchTarget(HWND ignoreOverlayHwnd) const;
        void SwapActiveHistory(HWND activated) noexcept;

        std::vector<AppWindowGroup> EnumerateGroupedWindows(HWND ignoreHwnd);
        Microsoft::WRL::ComPtr<IWICBitmapSource> GetShellIconBitmap(const std::wstring& path);
        Microsoft::WRL::ComPtr<IWICBitmapSource> GetStockIconBitmap(int stockIconId);
        IWICImagingFactory* WicFactory() const noexcept { return m_wicFactory.Get(); }

        void ActivateWindow(HWND target, bool centerOnActiveMonitor, bool pointerFollow);
        bool IsWindowOnTopLayer(HWND target) const noexcept;
        void ArmLaunchForegroundPromotion(DWORD durationMs = 3500) noexcept;
        void CancelPointerGlide() noexcept;
        bool IsPointerGlideActive() const noexcept { return m_glidingAtomic.load(std::memory_order_acquire); }
        void OnUserMouseMove(POINT screenPt) noexcept;
        void OnGlideTimerTick() noexcept;

        static void MinimizeWindow(HWND hwnd) noexcept;
        static void CloseWindow(HWND hwnd) noexcept;
        static void EndTaskForWindows(const std::vector<WindowEntry>& windows) noexcept;
        static std::wstring TryGetProcessAumid(DWORD pid);
        static std::wstring ResolveAumidForPackageFamily(const std::wstring& packageFamilyName);
        static std::wstring NormalizeAppKey(const std::wstring& exePath, const std::wstring& fallbackName);
        static bool AppKeysMatch(const std::wstring& a, const std::wstring& b);
        static bool IsEligibleWindow(HWND hwnd, HWND shellWindow, HWND ignoreHwnd,
            DWORD selfPid, std::wstring& outTitle, DWORD& outPid, std::wstring& outExePath);

    private:
        static void CALLBACK WinEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd,
            LONG idObject, LONG idChild, DWORD eventThread, DWORD eventTime);

        void HandleWinEvent(DWORD event, HWND hwnd);
        void SyncLiveWindowHooks() noexcept;
        void UnhookLiveWindowHooks() noexcept;
        Microsoft::WRL::ComPtr<IWICBitmapSource> ConvertHIconToWic(HICON hIcon);
        Microsoft::WRL::ComPtr<IWICBitmapSource> GetWindowIconBitmap(
            HWND hwnd, const std::wstring& exePath, const std::wstring& aumid);
        void SeedMruFromEnumWindows();
        void PromoteInMru(HWND hwnd);
        void RemoveFromMru(HWND hwnd);

        HWND m_eventWindow = nullptr;
        std::function<void()> m_onWindowsChanged;
        HWINEVENTHOOK m_fgHook = nullptr;
        HWINEVENTHOOK m_liveMinHook = nullptr;
        HWINEVENTHOOK m_liveObjHook = nullptr;
        HWINEVENTHOOK m_liveNameHook = nullptr;
        HWINEVENTHOOK m_liveCloakHook = nullptr;
        bool m_liveNotifyEnabled = false;
        Microsoft::WRL::ComPtr<IWICImagingFactory> m_wicFactory;
        std::unordered_map<std::wstring, Microsoft::WRL::ComPtr<IWICBitmapSource>> m_iconCache;
        std::unordered_map<std::wstring, ULONGLONG> m_iconMissUntil;
        std::unordered_set<HWND> m_knownTopWindows;

        std::vector<HWND> m_mruOrder;
        HWND m_lastActiveWindow = nullptr;
        HWND m_previousActiveWindow = nullptr;
        ULONGLONG m_pendingLaunchExpireTick = 0;

        // Non-blocking pointer glide state
        std::atomic<bool> m_glidingAtomic{ false };
        bool m_gliding = false;
        HWND m_glideTargetHwnd = nullptr;
        POINT m_glideStart{};
        POINT m_glideTarget{};
        POINT m_glideLastExpected{};
        POINT m_glideNextExpected{};
        int m_glideStep = 0;

        static WindowTracker* s_instance;
    };
} // namespace winrings
