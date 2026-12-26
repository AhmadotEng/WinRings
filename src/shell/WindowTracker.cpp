#include "WindowTracker.h"

#include <Dwmapi.h>
#include <ShlObj.h>
#include <Shellapi.h>
#include <appmodel.h>
#include <commoncontrols.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cwctype>
#include <mutex>
#include <unordered_set>

#include "../shared/IconScaleMath.h"
#include "../shared/RadialMath.h"
#include "../shared/RuntimePerfMath.h"
#include "../shared/SlotMatching.h"
#include "../shared/WindowVisibilityMath.h"
#include "../shared/WinRingsIdentity.h"

namespace winrings
{
    WindowTracker* WindowTracker::s_instance = nullptr;

    namespace
    {
        constexpr UINT_PTR kGlideTimerId = 9001;
        constexpr UINT_PTR kLaunchPromoteTimerId = 9002;
        constexpr UINT kGlideStepMs = 10;
        constexpr int kGlideTotalSteps = 16;
        constexpr DWORD kEventObjectCloaked = 0x8017u;
        constexpr DWORD kEventObjectUncloaked = 0x8018u;
        constexpr ULONG_PTR kWinRingsInjectedExtra = 0x5752494Eu; // 'WRIN' (ignored by InputEngine)
        constexpr WORD kForegroundUnlockVk = 0xE8; // VK_NONAME harmless unlock tap

        std::wstring ToLowerCopy(std::wstring s)
        {
            for (auto& ch : s)
                ch = static_cast<wchar_t>(std::towlower(ch));
            return s;
        }

        std::wstring TryGetProcessImagePath(DWORD pid)
        {
            if (!pid)
                return {};
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (!proc)
                return {};
            wchar_t buf[1024]{};
            DWORD size = _countof(buf);
            std::wstring out;
            if (QueryFullProcessImageNameW(proc, 0, buf, &size) && size > 0)
                out.assign(buf, size);
            CloseHandle(proc);
            return out;
        }

        std::wstring FileNameOf(const std::wstring& path)
        {
            const size_t slash = path.find_last_of(L"\\/");
            return (slash != std::wstring::npos) ? path.substr(slash + 1) : path;
        }

        std::wstring FileStemOf(const std::wstring& path)
        {
            std::wstring name = FileNameOf(path);
            const size_t dot = name.find_last_of(L'.');
            return (dot != std::wstring::npos) ? name.substr(0, dot) : name;
        }

        struct UwpChildQuery
        {
            DWORD hostPid = 0;
            DWORD realPid = 0;
        };

        BOOL CALLBACK FindUwpChildProc(HWND child, LPARAM lp)
        {
            auto* q = reinterpret_cast<UwpChildQuery*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(child, &pid);
            if (pid && pid != q->hostPid)
            {
                q->realPid = pid;
                return FALSE;
            }
            return TRUE;
        }

