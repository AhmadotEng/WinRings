#include <Windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wtsapi32.h>

#pragma comment(lib, "gdi32.lib")

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#include "../shared/SettingsLayoutMath.h"
#include "../shared/WinRingsApi.h"
#include "../shared/WinRingsConfig.h"
#include "../shared/WinRingsDeltaIpc.h"
#include "SettingsWindow.h"

using namespace winrings;

namespace
{
    constexpr UINT_PTR kStartupTimer = 2;
    constexpr UINT_PTR kStopTimer = 3;
    constexpr DWORD kStartupTimeoutMs = 5000;
    constexpr DWORD kStopTimeoutMs = 3000;

    using WTSRegisterSessionNotificationFn = BOOL (WINAPI*)(HWND, DWORD);
    using WTSUnregisterSessionNotificationFn = BOOL (WINAPI*)(HWND);

    class UniqueHandle
    {
    public:
        UniqueHandle() noexcept = default;
        explicit UniqueHandle(HANDLE value) noexcept : m_value(value) {}
        ~UniqueHandle() { reset(); }
        UniqueHandle(const UniqueHandle&) = delete;
        UniqueHandle& operator=(const UniqueHandle&) = delete;
        UniqueHandle(UniqueHandle&& other) noexcept : m_value(other.release()) {}
        UniqueHandle& operator=(UniqueHandle&& other) noexcept
        {
            if (this != &other)
                reset(other.release());
            return *this;
        }
        HANDLE get() const noexcept { return m_value; }
        explicit operator bool() const noexcept { return m_value && m_value != INVALID_HANDLE_VALUE; }
        HANDLE release() noexcept
        {
            HANDLE v = m_value;
            m_value = nullptr;
            return v;
        }
        void reset(HANDLE value = nullptr) noexcept
        {
            if (m_value && m_value != INVALID_HANDLE_VALUE)
                CloseHandle(m_value);
            m_value = value;
        }

    private:
        HANDLE m_value = nullptr;
    };

    struct HostRuntime
    {
        HINSTANCE instance = nullptr;
        HWND window = nullptr;
        HWND shellControlWindow = nullptr;
        UINT hostControlMessage = 0;
        UINT shellStatusMessage = 0;
        UINT shellCommandMessage = 0;
        UINT taskbarCreatedMessage = 0;
        WinRingsHostStatus status = WINRINGS_HOST_STATUS_STARTING;
        HMODULE shellDll = nullptr;
        const WinRingsApi* api = nullptr;
        bool pendingToggle = false;
        bool exitPending = false;
        bool activationCommitted = false;
        bool initializationPending = false;
        bool sessionInputInteractive = true;
        bool powerInputInteractive = true;
        bool interactiveInput = true;
        ULONGLONG inputGeneration = 0;
        ULONGLONG startInputGeneration = 0;
        ULONGLONG appliedInputGeneration = 0;
        bool inputStateApplied = false;
        bool sessionEnding = false;
        bool userPaused = false;
        HMODULE wtsApi = nullptr;
        WTSRegisterSessionNotificationFn registerSessionNotification = nullptr;
        WTSUnregisterSessionNotificationFn unregisterSessionNotification = nullptr;
        bool sessionNotificationRegistered = false;
        winrings::host::SettingsHostUi ui;
    };

    HostRuntime g_runtime;

    void DebugLog(const wchar_t* text)
    {
        std::wstring line = L"WinRingsHost: ";
        line += text;
        line += L"\r\n";
        OutputDebugStringW(line.c_str());
    }

