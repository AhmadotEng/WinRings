#include "ShellController.h"

#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../shared/RuntimePerfMath.h"
#include "../shared/WinRingsApi.h"
#include "../shared/WinRingsConfig.h"
#include "../shared/WinRingsDeltaIpc.h"
#include "../shared/WinRingsIdentity.h"
#include "AppIndex.h"
#include "InputEngine.h"
#include "RingOverlay.h"
#include "SlotModel.h"
#include "WindowTracker.h"

namespace winrings
{
    void ShellDiagLog(const wchar_t* tag, const wchar_t* fmt, ...) noexcept
    {
        try
        {
            static std::mutex s_logMutex;
            std::lock_guard<std::mutex> lock(s_logMutex);

            wchar_t body[1024]{};
            va_list ap{};
            va_start(ap, fmt);
            _vsnwprintf_s(body, _countof(body), _TRUNCATE, fmt ? fmt : L"", ap);
            va_end(ap);

            SYSTEMTIME st{};
            GetLocalTime(&st);
            wchar_t lineW[1280]{};
            _snwprintf_s(lineW, _countof(lineW), _TRUNCATE,
                L"[%04u-%02u-%02u %02u:%02u:%02u.%03u] [pid=%lu tid=%lu] [%s] %s\r\n",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                GetCurrentProcessId(), GetCurrentThreadId(),
                tag ? tag : L"Shell", body);

            const std::wstring dir = SwitcherConfig::AppDataDirectory();
            if (dir.empty())
                return;
            SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
            const std::wstring logPath = dir + L"\\shell_diag.log";

            DWORD disposition = OPEN_ALWAYS;
            WIN32_FILE_ATTRIBUTE_DATA attr{};
            if (GetFileAttributesExW(logPath.c_str(), GetFileExInfoStandard, &attr))
            {
                const ULONGLONG sz = (static_cast<ULONGLONG>(attr.nFileSizeHigh) << 32) | attr.nFileSizeLow;
                if (sz > 262144ull)
                    disposition = CREATE_ALWAYS;
            }

            HANDLE file = CreateFileW(logPath.c_str(), FILE_APPEND_DATA | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                return;

            LARGE_INTEGER zero{};
            SetFilePointerEx(file, zero, nullptr, FILE_END);
            const std::string utf8 = WideToUtf8(lineW);
            if (!utf8.empty())
            {
                DWORD written = 0;
                WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
            }
            CloseHandle(file);
        }
        catch (...) {}
    }

    namespace
    {
        constexpr UINT_PTR kWatchdogTimerId = 1;
        constexpr UINT_PTR kLiveRefreshTimerId = 2;
        constexpr UINT_PTR kGlideTimerId = 9001;
        constexpr UINT_PTR kLaunchPromoteTimerId = 9002;
        constexpr UINT kWatchdogIntervalMs = 1500;
        constexpr wchar_t kPreviewControlClassW[] = L"WinRings.Preview.Control.v1";
        constexpr wchar_t kHookControlClassW[] = L"WinRings.Hook.Control.v1";

        constexpr UINT kMsgDrainHookActions = WM_APP + 101;
        constexpr UINT kMsgPointerMove = WM_APP + 102;
        constexpr UINT kMsgPrewarm = WM_APP + 103;
        constexpr UINT kMsgUserPointerDelta = WM_APP + 104;
        constexpr UINT kMsgFolderCacheReady = WM_APP + 51;

        constexpr UINT kHookMsgUpdateConfig = WM_APP + 201;
        constexpr UINT kHookMsgSetSuspended = WM_APP + 202;
        constexpr UINT kHookMsgResetTransient = WM_APP + 203;
        constexpr UINT kHookMsgShutdown = WM_APP + 204;

        std::wstring ResolveSiblingPath(HMODULE mod, const wchar_t* fileName)
        {
            std::wstring path(MAX_PATH, L'\0');
            DWORD len = GetModuleFileNameW(mod, path.data(), static_cast<DWORD>(path.size()));
            while (len >= path.size() && path.size() < 32768)
            {
                path.resize(path.size() * 2);
                len = GetModuleFileNameW(mod, path.data(), static_cast<DWORD>(path.size()));
            }
            if (!len)
                return {};
            path.resize(len);
            const size_t slash = path.find_last_of(L"\\/");
            if (slash == std::wstring::npos)
                return {};
            return path.substr(0, slash + 1) + fileName;
        }

        void RequestHostOpenSettings(HMODULE shellMod, HWND hostWindow, const std::wstring& fallbackArgs)
        {
            if (hostWindow && IsWindow(hostWindow))
            {
                DWORD hostPid = 0;
                GetWindowThreadProcessId(hostWindow, &hostPid);
                AllowSetForegroundWindow(hostPid ? hostPid : ASFW_ANY);
                if (const UINT ctrlMsg = RegisterWindowMessageW(WINRINGS_HOST_CONTROL_MESSAGE_W))
                {
                    if (PostMessageW(hostWindow, ctrlMsg, WINRINGS_HOST_CTRL_OPEN_UI, 0))
                        return;
                }
            }
            const std::wstring exe = ResolveSiblingPath(shellMod, WINRINGS_HOST_FILENAME_W);
            if (exe.empty())
                return;
            std::wstring cmdLine = L"\"" + exe + L"\"";
            if (!fallbackArgs.empty())
            {
                cmdLine.push_back(L' ');
                cmdLine += fallbackArgs;
            }
            STARTUPINFOW si{ sizeof(si) };
            PROCESS_INFORMATION pi{};
            std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
            mutableCmd.push_back(L'\0');
            AllowSetForegroundWindow(ASFW_ANY);
            if (CreateProcessW(exe.c_str(), mutableCmd.data(), nullptr, nullptr, FALSE,
                0, nullptr, nullptr, &si, &pi))
            {
                if (pi.dwProcessId)
                    AllowSetForegroundWindow(pi.dwProcessId);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
        }

        POINT GetActiveMonitorCenterPhysical() noexcept
        {
            POINT pt{};
            GetCursorPos(&pt);
            HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{ sizeof(mi) };
            if (GetMonitorInfoW(mon, &mi))
            {
                return POINT{
                    (mi.rcWork.left + mi.rcWork.right) / 2,
                    (mi.rcWork.top + mi.rcWork.bottom) / 2
                };
            }
            return pt;
        }

        enum class HookActionKind : uint8_t
        {
            TriggerPressed,
            TriggerReleased,
            DoubleTapLastApp,
            MouseWheel,
            CancelRequested,
            ToggleRequested,
            CommitRequested,
            ArrowStep,
            FilterChar,
            FilterBackspace
        };

        struct HookAction
        {
            HookActionKind kind = HookActionKind::CancelRequested;
            int32_t x = 0;
            int32_t y = 0;
            int32_t delta = 0;
            bool flag = false; // shiftHeld for press/toggle, isTap for release
            wchar_t ch = 0;
            std::wstring profileId;
        };

        class ControllerRuntime
        {
        public:
            ControllerRuntime(HMODULE shellModule, bool previewMode, HWND explicitHostWindow = nullptr)
                : m_shellModule(shellModule)
                , m_previewMode(previewMode)
                , m_initialHostWindow(explicitHostWindow)
            {
            }

            ~ControllerRuntime() = default;

            int Run()
            {
                // Elevate dedicated input-hook & frame-0 render thread so background CPU load never adds latency.
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

                if (HMODULE user32 = GetModuleHandleW(L"user32.dll"))
                {
                    using SetThreadDpiCtxFn = DPI_AWARENESS_CONTEXT (WINAPI*)(DPI_AWARENESS_CONTEXT);
                    if (auto fn = reinterpret_cast<SetThreadDpiCtxFn>(
                        GetProcAddress(user32, "SetThreadDpiAwarenessContext")))
                    {
                        fn(reinterpret_cast<DPI_AWARENESS_CONTEXT>(-4)); // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
                    }
                }
                const HRESULT hrOle = OleInitialize(nullptr);

                m_statusMessage = RegisterWindowMessageW(WINRINGS_SHELL_STATUS_MESSAGE_W);
                m_commandMessage = RegisterWindowMessageW(WINRINGS_SHELL_COMMAND_MESSAGE_W);

                const wchar_t* clsName = m_previewMode ? kPreviewControlClassW : WINRINGS_SHELL_CONTROL_CLASS_W;
                WNDCLASSEXW wc{ sizeof(wc) };
                wc.lpfnWndProc = ControlWndProc;
                wc.hInstance = m_shellModule;
                wc.lpszClassName = clsName;
                RegisterClassExW(&wc);

                m_controlHwnd = CreateWindowExW(
                    0, clsName, L"", 0,
                    0, 0, 0, 0,
                    HWND_MESSAGE, nullptr, m_shellModule, this);
                if (!m_controlHwnd)
                {
                    if (SUCCEEDED(hrOle)) OleUninitialize();
                    return 1;
                }
                ChangeWindowMessageFilterEx(m_controlHwnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
                ChangeWindowMessageFilterEx(m_controlHwnd, m_commandMessage, MSGFLT_ALLOW, nullptr);

                if (m_previewMode)
                {
                    Arm(true);
                    const POINT center = GetActiveMonitorCenterPhysical();
                    OpenRingAt(center.x, center.y, true);
                }
                else
                {
                    AcquireHostHandshake(m_initialHostWindow);
                    SetTimer(m_controlHwnd, kWatchdogTimerId, kWatchdogIntervalMs, nullptr);
                    Arm(false);
                    PostMessageW(m_controlHwnd, kMsgPrewarm, 0, 0);
                }

                MSG msg{};
                while (GetMessageW(&msg, nullptr, 0, 0) > 0)
                {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }

                const bool notifyOnExit = m_notifyDisarmedOnQuit;
                Disarm(false);
                if (m_controlHwnd && IsWindow(m_controlHwnd))
                {
                    // Free any unconsumed in-process async delta payloads before destroying m_controlHwnd.
                    MSG stale{};
                    while (PeekMessageW(&stale, m_controlHwnd, WINRINGS_MSG_DELTA_ASYNC, WINRINGS_MSG_DELTA_ASYNC, PM_REMOVE))
                    {
                        if (stale.wParam == WINRINGS_COPYDATA_DELTA_V1 && stale.lParam != 0)
                            HeapFree(GetProcessHeap(), 0, reinterpret_cast<void*>(stale.lParam));
                    }
                    DestroyWindow(m_controlHwnd);
                    m_controlHwnd = nullptr;
                }
                if (notifyOnExit && !m_previewMode)
                    PostStatusToHost(WINRINGS_DLL_STATUS_DISARMED);
                if (SUCCEEDED(hrOle))
                    OleUninitialize();
                return 0;
            }

        private:
            static LRESULT CALLBACK ControlWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept
            {
                auto* self = reinterpret_cast<ControllerRuntime*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
                if (msg == WM_NCCREATE)
                {
                    self = static_cast<ControllerRuntime*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
                    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
                    self->m_controlHwnd = hwnd;
                }
                if (self)
                {
                    try { return self->HandleControlMessage(hwnd, msg, wp, lp); }
                    catch (...) {}
                }
                return DefWindowProcW(hwnd, msg, wp, lp);
            }

            void EnqueueHookAction(HookAction action)
            {
                bool needPost = false;
                {
                    std::lock_guard<std::mutex> lock(m_hookActionMutex);
                    needPost = m_hookActions.empty();
                    m_hookActions.push_back(std::move(action));
                }
                if (needPost && m_controlHwnd)
                    PostMessageW(m_controlHwnd, kMsgDrainHookActions, 0, 0);
            }

            void EnqueueCoalescedPointerMove(int32_t x, int32_t y) noexcept
            {
                m_latestPointerPacked.store(PackPointerCoords(x, y), std::memory_order_release);
                if (!m_pointerMoveQueued.exchange(true, std::memory_order_acq_rel) && m_controlHwnd)
                    PostMessageW(m_controlHwnd, kMsgPointerMove, 0, 0);
            }

            void EnqueueUserPointerDelta(int32_t x, int32_t y) noexcept
            {
                m_latestGlidePointerPacked.store(PackPointerCoords(x, y), std::memory_order_release);
                if (!m_glidePointerQueued.exchange(true, std::memory_order_acq_rel) && m_controlHwnd)
                    PostMessageW(m_controlHwnd, kMsgUserPointerDelta, 0, 0);
            }

            void FlushPendingPointerMove()
            {
                if (!m_pointerMoveQueued.exchange(false, std::memory_order_acq_rel))
                    return;
                if (!m_armed || !m_overlay.IsOpen())
                    return;
                int32_t px = 0, py = 0;
                UnpackPointerCoords(m_latestPointerPacked.load(std::memory_order_acquire), px, py);
                m_overlay.UpdatePointer(px, py);
            }

            void FlushPendingUserPointerDelta()
            {
                if (!m_glidePointerQueued.exchange(false, std::memory_order_acq_rel))
                    return;
                if (!m_armed || !m_tracker.IsPointerGlideActive())
                    return;
                int32_t px = 0, py = 0;
                UnpackPointerCoords(m_latestGlidePointerPacked.load(std::memory_order_acquire), px, py);
                m_tracker.OnUserMouseMove(POINT{ px, py });
            }

            void ClearHookActionQueue()
            {
                std::lock_guard<std::mutex> lock(m_hookActionMutex);
                m_hookActions.clear();
            }

            void DrainHookActions()
            {
                for (;;)
                {
                    HookAction act;
                    {
                        std::lock_guard<std::mutex> lock(m_hookActionMutex);
                        if (m_hookActions.empty())
                            break;
                        act = std::move(m_hookActions.front());
                        m_hookActions.pop_front();
                    }
                    if (!m_armed)
                        continue;

                    switch (act.kind)
                    {
                    case HookActionKind::TriggerPressed:
                    {
                        POINT openPt{ act.x, act.y };
                        if (act.flag && m_config.shiftCenterOnActiveMonitor)
                            openPt = GetActiveMonitorCenterPhysical();
                        OpenRingAt(openPt.x, openPt.y, false, act.profileId);
                        break;
                    }
                    case HookActionKind::TriggerReleased:
                    {
                        m_pointerMoveQueued.store(false, std::memory_order_release);
                        if (!m_overlay.IsOpen())
                            break;
                        if (act.flag)
                        {
                            m_overlay.LockOpen();
                        }
                        else
                        {
                            m_overlay.UpdatePointer(act.x, act.y);
                            m_overlay.CommitSelectionAndClose();
                        }
                        break;
                    }
                    case HookActionKind::DoubleTapLastApp:
                    {
                        m_pointerMoveQueued.store(false, std::memory_order_release);
                        if (m_overlay.IsOpen())
                            m_overlay.Dismiss();
                        HWND prev = m_tracker.ResolvePreviousSwitchTarget(m_overlay.Hwnd());
                        if (prev && IsWindow(prev))
                        {
                            m_tracker.ActivateWindow(prev,
                                act.flag && m_config.shiftCenterOnActiveMonitor,
                                m_config.pointerFollow);
                        }
                        break;
                    }
                    case HookActionKind::MouseWheel:
                    {
                        FlushPendingPointerMove();
                        if (m_overlay.IsOpen())
                            m_overlay.HandleScrollWheel(act.delta);
                        break;
                    }
                    case HookActionKind::CancelRequested:
                    {
                        m_pointerMoveQueued.store(false, std::memory_order_release);
                        if (m_overlay.IsOpen())
                            m_overlay.HandleEscapeKey();
                        break;
                    }
                    case HookActionKind::ToggleRequested:
                    {
                        ToggleStickyRing(act.profileId);
                        break;
                    }
                    case HookActionKind::CommitRequested:
                    {
                        FlushPendingPointerMove();
                        if (m_overlay.IsOpen())
                            m_overlay.CommitSelectionAndClose();
                        break;
                    }
                    case HookActionKind::ArrowStep:
                    {
                        if (m_overlay.IsOpen())
                            m_overlay.HandleScrollWheel(act.delta);
                        break;
                    }
                    case HookActionKind::FilterChar:
                    {
                        if (m_overlay.IsOpen())
                            m_overlay.AppendFilterChar(act.ch);
                        break;
                    }
                    case HookActionKind::FilterBackspace:
                    {
                        if (m_overlay.IsOpen())
                            m_overlay.BackspaceFilter();
                        break;
                    }
                    }
                }
            }

            void PrewarmRuntime()
            {
                if (!m_armed || m_overlay.IsOpen())
                    return;
                SlotModel::PrefetchPinnedFoldersAsync(m_config, m_overlay.Hwnd(), kMsgFolderCacheReady);
                auto warmSlots = SlotModel::BuildRingSlots(
                    m_overlay.Hwnd(), m_config, m_tracker, m_tracker.WicFactory(), &m_appIndex, L"default");
                m_overlay.PrewarmSlots(warmSlots);
            }

            void ScheduleLiveSlotRefresh(UINT delayMs = kLiveSlotRefreshDebounceMs) noexcept
            {
                if (!m_armed || !m_controlHwnd || !m_overlay.IsOpen())
                    return;
                if (m_liveRefreshPending)
                    return;
                m_liveRefreshPending = true;
                SetTimer(m_controlHwnd, kLiveRefreshTimerId, delayMs, nullptr);
            }

            void PerformLiveSlotRefresh()
            {
                m_liveRefreshPending = false;
                if (!m_armed || !m_overlay.IsOpen())
                    return;
                if (!m_overlay.CanRunLiveSlotRefresh())
                {
                    // Defer cleanly until active drag/reorder/orbital menu completes.
                    ScheduleLiveSlotRefresh(250u);
                    return;
                }
                auto slots = SlotModel::BuildRingSlots(
                    m_overlay.Hwnd(), m_config, m_tracker, m_tracker.WicFactory(), &m_appIndex, m_activeProfileId);
                m_overlay.SyncLiveSlots(std::move(slots));
            }

            LRESULT HandleControlMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
            {
                if (msg == kMsgDrainHookActions)
                {
                    DrainHookActions();
                    return 0;
                }
                if (msg == kMsgPointerMove)
                {
                    FlushPendingPointerMove();
                    return 0;
                }
                if (msg == kMsgUserPointerDelta)
                {
                    FlushPendingUserPointerDelta();
                    return 0;
                }
                if (msg == kMsgPrewarm)
                {
                    PrewarmRuntime();
                    return 0;
                }

                if (msg == WINRINGS_MSG_DELTA_ASYNC)
                {
                    if (wp == WINRINGS_COPYDATA_DELTA_V1 && lp != 0)
                    {
                        std::vector<WinRingsDeltaPacket> batch;
                        batch.reserve(8);
                        auto consume = [&](LPARAM rawPtr) {
                            auto* p = reinterpret_cast<WinRingsDeltaPacket*>(rawPtr);
                            const WinRingsDeltaPacket pkt = *p;
                            HeapFree(GetProcessHeap(), 0, p);
                            CoalesceDeltaPacket(batch, pkt);
                        };
                        consume(lp);

                        // Drain & coalesce any rapid queued updates (sliders, rapid tab switches, pause toggles).
                        MSG nextMsg{};
                        while (PeekMessageW(&nextMsg, hwnd, WINRINGS_MSG_DELTA_ASYNC, WINRINGS_MSG_DELTA_ASYNC, PM_REMOVE))
                        {
                            if (nextMsg.wParam == WINRINGS_COPYDATA_DELTA_V1 && nextMsg.lParam != 0)
                                consume(nextMsg.lParam);
                        }

                        for (const auto& pkt : batch)
                            HandleDeltaPacket(pkt);
                    }
                    return 0;
                }

                if (msg == WM_COPYDATA)
                {
                    const auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lp);
                    if (cds && cds->dwData == WINRINGS_COPYDATA_DELTA_V1 &&
                        cds->cbData == sizeof(WinRingsDeltaPacket) && cds->lpData)
                    {
                        return HandleDeltaPacket(*static_cast<const WinRingsDeltaPacket*>(cds->lpData)) ? TRUE : FALSE;
                    }
                    return FALSE;
                }

                if (msg == m_commandMessage)
                {
                    const UINT32 cmd = static_cast<UINT32>(wp);
                    if (m_previewMode && cmd != WINRINGS_CMD_RELOAD_CONFIG &&
                        cmd != WINRINGS_CMD_TOGGLE_RING && cmd != WINRINGS_CMD_QUERY_SHELL_STATE)
                        return FALSE;

                    switch (cmd)
                    {
                    case WINRINGS_CMD_TOGGLE_RING:
                        if (m_armed && !m_userPaused)
                            ToggleStickyRing();
                        return TRUE;

                    case WINRINGS_CMD_EXIT:
                        m_notifyDisarmedOnQuit = true;
                        PostQuitMessage(0);
                        return TRUE;

                    case WINRINGS_CMD_SUSPEND_INPUT:
                        PushHookSuspended(true);
                        ClearHookActionQueue();
                        m_pointerMoveQueued.store(false, std::memory_order_release);
                        m_glidePointerQueued.store(false, std::memory_order_release);
                        if (m_overlay.IsOpen())
                            m_overlay.Dismiss();
                        return TRUE;

                    case WINRINGS_CMD_REFRESH_INPUT:
                        PushHookSuspended(m_userPaused);
                        if (!m_userPaused)
                            PushHookResetTransient();
                        return TRUE;

                    case WINRINGS_CMD_RELOAD_CONFIG:
                        ReloadConfiguration();
                        return TRUE;

                    case WINRINGS_CMD_QUERY_SHELL_STATE:
                    {
                        UINT32 bits = m_armed ? WINRINGS_STATE_RING_READY : 0u;
                        if (m_userPaused)
                            bits |= WINRINGS_STATE_RING_PAUSED;
                        return static_cast<LRESULT>(bits);
                    }

                    default:
                        return FALSE;
                    }
                }

                if (msg == WM_SETTINGCHANGE || msg == WM_DWMCOLORIZATIONCOLORCHANGED)
                {
                    m_overlay.InvalidateSystemThemeCache();
                    return 0;
                }

                if (msg == WM_TIMER)
                {
                    if (wp == kLiveRefreshTimerId)
                    {
                        KillTimer(hwnd, kLiveRefreshTimerId);
                        PerformLiveSlotRefresh();
                        return 0;
                    }
                    if (wp == kGlideTimerId)
                    {
                        if (m_armed)
                            m_tracker.OnGlideTimerTick();
                        return 0;
                    }
                    if (wp == kLaunchPromoteTimerId)
                    {
                        KillTimer(hwnd, kLaunchPromoteTimerId);
                        if (m_armed)
                            m_tracker.OnLaunchPromoteTimerTick();
                        return 0;
                    }
                    if (wp == kWatchdogTimerId && !m_previewMode)
                    {
                        CheckHostWatchdog();
                        return 0;
                    }
                }
                return DefWindowProcW(hwnd, msg, wp, lp);
            }

            void AcquireHostHandshake(HWND explicitHostWindow = nullptr)
            {
                m_hostWindow = explicitHostWindow;
                if (!m_hostWindow)
                    m_hostWindow = FindWindowW(WINRINGS_HOST_WINDOW_CLASS_W, WINRINGS_HOST_WINDOW_TITLE_W);
            }

            void PostStatusToHost(WinRingsDllStatus status) noexcept
            {
                if (m_previewMode || !m_hostWindow || !IsWindow(m_hostWindow) || !m_statusMessage)
                    return;
                const UINT64 packed = (static_cast<UINT64>(GetCurrentProcessId()) << 32) | static_cast<UINT64>(status);
                PostMessageW(m_hostWindow, m_statusMessage, static_cast<WPARAM>(packed), 0);
            }

            void CheckHostWatchdog()
            {
                if (!m_armed)
                    return;
                if (!m_hostWindow || !IsWindow(m_hostWindow))
                    PostQuitMessage(0);
            }

            struct HookThreadState
            {
                ControllerRuntime* owner = nullptr;
                HANDLE readyEvent = nullptr;
                InputEngine input;
            };

            static LRESULT CALLBACK HookControlWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept
            {
                auto* st = reinterpret_cast<HookThreadState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
                if (msg == WM_NCCREATE)
                {
                    st = static_cast<HookThreadState*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
                    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
                }
                if (st && st->owner)
                {
                    try
                    {
                        if (msg == kHookMsgUpdateConfig)
                        {
                            SwitcherConfig cfgCopy;
                            {
                                std::lock_guard<std::mutex> lock(st->owner->m_hookConfigMutex);
                                cfgCopy = st->owner->m_hookPendingConfig;
                            }
                            st->input.UpdateConfig(cfgCopy);
                            return 0;
                        }
                        if (msg == kHookMsgSetSuspended)
                        {
                            st->input.SetSuspended(wp != 0);
                            return 0;
                        }
                        if (msg == kHookMsgResetTransient)
                        {
                            st->input.ResetTransientState();
                            return 0;
                        }
                        if (msg == kHookMsgShutdown)
                        {
                            PostQuitMessage(0);
                            return 0;
                        }
                    }
                    catch (...) {}
                }
                return DefWindowProcW(hwnd, msg, wp, lp);
            }

            static DWORD WINAPI InputHookThreadProc(void* param)
            {
                auto* owner = static_cast<ControllerRuntime*>(param);
                // Run WH_MOUSE_LL / WH_KEYBOARD_LL on a dedicated TIME_CRITICAL thread with zero
                // D3D/D2D/DWM/COM/disk work so mouse/keyboard hooks always complete in < 0.05 ms.
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

                HookThreadState state{};
                state.owner = owner;

                WNDCLASSEXW wc{ sizeof(wc) };
                wc.lpfnWndProc = HookControlWndProc;
                wc.hInstance = owner->m_shellModule;
                wc.lpszClassName = kHookControlClassW;
                RegisterClassExW(&wc);

                HWND hookHwnd = CreateWindowExW(
                    0, kHookControlClassW, L"", 0,
                    0, 0, 0, 0,
                    HWND_MESSAGE, nullptr, owner->m_shellModule, &state);
                owner->m_hookControlHwnd.store(hookHwnd, std::memory_order_release);

                SwitcherConfig initialCfg;
                {
                    std::lock_guard<std::mutex> lock(owner->m_hookConfigMutex);
                    initialCfg = owner->m_hookPendingConfig;
                }

                InputEngine::Callbacks inputCb{};
                inputCb.isRingOpen = [owner]() { return owner->m_overlay.IsOpenFast(); };
                inputCb.isRingLockedOpen = [owner]() { return owner->m_overlay.IsLockedOpenFast(); };
                inputCb.isTrayPreviewOpen = [owner]() { return owner->m_overlay.IsTrayPreviewOpenFast(); };
                inputCb.isRingDragActive = [owner]() { return owner->m_overlay.IsDragOrReorderActiveFast(); };
                inputCb.isPointInOverlay = [owner](POINT pt) { return owner->m_overlay.IsPointInActiveBoundsFast(pt); };
                inputCb.getOverlayDpiScale = [owner]() { return owner->m_overlay.DpiScaleFast(); };
                inputCb.getActiveProfileId = [owner]() { return owner->m_overlay.ActiveProfileIdFast(); };

                inputCb.onTriggerPressed = [owner](int x, int y, const std::wstring& profileId) {
                    HookAction a{};
                    a.kind = HookActionKind::TriggerPressed;
                    a.x = x;
                    a.y = y;
                    a.flag = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
                    a.profileId = profileId;
                    owner->EnqueueHookAction(std::move(a));
                };
                inputCb.onTriggerReleased = [owner](int x, int y, bool isTap) {
                    HookAction a{};
                    a.kind = HookActionKind::TriggerReleased;
                    a.x = x;
                    a.y = y;
                    a.flag = isTap;
                    owner->EnqueueHookAction(std::move(a));
                };
                inputCb.onDoubleTapLastApp = [owner]() {
                    HookAction a{};
                    a.kind = HookActionKind::DoubleTapLastApp;
                    a.flag = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
                    owner->EnqueueHookAction(std::move(a));
                };
                inputCb.onMouseMoved = [owner](int x, int y) {
                    owner->EnqueueCoalescedPointerMove(x, y);
                };
                inputCb.onMouseWheel = [owner](int delta) {
                    HookAction a{};
                    a.kind = HookActionKind::MouseWheel;
                    a.delta = delta;
                    owner->EnqueueHookAction(std::move(a));
                };
                inputCb.onCancelRequested = [owner]() {
                    HookAction a{};
                    a.kind = HookActionKind::CancelRequested;
                    owner->EnqueueHookAction(std::move(a));
                };
                inputCb.onToggleRequested = [owner](const std::wstring& profileId) {
                    HookAction a{};
                    a.kind = HookActionKind::ToggleRequested;
                    a.profileId = profileId;
                    owner->EnqueueHookAction(std::move(a));
                };
                inputCb.onCommitRequested = [owner]() {
                    HookAction a{};
                    a.kind = HookActionKind::CommitRequested;
                    owner->EnqueueHookAction(std::move(a));
                };
                inputCb.onArrowStep = [owner](int delta) {
                    HookAction a{};
                    a.kind = HookActionKind::ArrowStep;
                    a.delta = delta;
                    owner->EnqueueHookAction(std::move(a));
                };
                inputCb.onFilterChar = [owner](wchar_t ch) {
                    HookAction a{};
                    a.kind = HookActionKind::FilterChar;
                    a.ch = ch;
                    owner->EnqueueHookAction(std::move(a));
                };
                inputCb.onFilterBackspace = [owner]() {
                    HookAction a{};
                    a.kind = HookActionKind::FilterBackspace;
                    owner->EnqueueHookAction(std::move(a));
                };
                inputCb.onUserPointerDelta = [owner](POINT pt) {
                    if (owner->m_tracker.IsPointerGlideActive())
                        owner->EnqueueUserPointerDelta(pt.x, pt.y);
                };

                state.input.Install(initialCfg, std::move(inputCb));
                state.input.SetSuspended(false);

                if (owner->m_hookReadyEvent)
                    SetEvent(owner->m_hookReadyEvent);

                MSG msg{};
                while (GetMessageW(&msg, nullptr, 0, 0) > 0)
                {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }

                state.input.Uninstall();
                owner->m_hookControlHwnd.store(nullptr, std::memory_order_release);
                if (hookHwnd && IsWindow(hookHwnd))
                    DestroyWindow(hookHwnd);
                return 0;
            }

            void StartHookThread()
            {
                StopHookThread();
                {
                    std::lock_guard<std::mutex> lock(m_hookConfigMutex);
                    m_hookPendingConfig = m_config;
                }
                m_hookReadyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                m_hookThread = CreateThread(nullptr, 0, InputHookThreadProc, this, 0, nullptr);
                if (m_hookThread && m_hookReadyEvent)
                    WaitForSingleObject(m_hookReadyEvent, 2000);
                if (m_hookReadyEvent)
                {
                    CloseHandle(m_hookReadyEvent);
                    m_hookReadyEvent = nullptr;
                }
            }

            void StopHookThread()
            {
                HWND hookHwnd = m_hookControlHwnd.load(std::memory_order_acquire);
                if (hookHwnd && IsWindow(hookHwnd))
                    PostMessageW(hookHwnd, kHookMsgShutdown, 0, 0);
                if (m_hookThread)
                {
                    WaitForSingleObject(m_hookThread, 2500);
                    CloseHandle(m_hookThread);
                    m_hookThread = nullptr;
                }
                m_hookControlHwnd.store(nullptr, std::memory_order_release);
            }

            void PushHookConfig(const SwitcherConfig& cfg)
            {
                {
                    std::lock_guard<std::mutex> lock(m_hookConfigMutex);
                    m_hookPendingConfig = cfg;
                }
                HWND hookHwnd = m_hookControlHwnd.load(std::memory_order_acquire);
                if (hookHwnd && IsWindow(hookHwnd))
                    PostMessageW(hookHwnd, kHookMsgUpdateConfig, 0, 0);
            }

            void PushHookSuspended(bool suspended) noexcept
            {
                HWND hookHwnd = m_hookControlHwnd.load(std::memory_order_acquire);
                if (hookHwnd && IsWindow(hookHwnd))
                    PostMessageW(hookHwnd, kHookMsgSetSuspended, suspended ? 1 : 0, 0);
            }

            void PushHookResetTransient() noexcept
            {
                HWND hookHwnd = m_hookControlHwnd.load(std::memory_order_acquire);
                if (hookHwnd && IsWindow(hookHwnd))
                    PostMessageW(hookHwnd, kHookMsgResetTransient, 0, 0);
            }

            void Arm(bool forPreview)
            {
                if (m_armed)
                    return;

                m_config = SwitcherConfig::LoadOrCreate();
                m_tracker.Initialize(m_controlHwnd, [this]() { ScheduleLiveSlotRefresh(); });

                RingOverlay::Callbacks overlayCb{};
                overlayCb.launchTools = [this](const std::wstring& args) {
                    RequestHostOpenSettings(m_shellModule, m_hostWindow, args.empty() ? L"--open" : args);
                };
                overlayCb.saveAndReloadConfig = [this](const SwitcherConfig& updated) {
                    const bool saved = updated.Save();
                    if (!saved)
                        ShellDiagLog(L"ShellCtrl", L"saveAndReloadConfig: SwitcherConfig::Save failed");
                    m_config = updated;
                    ApplyLoadedConfig();
                    if (saved)
                        PostStatusToHost(WINRINGS_DLL_STATUS_CONFIG_CHANGED);
                };
                overlayCb.onExitRequested = [this]() {
                    if (m_previewMode)
                        PostQuitMessage(0);
                    else if (m_hostWindow && IsWindow(m_hostWindow))
                    {
                        if (const UINT hostCtrl = RegisterWindowMessageW(WINRINGS_HOST_CONTROL_MESSAGE_W))
                            PostMessageW(m_hostWindow, hostCtrl, WINRINGS_HOST_CTRL_EXIT, 0);
                    }
                    else if (m_controlHwnd)
                    {
                        PostMessageW(m_controlHwnd, m_commandMessage, WINRINGS_CMD_EXIT, 0);
                    }
                };
                overlayCb.onOverlayClosed = [this]() {
                    PushHookResetTransient();
                    m_tracker.CancelPointerGlide();
                    m_tracker.SetLiveWindowNotifyEnabled(false);
                    if (m_controlHwnd && m_liveRefreshPending)
                        KillTimer(m_controlHwnd, kLiveRefreshTimerId);
                    m_liveRefreshPending = false;
                    m_pointerMoveQueued.store(false, std::memory_order_release);
                    if (m_previewMode)
                        PostQuitMessage(0);
                };

                if (!m_overlay.Initialize(m_shellModule, m_shellModule, &m_tracker, std::move(overlayCb), &m_appIndex))
                {
                    m_tracker.Shutdown();
                    if (!forPreview)
                        PostStatusToHost(WINRINGS_DLL_STATUS_FAILED);
                    return;
                }
                m_appIndex.StartAsyncRefresh();
                m_overlay.SetConfig(m_config);
                SlotModel::PrefetchPinnedFoldersAsync(m_config, m_overlay.Hwnd(), kMsgFolderCacheReady);

                StartHookThread();
                m_armed = true;

                if (!forPreview)
                {
                    ShellDiagLog(L"ShellCtrl", L"Arm: Standalone Radial Switcher ready (tex=%s glass=%d tone=%d)",
                        ToString(m_config.surfaceTexture), m_config.glassLevel, m_config.lightDarkMode);
                    PostStatusToHost(WINRINGS_DLL_STATUS_READY);
                }
            }

            void Disarm(bool notifyHost)
            {
                if (!m_armed)
                {
                    if (notifyHost)
                        PostStatusToHost(WINRINGS_DLL_STATUS_DISARMED);
                    return;
                }

                ShellDiagLog(L"ShellCtrl", L"Disarm(notifyHost=%d)", notifyHost ? 1 : 0);

                m_armed = false;
                if (m_controlHwnd && m_liveRefreshPending)
                    KillTimer(m_controlHwnd, kLiveRefreshTimerId);
                m_liveRefreshPending = false;
                StopHookThread();
                ClearHookActionQueue();
                m_pointerMoveQueued.store(false, std::memory_order_release);
                m_glidePointerQueued.store(false, std::memory_order_release);
                if (m_overlay.IsOpen())
                    m_overlay.Dismiss();
                m_overlay.Shutdown();
                m_appIndex.Shutdown();
                m_tracker.Shutdown();

                if (notifyHost && !m_previewMode)
                    PostStatusToHost(WINRINGS_DLL_STATUS_DISARMED);
            }

            void OpenRingAt(int x, int y, bool lockOpen, const std::wstring& profileId = L"default")
            {
                m_activeProfileId = m_config.ResolveProfile(profileId).id;
                if (!m_overlay.IsOpen())
                    m_tracker.RecordForegroundBeforeOpen(m_overlay.Hwnd());
                // Arm kernel-native WinEvent lifecycle hooks BEFORE enumerating slots so apps
                // finishing startup during or after OpenAt trigger an automatic live refresh.
                m_tracker.SetLiveWindowNotifyEnabled(true);
                m_appIndex.EnsureFreshAsync();
                m_overlay.SetActiveProfileId(m_activeProfileId);
                auto slots = SlotModel::BuildRingSlots(
                    m_overlay.Hwnd(), m_config, m_tracker, m_tracker.WicFactory(), &m_appIndex, m_activeProfileId);
                m_overlay.OpenAt(x, y, std::move(slots), lockOpen);
            }

            void ToggleStickyRing(const std::wstring& profileId = L"default")
            {
                const std::wstring targetProf = m_config.ResolveProfile(profileId).id;
                if (m_overlay.IsOpen())
                {
                    if (_wcsicmp(m_activeProfileId.c_str(), targetProf.c_str()) == 0)
                    {
                        m_overlay.Dismiss();
                        return;
                    }
                    m_activeProfileId = targetProf;
                    m_overlay.SetActiveProfileId(m_activeProfileId);
                    auto slots = SlotModel::BuildRingSlots(
                        m_overlay.Hwnd(), m_config, m_tracker, m_tracker.WicFactory(), &m_appIndex, m_activeProfileId);
                    m_overlay.RefreshSlots(std::move(slots));
                    return;
                }
                POINT pt{};
                GetCursorPos(&pt);
                const bool shiftHeld = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
                if (shiftHeld && m_config.shiftCenterOnActiveMonitor)
                    pt = GetActiveMonitorCenterPhysical();
                OpenRingAt(pt.x, pt.y, true, targetProf);
            }

            void ReloadConfiguration()
            {
                if (!m_armed)
                    return;
                m_config = SwitcherConfig::LoadOrCreate();
                ShellDiagLog(L"ShellCtrl", L"ReloadConfiguration: tex=%s glass=%d tone=%d",
                    ToString(m_config.surfaceTexture), m_config.glassLevel, m_config.lightDarkMode);
                ApplyLoadedConfig();
            }

            void ApplyLoadedConfig()
            {
                m_activeProfileId = m_config.ResolveProfile(m_activeProfileId).id;
                m_overlay.SetActiveProfileId(m_activeProfileId);
                m_overlay.SetConfig(m_config);
                PushHookConfig(m_config);
                SlotModel::PrefetchPinnedFoldersAsync(m_config, m_overlay.Hwnd(), kMsgFolderCacheReady);
                if (m_overlay.IsOpen())
                {
                    auto slots = SlotModel::BuildRingSlots(
                        m_overlay.Hwnd(), m_config, m_tracker, m_tracker.WicFactory(), &m_appIndex, m_activeProfileId);
                    m_overlay.RefreshSlots(std::move(slots));
                }
            }

            bool HandleDeltaPacket(const WinRingsDeltaPacket& pkt)
            {
                if (!m_armed)
                    return false;

                switch (pkt.op)
                {
                case DeltaOp::SetLook:
                    if (!ApplyDeltaToConfig(m_config, pkt))
                        return false;
                    m_overlay.SetConfig(m_config);
                    return true;

                case DeltaOp::SetGestures:
                case DeltaOp::SetTriggers:
                    if (!ApplyDeltaToConfig(m_config, pkt))
                        return false;
                    m_overlay.SetConfig(m_config);
                    PushHookConfig(m_config);
                    return true;

                case DeltaOp::PreviewLiveRing:
                    if (pkt.intParam != 0)
                    {
                        if (m_userPaused)
                        {
                            if (m_overlay.IsOpen() && m_overlay.IsOpenedForTrayPreview())
                                m_overlay.Dismiss();
                            return true;
                        }
                        const std::wstring reqProf = (pkt.previewProfileId[0] != L'\0')
                            ? std::wstring(pkt.previewProfileId)
                            : m_activeProfileId;
                        const std::wstring targetProf = m_config.ResolveProfile(reqProf).id;
                        const bool forTrayPreview = (pkt.intParam == 1);
                        m_overlay.SetOpenedForTrayPreview(forTrayPreview);
                        if (!m_overlay.IsOpen())
                        {
                            const POINT pt = (pkt.anchorScreenX != 0 || pkt.anchorScreenY != 0)
                                ? POINT{ pkt.anchorScreenX, pkt.anchorScreenY }
                                : GetActiveMonitorCenterPhysical();
                            OpenRingAt(pt.x, pt.y, true, targetProf);
                            m_overlay.SetOpenedForTrayPreview(forTrayPreview);
                        }
                        else
                        {
                            if (_wcsicmp(m_activeProfileId.c_str(), targetProf.c_str()) != 0)
                            {
                                m_activeProfileId = targetProf;
                                m_overlay.SetActiveProfileId(m_activeProfileId);
                                auto slots = SlotModel::BuildRingSlots(
                                    m_overlay.Hwnd(), m_config, m_tracker, m_tracker.WicFactory(), &m_appIndex, m_activeProfileId);
                                m_overlay.RefreshSlots(std::move(slots));
                            }
                            if (pkt.anchorScreenX != 0 || pkt.anchorScreenY != 0)
                                m_overlay.RepositionTo(pkt.anchorScreenX, pkt.anchorScreenY);
                        }
                        m_overlay.LockOpen();
                        m_overlay.SetOpenedForTrayPreview(forTrayPreview);
                    }
                    else
                    {
                        if (m_overlay.IsOpen() && m_overlay.IsOpenedForTrayPreview())
                            m_overlay.Dismiss();
                    }
                    return true;

                case DeltaOp::FlushSaveToDisk:
                    return m_config.Save();

                case DeltaOp::ReloadFromDisk:
                    m_config = SwitcherConfig::LoadOrCreate();
                    if (pkt.previewProfileId[0] != L'\0')
                        m_activeProfileId = pkt.previewProfileId;
                    ApplyLoadedConfig();
                    return true;

                case DeltaOp::SetRingPaused:
                    m_userPaused = (pkt.intParam != 0);
                    PushHookSuspended(m_userPaused);
                    if (!m_userPaused)
                        PushHookResetTransient();
                    if (m_userPaused && m_overlay.IsOpen())
                        m_overlay.Dismiss();
                    return true;

                default:
                    return false;
                }
            }

            HMODULE m_shellModule = nullptr;
            bool m_previewMode = false;
            bool m_armed = false;
            bool m_userPaused = false;
            bool m_notifyDisarmedOnQuit = false;
            bool m_liveRefreshPending = false;
            std::wstring m_activeProfileId = L"default";

            HWND m_initialHostWindow = nullptr;

            HWND m_controlHwnd = nullptr;
            HWND m_hostWindow = nullptr;

            UINT m_statusMessage = 0;
            UINT m_commandMessage = 0;

            HANDLE m_hookThread = nullptr;
            HANDLE m_hookReadyEvent = nullptr;
            std::atomic<HWND> m_hookControlHwnd{ nullptr };
            std::mutex m_hookConfigMutex;
            SwitcherConfig m_hookPendingConfig;

            std::mutex m_hookActionMutex;
            std::deque<HookAction> m_hookActions;
            std::atomic<uint64_t> m_latestPointerPacked{ 0 };
            std::atomic<bool> m_pointerMoveQueued{ false };
            std::atomic<uint64_t> m_latestGlidePointerPacked{ 0 };
            std::atomic<bool> m_glidePointerQueued{ false };

            SwitcherConfig m_config;
            AppIndex m_appIndex;
            WindowTracker m_tracker;
            RingOverlay m_overlay;
        };

        struct StandaloneStartArgs
        {
            HMODULE shellModule = nullptr;
            HWND hostWindow = nullptr;
        };

        std::atomic<bool> g_standaloneRunning{ false };

        DWORD WINAPI StandaloneUiThreadProc(void* param)
        {
            std::unique_ptr<StandaloneStartArgs> args(static_cast<StandaloneStartArgs*>(param));
            ControllerRuntime runtime(args->shellModule, false, args->hostWindow);
            const int exitCode = runtime.Run();
            g_standaloneRunning.store(false, std::memory_order_release);
            return static_cast<DWORD>(exitCode);
        }
    } // namespace

    bool ShellController::StartStandalone(HMODULE shellModule, HWND hostWindow)
    {
        if (!shellModule || !hostWindow || !IsWindow(hostWindow))
            return false;

        if (g_standaloneRunning.exchange(true, std::memory_order_acq_rel))
            return false;

        auto* args = new StandaloneStartArgs{ shellModule, hostWindow };
        HANDLE th = CreateThread(nullptr, 0, StandaloneUiThreadProc, args, 0, nullptr);
        if (!th)
        {
            delete args;
            g_standaloneRunning.store(false, std::memory_order_release);
            return false;
        }
        CloseHandle(th);
        return true;
    }

    int ShellController::RunStandalonePreview(HMODULE shellModule)
    {
        ControllerRuntime runtime(shellModule, true);
        return runtime.Run();
    }

    bool ShellController::RequestShutdownFromApi(HWND controlWindow) noexcept
    {
        if (!controlWindow || !IsWindow(controlWindow))
            return false;
        const UINT cmdMsg = RegisterWindowMessageW(WINRINGS_SHELL_COMMAND_MESSAGE_W);
        if (!cmdMsg)
            return false;
        return PostMessageW(controlWindow, cmdMsg, WINRINGS_CMD_EXIT, 0) != FALSE;
    }
} // namespace winrings