        void CenterWindowOnCursorMonitor(HWND hWnd)
        {
            POINT cursorPt{};
            RECT winRect{};
            if (!GetCursorPos(&cursorPt) || !GetWindowRect(hWnd, &winRect))
                return;

            HMONITOR monitor = MonitorFromPoint(cursorPt, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{ sizeof(mi) };
            if (!GetMonitorInfoW(monitor, &mi))
                return;

            const int workW = mi.rcWork.right - mi.rcWork.left;
            const int workH = mi.rcWork.bottom - mi.rcWork.top;
            const int winW = winRect.right - winRect.left;
            const int winH = winRect.bottom - winRect.top;
            const int newW = (std::min)(winW, workW);
            const int newH = (std::min)(winH, workH);
            const int newX = mi.rcWork.left + (workW - newW) / 2;
            const int newY = mi.rcWork.top + (workH - newH) / 2;
            SetWindowPos(hWnd, nullptr, newX, newY, newW, newH, SWP_NOZORDER | SWP_SHOWWINDOW);
        }

        bool IsIgnoredShellClass(const wchar_t* cls) noexcept
        {
            return cls && IsIgnoredShellWindowClass(cls);
        }

        int GetWicBitmapWidthPx(IWICBitmapSource* src) noexcept
        {
            if (!src)
                return 0;
            UINT w = 0, h = 0;
            return SUCCEEDED(src->GetSize(&w, &h)) ? static_cast<int>(w) : 0;
        }

        Microsoft::WRL::ComPtr<IWICBitmapSource> CropTopLeftPaddedWicIfNeeded(
            IWICImagingFactory* wic, IWICBitmapSource* src)
        {
            if (!wic || !src)
                return src;
            UINT w = 0, h = 0;
            if (FAILED(src->GetSize(&w, &h)) || w < 64u || h < 64u || w > 512u || h > 512u)
                return src;

            const UINT stride = w * 4u;
            std::vector<uint8_t> pixels(static_cast<size_t>(stride) * h, 0u);
            if (FAILED(src->CopyPixels(nullptr, stride, static_cast<UINT>(pixels.size()), pixels.data())))
                return src;

            const IconCropBox crop = DetectPaddedOrFramedIconCrop(
                pixels.data(), static_cast<int>(w), static_cast<int>(h), static_cast<int>(stride));
            if (!crop.needsCrop)
                return src;

            Microsoft::WRL::ComPtr<IWICBitmapClipper> clipper;
            if (FAILED(wic->CreateBitmapClipper(clipper.GetAddressOf())) || !clipper)
                return src;
            const WICRect rc{ crop.x, crop.y, crop.width, crop.height };
            if (FAILED(clipper->Initialize(src, &rc)))
                return src;
            return clipper;
        }

        Microsoft::WRL::ComPtr<IWICBitmapSource> ConvertHBitmapToWicPbgra(
            IWICImagingFactory* wic, HBITMAP hbm)
        {
            if (!wic || !hbm)
                return nullptr;

            BITMAP bm{};
            if (GetObjectW(hbm, sizeof(bm), &bm) == 0 || bm.bmWidth <= 0 || bm.bmHeight <= 0)
                return nullptr;

            WICBitmapAlphaChannelOption alphaOpt = WICBitmapUseAlpha;
            if (bm.bmBitsPixel == 32)
            {
                BITMAPINFO bmi{};
                bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bmi.bmiHeader.biWidth = bm.bmWidth;
                bmi.bmiHeader.biHeight = -bm.bmHeight;
                bmi.bmiHeader.biPlanes = 1;
                bmi.bmiHeader.biBitCount = 32;
                bmi.bmiHeader.biCompression = BI_RGB;

                std::vector<DWORD> pixels(static_cast<size_t>(bm.bmWidth) * static_cast<size_t>(bm.bmHeight), 0);
                HDC hdc = GetDC(nullptr);
                const int rows = hdc ? GetDIBits(hdc, hbm, 0, static_cast<UINT>(bm.bmHeight),
                    pixels.data(), &bmi, DIB_RGB_COLORS) : 0;
                if (hdc)
                    ReleaseDC(nullptr, hdc);

                if (rows > 0)
                {
                    bool hasAnyAlpha = false;
                    for (DWORD px : pixels)
                    {
                        if ((px & 0xFF000000u) != 0)
                        {
                            hasAnyAlpha = true;
                            break;
                        }
                    }
                    alphaOpt = hasAnyAlpha ? WICBitmapUseAlpha : WICBitmapIgnoreAlpha;
                }
            }
            else
            {
                alphaOpt = WICBitmapIgnoreAlpha;
            }

            Microsoft::WRL::ComPtr<IWICBitmap> wicBmp;
            if (FAILED(wic->CreateBitmapFromHBITMAP(hbm, nullptr, alphaOpt, wicBmp.GetAddressOf())) || !wicBmp)
                return nullptr;

            Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
            if (FAILED(wic->CreateFormatConverter(converter.GetAddressOf())) || !converter)
                return nullptr;
            if (FAILED(converter->Initialize(wicBmp.Get(), GUID_WICPixelFormat32bppPBGRA,
                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
                return nullptr;

            return CropTopLeftPaddedWicIfNeeded(wic, converter.Get());
        }
    } // namespace

    WindowTracker::~WindowTracker()
    {
        Shutdown();
    }

    bool WindowTracker::Initialize(HWND eventWindow, std::function<void()> onWindowsChanged)
    {
        m_eventWindow = eventWindow;
        m_onWindowsChanged = std::move(onWindowsChanged);
        s_instance = this;

        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(m_wicFactory.ReleaseAndGetAddressOf()));

        SeedMruFromEnumWindows();

        // Always-on lightweight foreground tracker (zero reliance on explorer.exe / RegisterShellHookWindow).
        // Lifecycle hooks (SHOW/HIDE/DESTROY/NAMECHANGE/MINIMIZE/CLOAK) are armed on-demand only while the
        // Ring is open or during the brief post-launch foreground promotion window, keeping idle CPU at ~0%.
        m_fgHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
            nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNTHREAD);

        HWND fg = GetForegroundWindow();
        if (fg)
            OnWinEventForeground(fg);
        return true;
    }

    void WindowTracker::Shutdown()
    {
        CancelPointerGlide();
        if (m_eventWindow)
            KillTimer(m_eventWindow, kLaunchPromoteTimerId);
        m_liveNotifyEnabled = false;
        m_pendingLaunchExpireTick = 0;
        UnhookLiveWindowHooks();
        if (m_fgHook)
        {
            UnhookWinEvent(m_fgHook);
            m_fgHook = nullptr;
        }
        m_iconCache.clear();
        m_iconMissUntil.clear();
        m_knownTopWindows.clear();
        m_mruOrder.clear();
        m_onWindowsChanged = nullptr;
        m_wicFactory.Reset();
        if (s_instance == this)
            s_instance = nullptr;
        m_eventWindow = nullptr;
    }

    void WindowTracker::UnhookLiveWindowHooks() noexcept
    {
        if (m_liveMinHook) { UnhookWinEvent(m_liveMinHook); m_liveMinHook = nullptr; }
        if (m_liveObjHook) { UnhookWinEvent(m_liveObjHook); m_liveObjHook = nullptr; }
        if (m_liveNameHook) { UnhookWinEvent(m_liveNameHook); m_liveNameHook = nullptr; }
        if (m_liveCloakHook) { UnhookWinEvent(m_liveCloakHook); m_liveCloakHook = nullptr; }
    }

    void WindowTracker::SyncLiveWindowHooks() noexcept
    {
        const bool needLive = m_liveNotifyEnabled || (m_pendingLaunchExpireTick > 0);
        if (!needLive)
        {
            UnhookLiveWindowHooks();
            return;
        }
        constexpr DWORD kFlags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNTHREAD;
        if (!m_liveMinHook)
        {
            m_liveMinHook = SetWinEventHook(
                EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, WinEventProc, 0, 0, kFlags);
        }
        if (!m_liveObjHook)
        {
            m_liveObjHook = SetWinEventHook(
                EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE, nullptr, WinEventProc, 0, 0, kFlags);
        }
        if (!m_liveNameHook)
        {
            m_liveNameHook = SetWinEventHook(
                EVENT_OBJECT_NAMECHANGE, EVENT_OBJECT_NAMECHANGE, nullptr, WinEventProc, 0, 0, kFlags);
        }
        if (!m_liveCloakHook)
        {
            m_liveCloakHook = SetWinEventHook(
                kEventObjectCloaked, kEventObjectUncloaked, nullptr, WinEventProc, 0, 0, kFlags);
        }
    }

    void WindowTracker::SetLiveWindowNotifyEnabled(bool enabled) noexcept
    {
        if (m_liveNotifyEnabled == enabled)
            return;
        m_liveNotifyEnabled = enabled;
        SyncLiveWindowHooks();
    }

    void WindowTracker::OnLaunchPromoteTimerTick() noexcept
    {
        if (m_pendingLaunchExpireTick > 0 && GetTickCount64() >= m_pendingLaunchExpireTick)
        {
            m_pendingLaunchExpireTick = 0;
            SyncLiveWindowHooks();
        }
    }

    void CALLBACK WindowTracker::WinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd,
        LONG idObject, LONG idChild, DWORD, DWORD)
    {
        try
        {
            if (!s_instance || !hwnd || idObject != OBJID_WINDOW || idChild != CHILDID_SELF)
                return;
            s_instance->HandleWinEvent(event, hwnd);
        }
        catch (...) {}
    }

    void WindowTracker::HandleWinEvent(DWORD event, HWND hwnd)
    {
        if (event == EVENT_SYSTEM_FOREGROUND)
        {
            OnWinEventForeground(hwnd);
            if (m_liveNotifyEnabled && m_onWindowsChanged && IsWindow(hwnd))
            {
                wchar_t cls[128]{};
                GetClassNameW(hwnd, cls, _countof(cls));
                if (!IsIgnoredShellClass(cls))
                    m_onWindowsChanged();
            }
            return;
        }

        if (event == EVENT_OBJECT_DESTROY)
        {
            const bool wasKnown = (m_knownTopWindows.erase(hwnd) > 0);
            RemoveFromMru(hwnd);
            if (wasKnown && m_liveNotifyEnabled && m_onWindowsChanged)
                m_onWindowsChanged();
            return;
        }

        if (!IsWindow(hwnd) || GetAncestor(hwnd, GA_ROOT) != hwnd)
            return;

        wchar_t cls[128]{};
        GetClassNameW(hwnd, cls, _countof(cls));
        if (IsIgnoredShellClass(cls))
            return;

        if (m_pendingLaunchExpireTick > 0 &&
            (event == EVENT_OBJECT_SHOW || event == kEventObjectUncloaked || event == EVENT_OBJECT_NAMECHANGE))
        {
            const ULONGLONG nowTick = GetTickCount64();
            if (nowTick > m_pendingLaunchExpireTick)
            {
                m_pendingLaunchExpireTick = 0;
                SyncLiveWindowHooks();
            }
            else
            {
                std::wstring title;
                std::wstring exePath;
                DWORD pid = 0;
                const bool eligible = IsEligibleWindow(hwnd, GetShellWindow(), nullptr, 0, title, pid, exePath);
                if (ShouldPromoteNewlyCreatedWindowToForeground(nowTick, m_pendingLaunchExpireTick, eligible))
                {
                    m_pendingLaunchExpireTick = 0;
                    if (m_eventWindow)
                        KillTimer(m_eventWindow, kLaunchPromoteTimerId);
                    SyncLiveWindowHooks();
                    PromoteInMru(hwnd);
                    if (GetForegroundWindow() != hwnd)
                        ActivateWindow(hwnd, false, false);
                }
            }
        }

        if (!m_liveNotifyEnabled || !m_onWindowsChanged)
            return;

        if (event == EVENT_OBJECT_HIDE || event == kEventObjectCloaked)
        {
            if (m_knownTopWindows.count(hwnd) != 0)
                m_onWindowsChanged();
            return;
        }

        const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if ((exStyle & WS_EX_TOOLWINDOW) != 0 && (exStyle & WS_EX_APPWINDOW) == 0)
            return;

        if (event == EVENT_OBJECT_SHOW || event == kEventObjectUncloaked)
            PromoteInMru(hwnd);

        m_onWindowsChanged();
    }