    void HostDiagLog(const wchar_t* fmt, ...) noexcept
    {
        try
        {
            wchar_t body[512]{};
            va_list ap{};
            va_start(ap, fmt);
            _vsnwprintf_s(body, _countof(body), _TRUNCATE, fmt ? fmt : L"", ap);
            va_end(ap);

            SYSTEMTIME st{};
            GetLocalTime(&st);
            wchar_t lineW[768]{};
            _snwprintf_s(lineW, _countof(lineW), _TRUNCATE,
                L"[%04u-%02u-%02u %02u:%02u:%02u.%03u] [pid=%lu tid=%lu] [Host] %s\r\n",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                GetCurrentProcessId(), GetCurrentThreadId(), body);

            const std::wstring dir = SwitcherConfig::AppDataDirectory();
            if (dir.empty())
                return;
            SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
            const std::wstring logPath = dir + L"\\shell_diag.log";

            HANDLE file = CreateFileW(logPath.c_str(), FILE_APPEND_DATA | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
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

    bool RegisterSessionNotifications()
    {
        g_runtime.wtsApi = LoadLibraryExW(L"wtsapi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!g_runtime.wtsApi)
            return false;
        g_runtime.registerSessionNotification = reinterpret_cast<WTSRegisterSessionNotificationFn>(
            GetProcAddress(g_runtime.wtsApi, "WTSRegisterSessionNotification"));
        g_runtime.unregisterSessionNotification = reinterpret_cast<WTSUnregisterSessionNotificationFn>(
            GetProcAddress(g_runtime.wtsApi, "WTSUnRegisterSessionNotification"));
        if (!g_runtime.registerSessionNotification || !g_runtime.unregisterSessionNotification ||
            !g_runtime.registerSessionNotification(g_runtime.window, NOTIFY_FOR_THIS_SESSION))
        {
            FreeLibrary(g_runtime.wtsApi);
            g_runtime.wtsApi = nullptr;
            g_runtime.registerSessionNotification = nullptr;
            g_runtime.unregisterSessionNotification = nullptr;
            return false;
        }
        g_runtime.sessionNotificationRegistered = true;
        return true;
    }

    void UnregisterSessionNotifications()
    {
        if (g_runtime.sessionNotificationRegistered && g_runtime.unregisterSessionNotification && g_runtime.window)
            g_runtime.unregisterSessionNotification(g_runtime.window);
        g_runtime.sessionNotificationRegistered = false;
        g_runtime.registerSessionNotification = nullptr;
        g_runtime.unregisterSessionNotification = nullptr;
        if (g_runtime.wtsApi)
            FreeLibrary(g_runtime.wtsApi);
        g_runtime.wtsApi = nullptr;
    }

    void WriteParentConsole(const std::wstring& text)
    {
        bool attached = false;
        if (!GetConsoleWindow())
            attached = AttachConsole(ATTACH_PARENT_PROCESS) != FALSE;
        HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
        if (output && output != INVALID_HANDLE_VALUE)
        {
            DWORD written = 0;
            const std::wstring line = text + L"\r\n";
            if (GetFileType(output) == FILE_TYPE_CHAR)
            {
                WriteConsoleW(output, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
            }
            else
            {
                const std::string utf8 = WideToUtf8(line);
                if (!utf8.empty())
                    WriteFile(output, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
            }
        }
        if (attached)
            FreeConsole();
    }

    std::wstring GetModulePath()
    {
        std::vector<wchar_t> buffer(512);
        for (;;)
        {
            const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
            if (!length)
                return {};
            if (length < buffer.size() - 1)
                return std::wstring(buffer.data(), length);
            if (buffer.size() >= 32768)
                return {};
            buffer.resize((std::min<size_t>)(buffer.size() * 2, 32768));
        }
    }

    std::wstring StripExtendedPrefix(std::wstring path)
    {
        if (path.rfind(L"\\\\?\\UNC\\", 0) == 0)
            return L"\\\\" + path.substr(8);
        if (path.rfind(L"\\\\?\\", 0) == 0)
            return path.substr(4);
        return path;
    }

    bool CanonicalizeExistingFile(const std::wstring& path, std::wstring& canonical)
    {
        UniqueHandle file(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file)
            return false;

        const DWORD needed = GetFinalPathNameByHandleW(file.get(), nullptr, 0,
            FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (!needed)
            return false;
        std::vector<wchar_t> buffer(static_cast<size_t>(needed) + 1);
        const DWORD length = GetFinalPathNameByHandleW(file.get(), buffer.data(),
            static_cast<DWORD>(buffer.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (!length || length >= buffer.size())
            return false;
        canonical = StripExtendedPrefix(std::wstring(buffer.data(), length));
        return true;
    }

    std::wstring DirectoryOf(const std::wstring& path)
    {
        const size_t slash = path.find_last_of(L"\\/");
        return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
    }

    bool EqualPath(const std::wstring& left, const std::wstring& right)
    {
        return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
    }

    bool ResolveSiblingBinary(const wchar_t* fileName, std::wstring& outPath)
    {
        std::wstring canonicalHost;
        if (!CanonicalizeExistingFile(GetModulePath(), canonicalHost))
            return false;
        const std::wstring hostDirectory = DirectoryOf(canonicalHost);
        if (hostDirectory.empty())
            return false;

        const std::wstring candidate = hostDirectory + L"\\" + fileName;
        std::wstring canonicalFile;
        if (!CanonicalizeExistingFile(candidate, canonicalFile))
            return false;
        if (!EqualPath(DirectoryOf(canonicalFile), hostDirectory))
            return false;
        const size_t slash = canonicalFile.find_last_of(L"\\/");
        if (slash == std::wstring::npos || _wcsicmp(canonicalFile.c_str() + slash + 1, fileName) != 0)
            return false;
        outPath = canonicalFile;
        return true;
    }

    bool LoadShellDllLocally()
    {
        if (g_runtime.shellDll)
            return true;
        std::wstring dllPath;
        if (!ResolveSiblingBinary(WINRINGS_SHELL_FILENAME_W, dllPath))
        {
            DebugLog(L"sibling WinRingsShell.dll not found");
            return false;
        }
        SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_USER_DIRS);
        g_runtime.shellDll = LoadLibraryExW(dllPath.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!g_runtime.shellDll)
        {
            DebugLog(L"LoadLibraryExW rejected WinRingsShell.dll");
            return false;
        }

        auto getApi = reinterpret_cast<WinRingsGetApiFn>(
            GetProcAddress(g_runtime.shellDll, WINRINGS_GET_API_EXPORT_A));
        g_runtime.api = getApi ? getApi(WINRINGS_ABI_VERSION) : nullptr;
        if (!g_runtime.api ||
            g_runtime.api->cbSize < sizeof(WinRingsApi) ||
            g_runtime.api->abiVersion != WINRINGS_ABI_VERSION ||
            g_runtime.api->productVersion != WINRINGS_PRODUCT_VERSION ||
            !g_runtime.api->RequestShutdown ||
            !g_runtime.api->StartStandalone)
        {
            DebugLog(L"WinRingsShell.dll ABI mismatch");
            FreeLibrary(g_runtime.shellDll);
            g_runtime.shellDll = nullptr;
            g_runtime.api = nullptr;
            return false;
        }
        return true;
    }

    HWND FindLocalShellControlWindow()
    {
        const DWORD selfPid = GetCurrentProcessId();
        HWND found = nullptr;
        while ((found = FindWindowExW(HWND_MESSAGE, found, WINRINGS_SHELL_CONTROL_CLASS_W, nullptr)) != nullptr)
        {
            DWORD pid = 0;
            GetWindowThreadProcessId(found, &pid);
            if (pid == selfPid)
                return found;
        }
        return nullptr;
    }

    void CancelTimers()
    {
        if (!g_runtime.window)
            return;
        KillTimer(g_runtime.window, kStartupTimer);
    }

    bool SendShellCommand(WinRingsCommand cmd, LRESULT* outResult = nullptr)
    {
        if (!g_runtime.shellControlWindow || !IsWindow(g_runtime.shellControlWindow))
            g_runtime.shellControlWindow = FindLocalShellControlWindow();
        if (!g_runtime.shellControlWindow || !IsWindow(g_runtime.shellControlWindow))
            return false;

        if (outResult)
        {
            DWORD_PTR res = 0;
            if (!SendMessageTimeoutW(g_runtime.shellControlWindow, g_runtime.shellCommandMessage,
                static_cast<WPARAM>(cmd), 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 1500, &res))
                return false;
            *outResult = static_cast<LRESULT>(res);
            return true;
        }
        return PostMessageW(g_runtime.shellControlWindow, g_runtime.shellCommandMessage,
            static_cast<WPARAM>(cmd), 0) != FALSE;
    }

    bool ForwardDeltaToShell(const WinRingsDeltaPacket& pkt)
    {
        if (!g_runtime.shellControlWindow || !IsWindow(g_runtime.shellControlWindow))
            g_runtime.shellControlWindow = FindLocalShellControlWindow();
        if (!g_runtime.shellControlWindow || !IsWindow(g_runtime.shellControlWindow))
            return false;

        // In standalone mode, WinRingsShell.dll runs in-process on a sibling thread: post via the
        // shared Win32 process heap so Settings UI clicks/drags NEVER block waiting on the Ring thread.
        DWORD targetPid = 0;
        GetWindowThreadProcessId(g_runtime.shellControlWindow, &targetPid);
        if (targetPid == GetCurrentProcessId())
        {
            auto* copy = static_cast<WinRingsDeltaPacket*>(
                HeapAlloc(GetProcessHeap(), 0, sizeof(WinRingsDeltaPacket)));
            if (!copy)
                return false;
            *copy = pkt;
            if (!PostMessageW(g_runtime.shellControlWindow, WINRINGS_MSG_DELTA_ASYNC,
                WINRINGS_COPYDATA_DELTA_V1, reinterpret_cast<LPARAM>(copy)))
            {
                HeapFree(GetProcessHeap(), 0, copy);
                return false;
            }
            return true;
        }

        COPYDATASTRUCT cds{};
        cds.dwData = WINRINGS_COPYDATA_DELTA_V1;
        cds.cbData = sizeof(WinRingsDeltaPacket);
        cds.lpData = const_cast<WinRingsDeltaPacket*>(&pkt);
        DWORD_PTR res = 0;
        if (!SendMessageTimeoutW(g_runtime.shellControlWindow, WM_COPYDATA,
            reinterpret_cast<WPARAM>(g_runtime.window), reinterpret_cast<LPARAM>(&cds),
            SMTO_ABORTIFHUNG | SMTO_BLOCK, 500, &res))
        {
            return false;
        }
        return res != 0;
    }

    bool ReconcileInteractiveInput()
    {
        const bool missed = g_runtime.inputGeneration != g_runtime.startInputGeneration;
        const bool required = g_runtime.inputStateApplied
            ? (g_runtime.appliedInputGeneration != g_runtime.inputGeneration)
            : (!g_runtime.interactiveInput || missed);
        if (!required)
        {
            g_runtime.appliedInputGeneration = g_runtime.inputGeneration;
            g_runtime.inputStateApplied = true;
            return true;
        }
        const WinRingsCommand cmd = g_runtime.interactiveInput
            ? WINRINGS_CMD_REFRESH_INPUT
            : WINRINGS_CMD_SUSPEND_INPUT;
        if (!SendShellCommand(cmd))
        {
            g_runtime.status = WINRINGS_HOST_STATUS_FAILED;
            return false;
        }
        g_runtime.appliedInputGeneration = g_runtime.inputGeneration;
        g_runtime.inputStateApplied = true;
        return true;
    }

    void AdvanceInteractiveInputGeneration()
    {
        g_runtime.interactiveInput = g_runtime.sessionInputInteractive &&
            g_runtime.powerInputInteractive && !g_runtime.sessionEnding;
        if (++g_runtime.inputGeneration == 0)
        {
            g_runtime.inputGeneration = 1;
            g_runtime.appliedInputGeneration = 0;
            g_runtime.startInputGeneration = 0;
            g_runtime.inputStateApplied = false;
        }
        if (!g_runtime.interactiveInput)
            g_runtime.pendingToggle = false;
        if (g_runtime.status == WINRINGS_HOST_STATUS_READY && g_runtime.activationCommitted)
            ReconcileInteractiveInput();
    }

    bool StartStandaloneEngine()
    {
        CancelTimers();
        g_runtime.shellControlWindow = nullptr;
        g_runtime.status = WINRINGS_HOST_STATUS_STARTING;

        if (!LoadShellDllLocally() || !g_runtime.api || !g_runtime.api->StartStandalone)
        {
            g_runtime.status = WINRINGS_HOST_STATUS_FAILED;
            return false;
        }

        g_runtime.startInputGeneration = g_runtime.inputGeneration;
        g_runtime.inputStateApplied = false;
        g_runtime.initializationPending = true;
        g_runtime.activationCommitted = false;

        if (!g_runtime.api->StartStandalone(g_runtime.window))
        {
            g_runtime.initializationPending = false;
            g_runtime.status = WINRINGS_HOST_STATUS_FAILED;
            HostDiagLog(L"StartStandalone failed");
            return false;
        }

        SetTimer(g_runtime.window, kStartupTimer, kStartupTimeoutMs, nullptr);
        return true;
    }

    void IssueShutdownRequest()
    {
        g_runtime.status = WINRINGS_HOST_STATUS_STOPPING;
        CancelTimers();
        if (!g_runtime.shellControlWindow || !IsWindow(g_runtime.shellControlWindow))
            g_runtime.shellControlWindow = FindLocalShellControlWindow();

        bool requested = false;
        if (g_runtime.shellControlWindow && IsWindow(g_runtime.shellControlWindow) &&
            g_runtime.api && g_runtime.api->RequestShutdown)
        {
            requested = g_runtime.api->RequestShutdown(g_runtime.shellControlWindow) != FALSE;
        }
        if (!requested)
            requested = SendShellCommand(WINRINGS_CMD_EXIT);
        if (!requested)
        {
            g_runtime.activationCommitted = false;
            DestroyWindow(g_runtime.window);
            return;
        }
        SetTimer(g_runtime.window, kStopTimer, kStopTimeoutMs, nullptr);
    }

    void RequestStop()
    {
        g_runtime.exitPending = true;
        g_runtime.ui.CloseWindow();
        if (g_runtime.initializationPending)
        {
            g_runtime.status = WINRINGS_HOST_STATUS_STOPPING;
            return;
        }
        if (g_runtime.activationCommitted || g_runtime.status == WINRINGS_HOST_STATUS_READY)
        {
            IssueShutdownRequest();
            return;
        }
        CancelTimers();
        DestroyWindow(g_runtime.window);
    }

    void HandleReadyStatus()
    {
        g_runtime.initializationPending = false;
        KillTimer(g_runtime.window, kStartupTimer);
        g_runtime.activationCommitted = true;
        g_runtime.shellControlWindow = FindLocalShellControlWindow();
        g_runtime.status = WINRINGS_HOST_STATUS_READY;

        if (g_runtime.exitPending)
        {
            IssueShutdownRequest();
            return;
        }
        if (!ReconcileInteractiveInput())
        {
            g_runtime.ui.NotifyHostStatusChanged();
            return;
        }
        if (g_runtime.userPaused)
            ForwardDeltaToShell(MakeSimpleDelta(DeltaOp::SetRingPaused, 1u));
        if (g_runtime.pendingToggle && !g_runtime.userPaused)
        {
            if (SendShellCommand(WINRINGS_CMD_TOGGLE_RING))
                g_runtime.pendingToggle = false;
        }
        g_runtime.ui.NotifyHostStatusChanged();
    }

    void HandleDllStatus(WinRingsDllStatus status, DWORD senderPid)
    {
        if (senderPid != GetCurrentProcessId())
            return;

        switch (status)
        {
        case WINRINGS_DLL_STATUS_READY:
            if (!g_runtime.initializationPending && g_runtime.status != WINRINGS_HOST_STATUS_READY)
                return;
            HandleReadyStatus();
            break;
        case WINRINGS_DLL_STATUS_FAILED:
            g_runtime.initializationPending = false;
            g_runtime.activationCommitted = false;
            CancelTimers();
            g_runtime.status = WINRINGS_HOST_STATUS_FAILED;
            g_runtime.ui.NotifyHostStatusChanged();
            if (g_runtime.exitPending)
                DestroyWindow(g_runtime.window);
            break;
        case WINRINGS_DLL_STATUS_DISARMED:
            g_runtime.initializationPending = false;
            g_runtime.activationCommitted = false;
            KillTimer(g_runtime.window, kStopTimer);
            CancelTimers();
            if (g_runtime.exitPending)
                DestroyWindow(g_runtime.window);
            else
                g_runtime.status = WINRINGS_HOST_STATUS_FAILED;
            g_runtime.ui.NotifyHostStatusChanged();
            break;
        case WINRINGS_DLL_STATUS_CONFIG_CHANGED:
            g_runtime.ui.NotifyConfigChangedOnDisk();
            break;
        }
    }

    const wchar_t* StatusText(WinRingsHostStatus status)
    {
        switch (status)
        {
        case WINRINGS_HOST_STATUS_STARTING: return L"starting";
        case WINRINGS_HOST_STATUS_READY: return L"ready";
        case WINRINGS_HOST_STATUS_FAILED: return L"failed";
        case WINRINGS_HOST_STATUS_STOPPING: return L"stopping";
        }
        return L"unknown";
    }

    LRESULT CALLBACK HostWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        LRESULT uiResult = 0;
        if (g_runtime.ui.HandleHostWindowMessage(window, message, wParam, lParam, uiResult))
            return uiResult;

        if (message == WM_COPYDATA)
        {
            const auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lParam);
            if (cds && cds->dwData == WINRINGS_COPYDATA_DELTA_V1 &&
                cds->cbData == sizeof(WinRingsDeltaPacket) && cds->lpData)
            {
                const auto* pkt = static_cast<const WinRingsDeltaPacket*>(cds->lpData);
                if (pkt->op == DeltaOp::SetRingPaused)
                    g_runtime.userPaused = (pkt->intParam != 0);
                if (g_runtime.status == WINRINGS_HOST_STATUS_READY)
                    return ForwardDeltaToShell(*pkt) ? TRUE : FALSE;
                return FALSE;
            }
            return FALSE;
        }

        if (message == g_runtime.hostControlMessage)
        {
            switch (static_cast<WinRingsHostControl>(wParam))
            {
            case WINRINGS_HOST_CTRL_TOGGLE:
                if (!g_runtime.interactiveInput || g_runtime.userPaused)
                    return FALSE;
                if (g_runtime.status == WINRINGS_HOST_STATUS_READY)
                    return SendShellCommand(WINRINGS_CMD_TOGGLE_RING) ? TRUE : FALSE;
                if (g_runtime.status == WINRINGS_HOST_STATUS_STARTING)
                {
                    g_runtime.pendingToggle = true;
                    return TRUE;
                }
                return FALSE;
            case WINRINGS_HOST_CTRL_EXIT:
                RequestStop();
                return TRUE;
            case WINRINGS_HOST_CTRL_STATUS:
                return static_cast<LRESULT>(g_runtime.status);
            case WINRINGS_HOST_CTRL_RELOAD:
                return (g_runtime.status == WINRINGS_HOST_STATUS_READY &&
                    SendShellCommand(WINRINGS_CMD_RELOAD_CONFIG)) ? TRUE : FALSE;
            case WINRINGS_HOST_CTRL_QUERY_DETAILS:
            {
                LRESULT shellBits = 0;
                if (g_runtime.status == WINRINGS_HOST_STATUS_READY)
                    SendShellCommand(WINRINGS_CMD_QUERY_SHELL_STATE, &shellBits);
                if (g_runtime.userPaused)
                    shellBits |= WINRINGS_STATE_RING_PAUSED;
                return static_cast<LRESULT>(static_cast<DWORD>(g_runtime.status) |
                    (static_cast<DWORD>(shellBits & 0xFFFF) << 16));
            }
            case WINRINGS_HOST_CTRL_SET_PAUSED:
                g_runtime.userPaused = (lParam != 0);
                if (g_runtime.status == WINRINGS_HOST_STATUS_READY)
                    ForwardDeltaToShell(MakeSimpleDelta(DeltaOp::SetRingPaused, g_runtime.userPaused ? 1u : 0u));
                g_runtime.ui.NotifyHostStatusChanged();
                return TRUE;
            case WINRINGS_HOST_CTRL_OPEN_UI:
                g_runtime.ui.OpenWindow(true);
                return TRUE;
            default:
                return FALSE;
            }
        }

        if (message == g_runtime.shellStatusMessage)
        {
            const UINT64 payload = static_cast<UINT64>(wParam);
            HandleDllStatus(static_cast<WinRingsDllStatus>(static_cast<UINT32>(payload)),
                static_cast<DWORD>(payload >> 32));
            return 0;
        }

        if (message == g_runtime.taskbarCreatedMessage)
        {
            // Shell (Explorer or WinRust) restarted its tray; SettingsWindow already re-adds the tray icon.
            return 0;
        }

        switch (message)
        {
        case WM_WTSSESSION_CHANGE:
            if (wParam == WTS_SESSION_LOGOFF) g_runtime.sessionEnding = true;
            else if (wParam == WTS_SESSION_LOGON) g_runtime.sessionEnding = false;
            if (wParam == WTS_SESSION_LOCK || wParam == WTS_SESSION_LOGOFF || wParam == WTS_REMOTE_DISCONNECT)
            {
                g_runtime.sessionInputInteractive = false;
                AdvanceInteractiveInputGeneration();
            }
            else if (wParam == WTS_SESSION_UNLOCK || wParam == WTS_SESSION_LOGON || wParam == WTS_REMOTE_CONNECT)
            {
                g_runtime.sessionInputInteractive = true;
                AdvanceInteractiveInputGeneration();
            }
            return 0;

        case WM_POWERBROADCAST:
            if (wParam == PBT_APMSUSPEND)
            {
                g_runtime.powerInputInteractive = false;
                AdvanceInteractiveInputGeneration();
            }
            else if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND || wParam == PBT_APMRESUMECRITICAL)
            {
                g_runtime.powerInputInteractive = true;
                AdvanceInteractiveInputGeneration();
            }
            return TRUE;

        case WM_TIMER:
            if (wParam == kStartupTimer)
            {
                KillTimer(window, kStartupTimer);
                if (g_runtime.initializationPending)
                {
                    g_runtime.initializationPending = false;
                    g_runtime.status = WINRINGS_HOST_STATUS_FAILED;
                    DebugLog(L"standalone engine initialization timed out");
                    g_runtime.ui.NotifyHostStatusChanged();
                }
                return 0;
            }
            if (wParam == kStopTimer)
            {
                KillTimer(window, kStopTimer);
                g_runtime.status = WINRINGS_HOST_STATUS_FAILED;
                DestroyWindow(window);
                return 0;
            }
            break;

        case WM_CLOSE:
            if (!g_runtime.exitPending)
                RequestStop();
            return 0;

        case WM_QUERYENDSESSION:
            g_runtime.sessionEnding = true;
            AdvanceInteractiveInputGeneration();
            return TRUE;

        case WM_ENDSESSION:
            if (wParam)
                DestroyWindow(window);
            else
            {
                g_runtime.sessionEnding = false;
                AdvanceInteractiveInputGeneration();
            }
            return 0;

        case WM_DESTROY:
            g_runtime.ui.ShutdownTray();
            UnregisterSessionNotifications();
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(window, message, wParam, lParam);
    }

    enum class LaunchCommand
    {
        Host,
        Toggle,
        Exit,
        Status,
        Reload,
        Settings,
        Version,
        Preview,
        Invalid
    };

    LaunchCommand ParseCommand(int argc, wchar_t** argv, bool& outNoTray)
    {
        outNoTray = false;
        if (argc == 1) return LaunchCommand::Host;
        if (argc != 2) return LaunchCommand::Invalid;
        if (_wcsicmp(argv[1], L"--no-tray") == 0) { outNoTray = true; return LaunchCommand::Host; }
        if (_wcsicmp(argv[1], L"--toggle") == 0) return LaunchCommand::Toggle;
        if (_wcsicmp(argv[1], L"--exit") == 0) return LaunchCommand::Exit;
        if (_wcsicmp(argv[1], L"--status") == 0) return LaunchCommand::Status;
        if (_wcsicmp(argv[1], L"--reload") == 0) return LaunchCommand::Reload;
        if (_wcsicmp(argv[1], L"--settings") == 0 || _wcsicmp(argv[1], L"--open") == 0) return LaunchCommand::Settings;
        if (_wcsicmp(argv[1], L"--version") == 0) return LaunchCommand::Version;
        if (_wcsicmp(argv[1], L"--preview") == 0) return LaunchCommand::Preview;
        return LaunchCommand::Invalid;
    }

    int ForwardToExistingHost(LaunchCommand cmd, UINT controlMessage)
    {
        HWND window = nullptr;
        for (unsigned attempt = 0; attempt < 40; ++attempt)
        {
            window = FindWindowW(WINRINGS_HOST_WINDOW_CLASS_W, WINRINGS_HOST_WINDOW_TITLE_W);
            if (window) break;
            Sleep(25);
        }
        if (!window)
            return ERROR_SERVICE_NOT_ACTIVE;

        if (cmd == LaunchCommand::Toggle || cmd == LaunchCommand::Settings)
        {
            DWORD hostPid = 0;
            GetWindowThreadProcessId(window, &hostPid);
            if (hostPid)
                AllowSetForegroundWindow(hostPid);
        }

        WinRingsHostControl ctrl = WINRINGS_HOST_CTRL_STATUS;
        switch (cmd)
        {
        case LaunchCommand::Toggle: ctrl = WINRINGS_HOST_CTRL_TOGGLE; break;
        case LaunchCommand::Exit: ctrl = WINRINGS_HOST_CTRL_EXIT; break;
        case LaunchCommand::Status: ctrl = WINRINGS_HOST_CTRL_QUERY_DETAILS; break;
        case LaunchCommand::Reload: ctrl = WINRINGS_HOST_CTRL_RELOAD; break;
        case LaunchCommand::Settings: ctrl = WINRINGS_HOST_CTRL_OPEN_UI; break;
        default: break;
        }

        DWORD_PTR result = 0;
        if (!SendMessageTimeoutW(window, controlMessage, static_cast<WPARAM>(ctrl), 0,
            SMTO_ABORTIFHUNG | SMTO_BLOCK, 3000, &result))
            return static_cast<int>(GetLastError());

        if (cmd == LaunchCommand::Status)
        {
            const UINT32 packed = static_cast<UINT32>(result);
            const auto hostStatus = static_cast<WinRingsHostStatus>(packed & 0xFFFF);
            const UINT32 bits = (packed >> 16) & 0xFFFF;
            wchar_t msg[256]{};
            swprintf_s(msg, L"WinRingsHost: %s (ring=%d, standalone)",
                StatusText(hostStatus),
                (bits & WINRINGS_STATE_RING_READY) ? 1 : 0);
            WriteParentConsole(msg);
            return hostStatus == WINRINGS_HOST_STATUS_READY ? 0 : static_cast<int>(hostStatus);
        }
        return result ? 0 : ERROR_GEN_FAILURE;
    }

    int RunPreviewMode()
    {
        if (!LoadShellDllLocally())
            return ERROR_MOD_NOT_FOUND;
        auto runPreview = reinterpret_cast<WinRingsRunPreviewFn>(
            GetProcAddress(g_runtime.shellDll, WINRINGS_RUN_PREVIEW_EXPORT_A));
        if (!runPreview)
            return ERROR_PROC_NOT_FOUND;
        return runPreview();
    }
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
#ifndef _WIN64
#error WinRingsHost requires x64.
#endif
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
        return static_cast<int>(GetLastError());
    bool noTray = false;
    const LaunchCommand cmd = ParseCommand(argc, argv, noTray);
    LocalFree(argv);

    if (cmd == LaunchCommand::Version)
    {
        WriteParentConsole(L"WinRingsHost " WINRINGS_PRODUCT_VERSION_STR_W L" (ABI 1.0, standalone)");
        return 0;
    }
    if (cmd == LaunchCommand::Preview)
    {
        return RunPreviewMode();
    }
    if (cmd == LaunchCommand::Invalid)
    {
        return ERROR_BAD_ARGUMENTS;
    }

    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    g_runtime.instance = instance;
    g_runtime.hostControlMessage = RegisterWindowMessageW(WINRINGS_HOST_CONTROL_MESSAGE_W);
    g_runtime.shellStatusMessage = RegisterWindowMessageW(WINRINGS_SHELL_STATUS_MESSAGE_W);
    g_runtime.shellCommandMessage = RegisterWindowMessageW(WINRINGS_SHELL_COMMAND_MESSAGE_W);
    g_runtime.taskbarCreatedMessage = RegisterWindowMessageW(WINRINGS_TASKBAR_CREATED_MESSAGE_W);
    if (!g_runtime.hostControlMessage || !g_runtime.shellStatusMessage ||
        !g_runtime.shellCommandMessage || !g_runtime.taskbarCreatedMessage)
    {
        if (SUCCEEDED(hrCo)) CoUninitialize();
        return static_cast<int>(GetLastError());
    }

    SetLastError(ERROR_SUCCESS);
    UniqueHandle instanceMutex(CreateMutexW(nullptr, TRUE, WINRINGS_HOST_MUTEX_W));
    const DWORD mutexErr = GetLastError();
    if (!instanceMutex && mutexErr != ERROR_ACCESS_DENIED)
    {
        if (SUCCEEDED(hrCo)) CoUninitialize();
        return static_cast<int>(mutexErr);
    }
    if (mutexErr == ERROR_ALREADY_EXISTS || mutexErr == ERROR_ACCESS_DENIED)
    {
        if (cmd == LaunchCommand::Host)
        {
            int fwdRes = 0;
            if (ShouldForwardDuplicateHostLaunchToSettings(true, noTray))
                fwdRes = ForwardToExistingHost(LaunchCommand::Settings, g_runtime.hostControlMessage);
            if (SUCCEEDED(hrCo)) CoUninitialize();
            return fwdRes;
        }
        const int fwdRes = ForwardToExistingHost(cmd, g_runtime.hostControlMessage);
        if (SUCCEEDED(hrCo)) CoUninitialize();
        return fwdRes;
    }

    if (cmd == LaunchCommand::Status)
    {
        WriteParentConsole(L"WinRingsHost: stopped");
        ReleaseMutex(instanceMutex.get());
        if (SUCCEEDED(hrCo)) CoUninitialize();
        return ERROR_SERVICE_NOT_ACTIVE;
    }
    if (cmd == LaunchCommand::Exit)
    {
        ReleaseMutex(instanceMutex.get());
        if (SUCCEEDED(hrCo)) CoUninitialize();
        return 0;
    }

    // Opt out of Windows 11 EcoQoS / E-core background throttling and timer-resolution throttling
    // so global input hooks and Ring rendering stay responsive on hybrid P+E CPUs.
    {
        PROCESS_POWER_THROTTLING_STATE pts{};
        pts.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        pts.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
        pts.StateMask = 0;
        SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &pts, sizeof(pts));
        SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    }

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = HostWindowProc;
    wc.hInstance = instance;
    wc.lpszClassName = WINRINGS_HOST_WINDOW_CLASS_W;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    {
        ReleaseMutex(instanceMutex.get());
        if (SUCCEEDED(hrCo)) CoUninitialize();
        return static_cast<int>(GetLastError());
    }

    g_runtime.window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        WINRINGS_HOST_WINDOW_CLASS_W, WINRINGS_HOST_WINDOW_TITLE_W, WS_POPUP,
        0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    if (!g_runtime.window)
    {
        ReleaseMutex(instanceMutex.get());
        if (SUCCEEDED(hrCo)) CoUninitialize();
        return static_cast<int>(GetLastError());
    }

    ChangeWindowMessageFilterEx(g_runtime.window, g_runtime.hostControlMessage, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(g_runtime.window, g_runtime.shellStatusMessage, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(g_runtime.window, g_runtime.taskbarCreatedMessage, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(g_runtime.window, WM_COPYDATA, MSGFLT_ALLOW, nullptr);

    RegisterSessionNotifications();
    if (cmd == LaunchCommand::Toggle)
        g_runtime.pendingToggle = true;

    if (!noTray || cmd == LaunchCommand::Settings)
    {
        winrings::host::SettingsHostBridge bridge{};
        bridge.queryEngineState = []() -> winrings::host::EngineMode {
            if (g_runtime.status == WINRINGS_HOST_STATUS_READY)
                return g_runtime.userPaused ? winrings::host::EngineMode::Paused : winrings::host::EngineMode::Active;
            if (g_runtime.status == WINRINGS_HOST_STATUS_STARTING)
                return winrings::host::EngineMode::Starting;
            if (FindWindowExW(HWND_MESSAGE, nullptr, L"WinRings.Preview.Control.v1", nullptr))
                return winrings::host::EngineMode::PreviewOnly;
            return winrings::host::EngineMode::Stopped;
        };
        bridge.sendDelta = [](const WinRingsDeltaPacket& pkt) -> bool {
            if (g_runtime.status == WINRINGS_HOST_STATUS_READY && ForwardDeltaToShell(pkt))
                return true;
            if (HWND previewCtrl = FindWindowExW(HWND_MESSAGE, nullptr, L"WinRings.Preview.Control.v1", nullptr))
            {
                COPYDATASTRUCT cds{};
                cds.dwData = WINRINGS_COPYDATA_DELTA_V1;
                cds.cbData = sizeof(WinRingsDeltaPacket);
                cds.lpData = const_cast<WinRingsDeltaPacket*>(&pkt);
                DWORD_PTR res = 0;
                return SendMessageTimeoutW(previewCtrl, WM_COPYDATA, reinterpret_cast<WPARAM>(g_runtime.window),
                    reinterpret_cast<LPARAM>(&cds), SMTO_ABORTIFHUNG | SMTO_BLOCK, 500, &res) != FALSE && res != 0;
            }
            return false;
        };
        bridge.setPaused = [](bool paused) {
            g_runtime.userPaused = paused;
            if (g_runtime.status == WINRINGS_HOST_STATUS_READY)
                ForwardDeltaToShell(MakeSimpleDelta(DeltaOp::SetRingPaused, paused ? 1u : 0u));
            g_runtime.ui.NotifyHostStatusChanged();
        };
        bridge.toggleRingNow = []() -> bool {
            if (!g_runtime.interactiveInput || g_runtime.userPaused || g_runtime.status != WINRINGS_HOST_STATUS_READY)
                return false;
            return SendShellCommand(WINRINGS_CMD_TOGGLE_RING);
        };
        bridge.reloadConfig = []() {
            if (g_runtime.status == WINRINGS_HOST_STATUS_READY)
                SendShellCommand(WINRINGS_CMD_RELOAD_CONFIG);
            else if (g_runtime.status == WINRINGS_HOST_STATUS_FAILED)
                StartStandaloneEngine();
        };
        bridge.requestExit = []() {
            RequestStop();
        };
        g_runtime.ui.InitializeTray(instance, g_runtime.window, g_runtime.taskbarCreatedMessage, std::move(bridge));
    }

    StartStandaloneEngine();
    if (cmd == LaunchCommand::Settings)
        g_runtime.ui.OpenWindow(true);

    MSG msg{};
    int result = 0;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_runtime.ui.ShutdownTray();
    CancelTimers();
    if (g_runtime.window && IsWindow(g_runtime.window))
        DestroyWindow(g_runtime.window);
    ReleaseMutex(instanceMutex.get());
    if (SUCCEEDED(hrCo))
        CoUninitialize();
    return result;
}