    void WindowTracker::OnWinEventForeground(HWND hwnd)
    {
        if (!hwnd || !IsWindow(hwnd))
            return;
        wchar_t cls[128]{};
        GetClassNameW(hwnd, cls, _countof(cls));
        if (IsIgnoredShellClass(cls))
            return;

        if (hwnd != m_lastActiveWindow)
        {
            if (m_lastActiveWindow && IsWindow(m_lastActiveWindow))
                m_previousActiveWindow = m_lastActiveWindow;
            m_lastActiveWindow = hwnd;
        }
        PromoteInMru(hwnd);
    }

    void WindowTracker::RecordForegroundBeforeOpen(HWND ignoreOverlayHwnd)
    {
        HWND fg = GetForegroundWindow();
        if (!fg || fg == ignoreOverlayHwnd)
            return;
        OnWinEventForeground(fg);
    }

    void WindowTracker::SwapActiveHistory(HWND activated) noexcept
    {
        if (!activated || activated == m_lastActiveWindow)
            return;
        m_previousActiveWindow = m_lastActiveWindow;
        m_lastActiveWindow = activated;
        PromoteInMru(activated);
    }

    HWND WindowTracker::ResolvePreviousSwitchTarget(HWND ignoreOverlayHwnd) const
    {
        auto isValidTarget = [&](HWND h) -> bool {
            if (!h || h == ignoreOverlayHwnd || !IsWindow(h) || !IsWindowVisible(h))
                return false;
            wchar_t cls[128]{};
            GetClassNameW(h, cls, _countof(cls));
            return !IsIgnoredShellClass(cls);
        };

        HWND current = GetForegroundWindow();
        if (!isValidTarget(current))
            current = m_lastActiveWindow;

        if (isValidTarget(m_previousActiveWindow) && m_previousActiveWindow != current)
            return m_previousActiveWindow;

        for (HWND h : m_mruOrder)
        {
            if (isValidTarget(h) && h != current)
                return h;
        }

        struct FindPrevCtx
        {
            HWND current = nullptr;
            HWND ignore = nullptr;
            HWND shell = nullptr;
            HWND found = nullptr;
        };
        FindPrevCtx ctx{ current, ignoreOverlayHwnd, GetShellWindow(), nullptr };
        EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<FindPrevCtx*>(lp);
            if (hwnd == c->current || hwnd == c->ignore)
                return TRUE;
            std::wstring title, exe;
            DWORD pid = 0;
            if (IsEligibleWindow(hwnd, c->shell, c->ignore, 0, title, pid, exe))
            {
                c->found = hwnd;
                return FALSE;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));

        if (ctx.found)
            return ctx.found;
        return isValidTarget(m_lastActiveWindow) ? m_lastActiveWindow : nullptr;
    }

    void WindowTracker::PromoteInMru(HWND hwnd)
    {
        RemoveFromMru(hwnd);
        m_mruOrder.insert(m_mruOrder.begin(), hwnd);
        if (m_mruOrder.size() > 128)
            m_mruOrder.resize(128);
    }

    void WindowTracker::RemoveFromMru(HWND hwnd)
    {
        m_mruOrder.erase(std::remove(m_mruOrder.begin(), m_mruOrder.end(), hwnd), m_mruOrder.end());
        if (m_previousActiveWindow == hwnd)
            m_previousActiveWindow = nullptr;
        if (m_lastActiveWindow == hwnd)
            m_lastActiveWindow = m_previousActiveWindow;
    }

    void WindowTracker::SeedMruFromEnumWindows()
    {
        m_mruOrder.clear();
        struct SeedCtx { std::vector<HWND>* list; HWND shell; };
        SeedCtx ctx{ &m_mruOrder, GetShellWindow() };
        EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<SeedCtx*>(lp);
            std::wstring title, exe;
            DWORD pid = 0;
            if (IsEligibleWindow(hwnd, c->shell, nullptr, 0, title, pid, exe))
                c->list->push_back(hwnd);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));
    }

    bool WindowTracker::IsEligibleWindow(HWND hwnd, HWND shellWindow, HWND ignoreHwnd,
        DWORD, std::wstring& outTitle, DWORD& outPid, std::wstring& outExePath)
    {
        if (!hwnd || hwnd == shellWindow || hwnd == ignoreHwnd)
            return false;
        if (!IsWindowVisible(hwnd))
            return false;
        if (GetAncestor(hwnd, GA_ROOT) != hwnd)
            return false;

        wchar_t cls[128]{};
        GetClassNameW(hwnd, cls, _countof(cls));
        if (IsIgnoredShellClass(cls))
            return false;

        const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if ((exStyle & WS_EX_TOOLWINDOW) != 0 && (exStyle & WS_EX_APPWINDOW) == 0)
            return false;

        // Require unowned root window unless it explicitly opts into the taskbar/switcher via WS_EX_APPWINDOW.
        HWND owner = GetWindow(hwnd, GW_OWNER);
        if (owner != nullptr && (exStyle & WS_EX_APPWINDOW) == 0)
            return false;

        int cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0)
            return false;

        // Use InternalGetWindowText instead of GetWindowTextLengthW/GetWindowTextW so enumerating
        // windows owned by another thread in the same process (e.g. WinRings Settings) NEVER sends
        // synchronous WM_GETTEXTLENGTH/WM_GETTEXT and cannot deadlock cross-thread IPC.
        wchar_t titleBuf[512]{};
        const int actual = InternalGetWindowText(hwnd, titleBuf, _countof(titleBuf));
        if (actual <= 0)
            return false;
        std::wstring title(titleBuf, static_cast<size_t>(actual));

        // Trim whitespace
        while (!title.empty() && std::iswspace(title.back())) title.pop_back();
        size_t start = 0;
        while (start < title.size() && std::iswspace(title[start])) ++start;
        if (start > 0) title.erase(0, start);
        if (title.empty())
            return false;

        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (!pid)
            return false;

        if (_wcsicmp(cls, L"ApplicationFrameWindow") == 0)
        {
            UwpChildQuery q{ pid, 0 };
            EnumChildWindows(hwnd, FindUwpChildProc, reinterpret_cast<LPARAM>(&q));
            if (q.realPid)
                pid = q.realPid;
        }

        outPid = pid;
        outTitle = std::move(title);
        outExePath = TryGetProcessImagePath(pid);
        if ((exStyle & WS_EX_APPWINDOW) == 0 && !outExePath.empty() &&
            IsIgnoredShellChromeExeName(FileNameOf(outExePath)))
        {
            return false;
        }
        return true;
    }

    std::wstring WindowTracker::TryGetProcessAumid(DWORD pid)
    {
        if (!pid)
            return {};
        HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!proc)
            return {};

        UINT32 len = 0;
        const LONG probeRc = GetApplicationUserModelId(proc, &len, nullptr);
        std::wstring out;
        if (probeRc == ERROR_INSUFFICIENT_BUFFER && len > 1 && len <= APPLICATION_USER_MODEL_ID_MAX_LENGTH)
        {
            std::wstring buf(len, L'\0');
            if (GetApplicationUserModelId(proc, &len, buf.data()) == ERROR_SUCCESS && len > 1)
            {
                buf.resize(len - 1);
                out = std::move(buf);
            }
        }
        CloseHandle(proc);
        return out;
    }

    std::wstring WindowTracker::ResolveAumidForPackageFamily(const std::wstring& packageFamilyName)
    {
        const std::wstring trimmed = TrimCopyW(packageFamilyName);
        if (trimmed.empty())
            return {};

        const std::wstring cacheKey = ToLowerCopy(trimmed);
        const ULONGLONG nowTick = GetTickCount64();
        static std::mutex s_pkgMutex;
        static std::unordered_map<std::wstring, std::wstring> s_pkgFamilyToAumid;
        static std::unordered_map<std::wstring, ULONGLONG> s_pkgMissUntil;
        {
            std::lock_guard<std::mutex> lock(s_pkgMutex);
            if (auto it = s_pkgFamilyToAumid.find(cacheKey); it != s_pkgFamilyToAumid.end())
                return it->second;
            if (auto mit = s_pkgMissUntil.find(cacheKey); mit != s_pkgMissUntil.end() && nowTick < mit->second)
                return {};
        }

        auto recordMiss = [&]() {
            std::lock_guard<std::mutex> lock(s_pkgMutex);
            if (s_pkgMissUntil.size() >= 128)
                s_pkgMissUntil.clear();
            s_pkgMissUntil[cacheKey] = nowTick + 10000ULL;
        };

        UINT32 pkgCount = 0;
        UINT32 bufLen = 0;
        if (GetPackagesByPackageFamily(trimmed.c_str(), &pkgCount, nullptr, &bufLen, nullptr) != ERROR_INSUFFICIENT_BUFFER ||
            pkgCount == 0 || bufLen == 0)
        {
            recordMiss();
            return {};
        }

        std::vector<PWSTR> pkgNames(pkgCount, nullptr);
        std::vector<WCHAR> nameBuf(bufLen, L'\0');
        if (GetPackagesByPackageFamily(trimmed.c_str(), &pkgCount, pkgNames.data(), &bufLen, nameBuf.data()) != ERROR_SUCCESS ||
            pkgCount == 0)
        {
            recordMiss();
            return {};
        }

        std::wstring resolved;
        for (UINT32 i = 0; i < pkgCount && resolved.empty(); ++i)
        {
            if (!pkgNames[i] || !pkgNames[i][0])
                continue;
            PACKAGE_INFO_REFERENCE pkgInfo = nullptr;
            if (OpenPackageInfoByFullName(pkgNames[i], 0, &pkgInfo) != ERROR_SUCCESS || !pkgInfo)
                continue;

            UINT32 appBufLen = 0;
            UINT32 appCount = 0;
            if (GetPackageApplicationIds(pkgInfo, &appBufLen, nullptr, &appCount) == ERROR_INSUFFICIENT_BUFFER &&
                appBufLen > 0 && appCount > 0)
            {
                std::vector<BYTE> appBuf(appBufLen, 0u);
                if (GetPackageApplicationIds(pkgInfo, &appBufLen, appBuf.data(), &appCount) == ERROR_SUCCESS &&
                    appCount > 0)
                {
                    const auto* appIds = reinterpret_cast<const PCWSTR*>(appBuf.data());
                    for (UINT32 a = 0; a < appCount; ++a)
                    {
                        if (appIds[a] && appIds[a][0])
                        {
                            std::wstring candidate = TrimCopyW(appIds[a]);
                            if (!candidate.empty())
                            {
                                if (candidate.find(L'!') == std::wstring::npos)
                                    candidate = trimmed + L"!" + candidate;
                                resolved = std::move(candidate);
                                break;
                            }
                        }
                    }
                }
            }
            ClosePackageInfo(pkgInfo);
        }

        if (!resolved.empty())
        {
            std::lock_guard<std::mutex> lock(s_pkgMutex);
            if (s_pkgFamilyToAumid.size() >= 256)
                s_pkgFamilyToAumid.clear();
            s_pkgFamilyToAumid.emplace(cacheKey, resolved);
            s_pkgMissUntil.erase(cacheKey);
        }
        else
        {
            recordMiss();
        }
        return resolved;
    }

    std::wstring WindowTracker::NormalizeAppKey(const std::wstring& exePath, const std::wstring& fallbackName)
    {
        std::wstring raw = !exePath.empty() ? ToLowerCopy(exePath) : ToLowerCopy(fallbackName);
        for (auto& ch : raw)
        {
            if (ch == L'/')
                ch = L'\\';
        }
        return raw;
    }

    bool WindowTracker::AppKeysMatch(const std::wstring& a, const std::wstring& b)
    {
        if (a.empty() || b.empty())
            return false;
        if (a == b)
            return true;
        const bool aHasSlash = (a.find(L'\\') != std::wstring::npos);
        const bool bHasSlash = (b.find(L'\\') != std::wstring::npos);
        if (!aHasSlash || !bHasSlash)
        {
            const std::wstring nameA = FileNameOf(a);
            const std::wstring nameB = FileNameOf(b);
            return !nameA.empty() && nameA == nameB;
        }
        return false;
    }

    std::vector<AppWindowGroup> WindowTracker::EnumerateGroupedWindows(HWND ignoreHwnd)
    {
        struct EnumCtx
        {
            WindowTracker* self;
            HWND shell;
            HWND ignore;
            std::vector<AppWindowGroup> groups;
            std::unordered_map<std::wstring, size_t> indexByKey;
            std::unordered_set<HWND> seenHwnds;
            std::unordered_map<DWORD, std::wstring> pidAumidCache;
        } ctx{ this, GetShellWindow(), ignoreHwnd, {}, {}, {}, {} };

        auto addCandidate = [&](HWND hwnd)
        {
            if (!ctx.seenHwnds.insert(hwnd).second)
                return;

            std::wstring title, exePath;
            DWORD pid = 0;
            if (!IsEligibleWindow(hwnd, ctx.shell, ctx.ignore, 0, title, pid, exePath))
                return;

            std::wstring aumid;
            if (auto pidIt = ctx.pidAumidCache.find(pid); pidIt != ctx.pidAumidCache.end())
            {
                aumid = pidIt->second;
            }
            else
            {
                aumid = TryGetProcessAumid(pid);
                ctx.pidAumidCache.emplace(pid, aumid);
            }
            std::wstring procName = !exePath.empty() ? FileStemOf(exePath) : L"App";
            std::wstring key = !aumid.empty()
                ? (L"aumid:" + ToLowerCopy(aumid))
                : NormalizeAppKey(exePath, procName);
            const bool minimized = IsIconic(hwnd) != FALSE;

            auto it = ctx.indexByKey.find(key);
            if (it == ctx.indexByKey.end())
            {
                AppWindowGroup group;
                group.normalizedKey = key;
                group.exePath = exePath;
                group.aumid = aumid;
                group.processName = procName;
                group.iconBitmap = GetWindowIconBitmap(hwnd, exePath, aumid);
                group.windows.push_back(WindowEntry{ hwnd, pid, std::move(title), minimized });
                ctx.indexByKey.emplace(key, ctx.groups.size());
                ctx.groups.push_back(std::move(group));
            }
            else
            {
                auto& wins = ctx.groups[it->second].windows;
                for (const auto& existing : wins)
                {
                    if (existing.hwnd == hwnd)
                        return;
                }
                wins.push_back(WindowEntry{ hwnd, pid, std::move(title), minimized });
            }
        };

        // Prune dead windows from MRU and seed in MRU order first.
        std::vector<HWND> aliveMru;
        aliveMru.reserve(m_mruOrder.size());
        for (HWND hwnd : m_mruOrder)
        {
            if (IsWindow(hwnd))
            {
                aliveMru.push_back(hwnd);
                addCandidate(hwnd);
            }
        }
        m_mruOrder.swap(aliveMru);

        // Append any newly discovered Z-order windows not yet in MRU.
        EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
            auto* fn = reinterpret_cast<decltype(addCandidate)*>(lp);
            (*fn)(hwnd);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&addCandidate));

        m_knownTopWindows.clear();
        for (auto& g : ctx.groups)
        {
            std::stable_sort(g.windows.begin(), g.windows.end(),
                [](const WindowEntry& a, const WindowEntry& b) {
                    return !a.isMinimized && b.isMinimized;
                });
            for (const auto& w : g.windows)
                m_knownTopWindows.insert(w.hwnd);
        }
        return ctx.groups;
    }

    Microsoft::WRL::ComPtr<IWICBitmapSource> WindowTracker::ConvertHIconToWic(HICON hIcon)
    {
        if (!hIcon || !m_wicFactory)
            return nullptr;

        Microsoft::WRL::ComPtr<IWICBitmap> wicBmp;
        if (FAILED(m_wicFactory->CreateBitmapFromHICON(hIcon, wicBmp.GetAddressOf())) || !wicBmp)
            return nullptr;

        Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
        if (FAILED(m_wicFactory->CreateFormatConverter(converter.GetAddressOf())) || !converter)
            return nullptr;

        if (FAILED(converter->Initialize(wicBmp.Get(), GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            return nullptr;

        return CropTopLeftPaddedWicIfNeeded(m_wicFactory.Get(), converter.Get());
    }

    Microsoft::WRL::ComPtr<IWICBitmapSource> WindowTracker::GetShellIconBitmap(const std::wstring& path)
    {
        if (path.empty() || !m_wicFactory)
            return nullptr;
        const std::wstring cacheKey = L"path:" + ToLowerCopy(path);
        if (auto it = m_iconCache.find(cacheKey); it != m_iconCache.end())
            return it->second;
        const ULONGLONG nowTick = GetTickCount64();
        if (auto mit = m_iconMissUntil.find(cacheKey); mit != m_iconMissUntil.end() && nowTick < mit->second)
            return nullptr;

        Microsoft::WRL::ComPtr<IWICBitmapSource> bmp;

        // 1. Prefer high-res 128x128 native Windows Shell icon via IShellItemImageFactory
        //    (extracts crisp 128-256px Fluent icons for EXEs, MSIX/Store AUMIDs, shortcuts, folders, and files).
        const std::wstring appsAumid = ExtractShellAppsFolderAumid(path);
        Microsoft::WRL::ComPtr<IShellItem> shellItem;
        if (!appsAumid.empty())
        {
            Microsoft::WRL::ComPtr<IShellItem> appsFolder;
            if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr,
                IID_PPV_ARGS(appsFolder.GetAddressOf()))) && appsFolder)
            {
                Microsoft::WRL::ComPtr<IBindCtx> bindCtx;
                CreateBindCtx(0, bindCtx.GetAddressOf());
                SHCreateItemFromRelativeName(appsFolder.Get(), appsAumid.c_str(), bindCtx.Get(),
                    IID_PPV_ARGS(shellItem.GetAddressOf()));
            }
        }
        else
        {
            SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(shellItem.GetAddressOf()));
        }

        if (shellItem)
        {
            Microsoft::WRL::ComPtr<IShellItemImageFactory> imgFactory;
            if (SUCCEEDED(shellItem.As(&imgFactory)) && imgFactory)
            {
                HBITMAP hbm = nullptr;
                HRESULT hrImg = imgFactory->GetImage(
                    SIZE{ kPreferredIconExtractPx, kPreferredIconExtractPx },
                    SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbm);
                if ((FAILED(hrImg) || !hbm) && !appsAumid.empty())
                {
                    if (hbm)
                    {
                        DeleteObject(hbm);
                        hbm = nullptr;
                    }
                    hrImg = imgFactory->GetImage(
                        SIZE{ kPreferredIconExtractPx, kPreferredIconExtractPx },
                        SIIGBF_BIGGERSIZEOK, &hbm);
                }
                if (SUCCEEDED(hrImg) && hbm)
                {
                    bmp = ConvertHBitmapToWicPbgra(m_wicFactory.Get(), hbm);
                    DeleteObject(hbm);
                }
                else if (hbm)
                {
                    DeleteObject(hbm);
                }
            }
        }

        // 2. Fallback to system image list SHIL_JUMBO (256px) / SHIL_EXTRALARGE (48px)
        if (!bmp && appsAumid.empty())
        {
            SHFILEINFOW shfi{};
            if (SHGetFileInfoW(path.c_str(), 0, &shfi, sizeof(shfi), SHGFI_SYSICONINDEX))
            {
                constexpr int kLists[] = { SHIL_JUMBO, SHIL_EXTRALARGE };
                for (int listId : kLists)
                {
                    Microsoft::WRL::ComPtr<IImageList> imgList;
                    if (SUCCEEDED(SHGetImageList(listId, __uuidof(IImageList), reinterpret_cast<void**>(imgList.GetAddressOf()))) && imgList)
                    {
                        HICON hIcon = nullptr;
                        if (SUCCEEDED(imgList->GetIcon(shfi.iIcon, ILD_TRANSPARENT, &hIcon)) && hIcon)
                        {
                            bmp = ConvertHIconToWic(hIcon);
                            DestroyIcon(hIcon);
                            if (bmp)
                                break;
                        }
                    }
                }
            }
        }

        // 3. Final fallback: classic 32x32 SHGFI_LARGEICON
        if (!bmp && appsAumid.empty())
        {
            SHFILEINFOW shfi{};
            if (SHGetFileInfoW(path.c_str(), 0, &shfi, sizeof(shfi), SHGFI_ICON | SHGFI_LARGEICON) && shfi.hIcon)
            {
                bmp = ConvertHIconToWic(shfi.hIcon);
                DestroyIcon(shfi.hIcon);
            }
        }

        if (bmp)
        {
            if (m_iconCache.size() >= 256)
                m_iconCache.clear();
            m_iconCache.emplace(cacheKey, bmp);
            m_iconMissUntil.erase(cacheKey);
        }
        else
        {
            if (m_iconMissUntil.size() >= 128)
                m_iconMissUntil.clear();
            m_iconMissUntil[cacheKey] = nowTick + 10000ULL;
        }
        return bmp;
    }

    Microsoft::WRL::ComPtr<IWICBitmapSource> WindowTracker::GetStockIconBitmap(int stockIconId)
    {
        if (!m_wicFactory)
            return nullptr;
        const std::wstring cacheKey = L"stock:" + std::to_wstring(stockIconId);
        if (auto it = m_iconCache.find(cacheKey); it != m_iconCache.end())
            return it->second;

        Microsoft::WRL::ComPtr<IWICBitmapSource> bmp;

        // 1. Pull high-res 256px (SHIL_JUMBO) or 48px (SHIL_EXTRALARGE) stock icon (e.g. Recycle Bin, Folder)
        SHSTOCKICONINFO siiIdx{ sizeof(siiIdx) };
        if (SUCCEEDED(SHGetStockIconInfo(static_cast<SHSTOCKICONID>(stockIconId), SHGSI_SYSICONINDEX, &siiIdx)))
        {
            constexpr int kLists[] = { SHIL_JUMBO, SHIL_EXTRALARGE };
            for (int listId : kLists)
            {
                Microsoft::WRL::ComPtr<IImageList> imgList;
                if (SUCCEEDED(SHGetImageList(listId, __uuidof(IImageList), reinterpret_cast<void**>(imgList.GetAddressOf()))) && imgList)
                {
                    HICON hIcon = nullptr;
                    if (SUCCEEDED(imgList->GetIcon(siiIdx.iSysImageIndex, ILD_TRANSPARENT, &hIcon)) && hIcon)
                    {
                        bmp = ConvertHIconToWic(hIcon);
                        DestroyIcon(hIcon);
                        if (bmp)
                            break;
                    }
                }
            }
        }

        // 2. Final fallback: SHGSI_LARGEICON
        if (!bmp)
        {
            SHSTOCKICONINFO sii{ sizeof(sii) };
            if (SUCCEEDED(SHGetStockIconInfo(static_cast<SHSTOCKICONID>(stockIconId),
                SHGSI_ICON | SHGSI_LARGEICON, &sii)) && sii.hIcon)
            {
                bmp = ConvertHIconToWic(sii.hIcon);
                DestroyIcon(sii.hIcon);
            }
        }

        if (bmp)
        {
            if (m_iconCache.size() >= 256)
                m_iconCache.clear();
            m_iconCache.emplace(cacheKey, bmp);
        }
        return bmp;
    }

    Microsoft::WRL::ComPtr<IWICBitmapSource> WindowTracker::GetWindowIconBitmap(
        HWND hwnd, const std::wstring& exePath, const std::wstring& aumid)
    {
        const std::wstring exeName = FileNameOf(exePath);
        if (!exePath.empty() && _wcsicmp(exeName.c_str(), L"explorer.exe") == 0)
            return GetShellIconBitmap(exePath);

        const std::wstring cacheKey = !aumid.empty()
            ? (L"win:aumid:" + ToLowerCopy(aumid))
            : (!exePath.empty() ? (L"win:" + ToLowerCopy(exePath)) : std::wstring());
        if (!cacheKey.empty())
        {
            if (auto it = m_iconCache.find(cacheKey); it != m_iconCache.end())
                return it->second;
        }

        const bool isGenericHost = IsGenericWindowHostExe(exeName);

        // For regular native apps, try the high-res 128-256px EXE shell icon first so we never
        // settle for a blurry 32x32 WM_GETICON when a crisp high-res icon exists in the binary.
        // For MSIX/UWP apps whose EXE lacks a high-res icon, fall back to shell:AppsFolder\<AUMID>.
        Microsoft::WRL::ComPtr<IWICBitmapSource> shellBmp;
        int shellW = 0;
        if (!exePath.empty())
        {
            shellBmp = GetShellIconBitmap(exePath);
            shellW = GetWicBitmapWidthPx(shellBmp.Get());
        }
        if (!aumid.empty() && (!shellBmp || shellW < 64))
        {
            auto aumidBmp = GetShellIconBitmap(MakeShellAppsFolderTarget(aumid));
            const int aumidW = GetWicBitmapWidthPx(aumidBmp.Get());
            if (aumidBmp && aumidW >= shellW)
            {
                shellBmp = std::move(aumidBmp);
                shellW = aumidW;
            }
        }
        if ((!isGenericHost || !aumid.empty()) && shellBmp && shellW >= 64)
        {
            if (!cacheKey.empty())
            {
                if (m_iconCache.size() >= 256)
                    m_iconCache.clear();
                m_iconCache.emplace(cacheKey, shellBmp);
            }
            return shellBmp;
        }

        HICON hIcon = nullptr;
        DWORD winPid = 0;
        GetWindowThreadProcessId(hwnd, &winPid);
        if (winPid != GetCurrentProcessId())
        {
            DWORD_PTR res = 0;
            if (SendMessageTimeoutW(hwnd, WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG, 40, &res) && res)
                hIcon = reinterpret_cast<HICON>(res);
            else if (SendMessageTimeoutW(hwnd, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG, 40, &res) && res)
                hIcon = reinterpret_cast<HICON>(res);
        }
        if (!hIcon)
            hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICON));
        if (!hIcon)
            hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICONSM));

        Microsoft::WRL::ComPtr<IWICBitmapSource> winBmp = hIcon ? ConvertHIconToWic(hIcon) : nullptr;
        const int winW = GetWicBitmapWidthPx(winBmp.Get());

        Microsoft::WRL::ComPtr<IWICBitmapSource> chosen =
            ShouldPreferShellIconOverWindowIcon(isGenericHost && aumid.empty(), shellW, winW) ? shellBmp : winBmp;
        if (!chosen)
            chosen = shellBmp ? shellBmp : winBmp;

        if (chosen && !cacheKey.empty() && (!isGenericHost || !aumid.empty()))
        {
            if (m_iconCache.size() >= 256)
                m_iconCache.clear();
            m_iconCache.emplace(cacheKey, chosen);
        }
        return chosen;
    }

    bool WindowTracker::IsWindowOnTopLayer(HWND target) const noexcept
    {
        if (!target || !IsWindow(target) || !IsWindowVisible(target) || IsIconic(target))
            return false;

        RECT targetRc{};
        if (FAILED(DwmGetWindowAttribute(target, DWMWA_EXTENDED_FRAME_BOUNDS, &targetRc, sizeof(targetRc))))
        {
            if (!GetWindowRect(target, &targetRc))
                return false;
        }

        HMONITOR mon = MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{ sizeof(mi) };
        if (GetMonitorInfoW(mon, &mi))
        {
            targetRc.left = (std::max)(targetRc.left, mi.rcWork.left);
            targetRc.top = (std::max)(targetRc.top, mi.rcWork.top);
            targetRc.right = (std::min)(targetRc.right, mi.rcWork.right);
            targetRc.bottom = (std::min)(targetRc.bottom, mi.rcWork.bottom);
        }

        const PixelRect targetPx{ targetRc.left, targetRc.top, targetRc.right, targetRc.bottom };
        if (targetPx.IsEmpty())
            return false;

        const bool targetIsTopmost = (GetWindowLongPtrW(target, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        HWND targetRootOwner = GetAncestor(target, GA_ROOTOWNER);
        std::vector<PixelRect> higherRects;

        for (HWND w = GetWindow(target, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV))
        {
            if (!IsWindowVisible(w) || IsIconic(w))
                continue;

            const LONG_PTR exStyle = GetWindowLongPtrW(w, GWL_EXSTYLE);
            if ((exStyle & WS_EX_TOOLWINDOW) != 0)
                continue;
            if (!targetIsTopmost && (exStyle & WS_EX_TOPMOST) != 0)
                continue;

            DWORD cloaked = 0;
            if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0)
                continue;

            if (targetRootOwner && GetAncestor(w, GA_ROOTOWNER) == targetRootOwner)
                continue;

            wchar_t cls[128]{};
            GetClassNameW(w, cls, _countof(cls));
            if (IsIgnoredShellClass(cls))
                continue;

            RECT rc{};
            if (FAILED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc))))
            {
                if (!GetWindowRect(w, &rc))
                    continue;
            }
            if (mi.cbSize == sizeof(mi))
            {
                rc.left = (std::max)(rc.left, mi.rcWork.left);
                rc.top = (std::max)(rc.top, mi.rcWork.top);
                rc.right = (std::min)(rc.right, mi.rcWork.right);
                rc.bottom = (std::min)(rc.bottom, mi.rcWork.bottom);
            }
            const PixelRect px{ rc.left, rc.top, rc.right, rc.bottom };
            if (!px.IsEmpty())
                higherRects.push_back(px);
        }

        return IsWindowUnobstructedOnTopLayer(targetPx, higherRects);
    }

    void WindowTracker::ArmLaunchForegroundPromotion(DWORD durationMs) noexcept
    {
        m_pendingLaunchExpireTick = GetTickCount64() + static_cast<ULONGLONG>(durationMs);
        SyncLiveWindowHooks();
        if (m_eventWindow)
            SetTimer(m_eventWindow, kLaunchPromoteTimerId, durationMs + 50u, nullptr);
    }

    void WindowTracker::ActivateWindow(HWND target, bool centerOnActiveMonitor, bool pointerFollow)
    {
        if (m_pendingLaunchExpireTick > 0)
        {
            m_pendingLaunchExpireTick = 0;
            if (m_eventWindow)
                KillTimer(m_eventWindow, kLaunchPromoteTimerId);
            SyncLiveWindowHooks();
        }
        CancelPointerGlide();
        if (!target || !IsWindow(target))
            return;

        const bool wasIconic = IsIconic(target) != FALSE;
        DWORD tgtPid = 0;
        GetWindowThreadProcessId(target, &tgtPid);
        AllowSetForegroundWindow(tgtPid ? tgtPid : ASFW_ANY);

        if (wasIconic)
            ShowWindowAsync(target, SW_RESTORE);

        if (centerOnActiveMonitor)
            CenterWindowOnCursorMonitor(target);

        // SetForegroundWindow is asynchronous across processes: do NOT test GetForegroundWindow()
        // immediately or attach to tgtTid with synchronous SetWindowPos (which stalls 15-45ms on Chrome/Steam).
        bool activated = (SetForegroundWindow(target) != FALSE);
        if (!activated)
        {
            // Harmless VK_NONAME (0xE8) input unlocks Windows' ForegroundLockTimeout cleanly in ~0.5ms
            // without attaching thread input queues or touching Alt/menu-bar state.
            INPUT unlockTap[2]{};
            unlockTap[0].type = INPUT_KEYBOARD;
            unlockTap[0].ki.wVk = kForegroundUnlockVk;
            unlockTap[0].ki.dwExtraInfo = kWinRingsInjectedExtra;
            unlockTap[1].type = INPUT_KEYBOARD;
            unlockTap[1].ki.wVk = kForegroundUnlockVk;
            unlockTap[1].ki.dwFlags = KEYEVENTF_KEYUP;
            unlockTap[1].ki.dwExtraInfo = kWinRingsInjectedExtra;
            SendInput(2, unlockTap, sizeof(INPUT));
            activated = (SetForegroundWindow(target) != FALSE);
        }
        if (!activated)
        {
            // Fallback: attach briefly to outgoing foreground thread only (never target thread, never blocking SetWindowPos).
            HWND fg = GetForegroundWindow();
            const DWORD curTid = GetCurrentThreadId();
            const DWORD fgTid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
            const bool attFg = fgTid && fgTid != curTid && AttachThreadInput(curTid, fgTid, TRUE) != FALSE;
            activated = (SetForegroundWindow(target) != FALSE);
            if (attFg)
                AttachThreadInput(curTid, fgTid, FALSE);
        }
        if (!activated)
            SwitchToThisWindow(target, TRUE);

        SwapActiveHistory(target);

        if (pointerFollow && m_eventWindow)
        {
            DWORD cloaked = 0;
            const bool isCloaked = SUCCEEDED(DwmGetWindowAttribute(target, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
            if (!IsWindowVisible(target) || target == GetShellWindow() || isCloaked)
                return;

            POINT start{};
            if (!GetCursorPos(&start))
                return;

            RECT rawRect{};
            if (FAILED(DwmGetWindowAttribute(target, DWMWA_EXTENDED_FRAME_BOUNDS, &rawRect, sizeof(rawRect))))
            {
                if (!GetWindowRect(target, &rawRect))
                    rawRect = {};
            }

            WINDOWPLACEMENT wp{ sizeof(wp) };
            const bool hasWp = GetWindowPlacement(target, &wp) != FALSE;
            const bool restoreMax = hasWp &&
                (wp.showCmd == SW_SHOWMAXIMIZED || (wp.flags & WPF_RESTORETOMAXIMIZED) != 0);

            HMONITOR targetMon = MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);
            MONITORINFO targetMi{ sizeof(targetMi) };
            if (!GetMonitorInfoW(targetMon, &targetMi))
                return;

            HMONITOR primaryMon = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
            MONITORINFO primaryMi{ sizeof(primaryMi) };
            if (!GetMonitorInfoW(primaryMon, &primaryMi))
                primaryMi = targetMi;

            auto toRectD = [](const RECT& r) noexcept -> RectD {
                return RectD{
                    static_cast<double>(r.left),
                    static_cast<double>(r.top),
                    static_cast<double>(r.right - r.left),
                    static_cast<double>(r.bottom - r.top)
                };
            };

            const RectD virtDesktop{
                static_cast<double>(GetSystemMetrics(SM_XVIRTUALSCREEN)),
                static_cast<double>(GetSystemMetrics(SM_YVIRTUALSCREEN)),
                static_cast<double>(GetSystemMetrics(SM_CXVIRTUALSCREEN)),
                static_cast<double>(GetSystemMetrics(SM_CYVIRTUALSCREEN))
            };
            const RectD targetWork = toRectD(targetMi.rcWork);
            const RectD normalWs = hasWp ? toRectD(wp.rcNormalPosition) : RectD{};
            const RectD resolved = ResolveRestoredWindowRect(
                wasIconic,
                toRectD(rawRect),
                hasWp,
                normalWs,
                restoreMax,
                toRectD(primaryMi.rcMonitor),
                toRectD(primaryMi.rcWork),
                targetWork);

            const PointerGlidePlan plan = ComputeSafePointerGlideTarget(
                PointD{ static_cast<double>(start.x), static_cast<double>(start.y) },
                resolved,
                targetWork,
                virtDesktop);

            if (plan.shouldGlide)
            {
                m_gliding = true;
                m_glidingAtomic.store(true, std::memory_order_release);
                m_glideTargetHwnd = target;
                m_glideStart = start;
                m_glideLastExpected = start;
                m_glideNextExpected = start;
                m_glideTarget = {
                    static_cast<LONG>(std::llround(plan.target.x)),
                    static_cast<LONG>(std::llround(plan.target.y))
                };
                m_glideStep = 0;
                SetTimer(m_eventWindow, kGlideTimerId, kGlideStepMs, nullptr);
            }
        }
    }

    void WindowTracker::CancelPointerGlide() noexcept
    {
        if (m_gliding && m_eventWindow)
            KillTimer(m_eventWindow, kGlideTimerId);
        m_gliding = false;
        m_glidingAtomic.store(false, std::memory_order_release);
        m_glideTargetHwnd = nullptr;
        m_glideStep = 0;
    }

    void WindowTracker::OnUserMouseMove(POINT screenPt) noexcept
    {
        if (!m_gliding)
            return;
        if (IsUserPointerOverride(
            PointD{ static_cast<double>(screenPt.x), static_cast<double>(screenPt.y) },
            PointD{ static_cast<double>(m_glideLastExpected.x), static_cast<double>(m_glideLastExpected.y) },
            PointD{ static_cast<double>(m_glideNextExpected.x), static_cast<double>(m_glideNextExpected.y) },
            10.0))
        {
            CancelPointerGlide();
        }
    }

    void WindowTracker::OnGlideTimerTick() noexcept
    {
        if (!m_gliding || !m_glideTargetHwnd || !IsWindow(m_glideTargetHwnd))
        {
            CancelPointerGlide();
            return;
        }

        POINT cur{};
        if (!GetCursorPos(&cur))
        {
            CancelPointerGlide();
            return;
        }
        if (IsUserPointerOverride(
            PointD{ static_cast<double>(cur.x), static_cast<double>(cur.y) },
            PointD{ static_cast<double>(m_glideLastExpected.x), static_cast<double>(m_glideLastExpected.y) },
            PointD{ static_cast<double>(m_glideNextExpected.x), static_cast<double>(m_glideNextExpected.y) },
            10.0))
        {
            CancelPointerGlide();
            return;
        }

        ++m_glideStep;
        const double t = EaseOutCubic(static_cast<double>(m_glideStep) / static_cast<double>(kGlideTotalSteps));
        const int nextX = static_cast<int>(std::llround(m_glideStart.x + (m_glideTarget.x - m_glideStart.x) * t));
        const int nextY = static_cast<int>(std::llround(m_glideStart.y + (m_glideTarget.y - m_glideStart.y) * t));
        m_glideNextExpected = { nextX, nextY };
        SetCursorPos(nextX, nextY);
        m_glideLastExpected = { nextX, nextY };

        if (m_glideStep >= kGlideTotalSteps)
            CancelPointerGlide();
    }

    void WindowTracker::MinimizeWindow(HWND hwnd) noexcept
    {
        if (hwnd && IsWindow(hwnd))
            ShowWindow(hwnd, SW_MINIMIZE);
    }

    void WindowTracker::CloseWindow(HWND hwnd) noexcept
    {
        if (hwnd && IsWindow(hwnd))
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }

    void WindowTracker::EndTaskForWindows(const std::vector<WindowEntry>& windows) noexcept
    {
        if (windows.empty())
            return;

        const DWORD selfPid = GetCurrentProcessId();
        DWORD selfSession = 0;
        ProcessIdToSessionId(selfPid, &selfSession);

        auto isProtectedExe = [](const std::wstring& exePath) -> bool {
            if (exePath.empty())
                return false;
            const std::wstring fn = FileNameOf(exePath);
            return _wcsicmp(fn.c_str(), L"explorer.exe") == 0 ||
                _wcsicmp(fn.c_str(), L"csrss.exe") == 0 ||
                _wcsicmp(fn.c_str(), L"dwm.exe") == 0 ||
                _wcsicmp(fn.c_str(), L"winlogon.exe") == 0 ||
                _wcsicmp(fn.c_str(), L"services.exe") == 0 ||
                _wcsicmp(fn.c_str(), L"lsass.exe") == 0 ||
                _wcsicmp(fn.c_str(), L"svchost.exe") == 0 ||
                _wcsicmp(fn.c_str(), L"smss.exe") == 0;
        };

        std::vector<DWORD> targetPids;
        std::vector<std::wstring> targetExePaths;
        for (const auto& w : windows)
        {
            if (w.hwnd && IsWindow(w.hwnd))
                PostMessageW(w.hwnd, WM_CLOSE, 0, 0);

            DWORD pid = w.pid;
            if (!pid && w.hwnd && IsWindow(w.hwnd))
                GetWindowThreadProcessId(w.hwnd, &pid);
            if (pid <= 4 || pid == selfPid)
                continue;

            std::wstring exe = TryGetProcessImagePath(pid);
            if (!exe.empty() && _wcsicmp(FileNameOf(exe).c_str(), L"ApplicationFrameHost.exe") == 0 && w.hwnd)
            {
                UwpChildQuery q{ pid, 0 };
                EnumChildWindows(w.hwnd, FindUwpChildProc, reinterpret_cast<LPARAM>(&q));
                if (q.realPid > 4 && q.realPid != selfPid)
                {
                    pid = q.realPid;
                    exe = TryGetProcessImagePath(pid);
                }
            }
            if (pid <= 4 || pid == selfPid || isProtectedExe(exe))
                continue;

            if (std::find(targetPids.begin(), targetPids.end(), pid) == targetPids.end())
                targetPids.push_back(pid);
            if (!exe.empty())
            {
                const std::wstring low = ToLowerCopy(exe);
                if (std::find(targetExePaths.begin(), targetExePaths.end(), low) == targetExePaths.end())
                    targetExePaths.push_back(low);
            }
        }

        if (targetPids.empty())
            return;

        // Give the app 100 ms to clean up on WM_CLOSE, then end the process & sibling workers
        if (HANDLE hPrimary = OpenProcess(SYNCHRONIZE, FALSE, targetPids.front()))
        {
            WaitForSingleObject(hPrimary, 100);
            CloseHandle(hPrimary);
        }

        // Also include any same-session processes sharing the exact executable path
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE)
        {
            PROCESSENTRY32W pe{ sizeof(pe) };
            for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe))
            {
                if (pe.th32ProcessID <= 4 || pe.th32ProcessID == selfPid)
                    continue;
                DWORD sess = 0;
                if (!ProcessIdToSessionId(pe.th32ProcessID, &sess) || sess != selfSession)
                    continue;
                const std::wstring exe = TryGetProcessImagePath(pe.th32ProcessID);
                if (exe.empty() || isProtectedExe(exe))
                    continue;
                const std::wstring low = ToLowerCopy(exe);
                if (std::find(targetExePaths.begin(), targetExePaths.end(), low) != targetExePaths.end() &&
                    std::find(targetPids.begin(), targetPids.end(), pe.th32ProcessID) == targetPids.end())
                {
                    targetPids.push_back(pe.th32ProcessID);
                }
            }
            CloseHandle(snap);
        }

        for (DWORD pid : targetPids)
        {
            if (HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, pid))
            {
                TerminateProcess(hProc, 1);
                CloseHandle(hProc);
            }
        }
    }
} // namespace winrings
