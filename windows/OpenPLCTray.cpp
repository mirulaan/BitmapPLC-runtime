// OpenPLC Runtime & VC3000 Bridge - Windows System Tray Launcher
// Runs both OpenPLC Runtime and VC3000 Modbus TCP Bridge as hidden background
// processes so closing a console window cannot accidentally stop them.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <string>

static constexpr UINT WM_TRAYICON = WM_APP + 1;
static constexpr UINT ID_TRAY_ICON = 1001;

static constexpr UINT IDM_STATUS = 2001;
static constexpr UINT IDM_OPEN_RUNTIME_LOG = 2002;
static constexpr UINT IDM_OPEN_BRIDGE_LOG = 2003;
static constexpr UINT IDM_EDIT_CONFIG = 2004;
static constexpr UINT IDM_RESTART_BRIDGE = 2005;
static constexpr UINT IDM_RESTART_RUNTIME = 2006;
static constexpr UINT IDM_EXIT = 2007;

struct AppState {
    HWND hwnd = nullptr;
    NOTIFYICONDATAW nid = {};
    HANDLE bridgeJob = nullptr;
    HANDLE runtimeJob = nullptr;
    HANDLE bridgeProc = nullptr;
    HANDLE runtimeProc = nullptr;
    std::wstring baseDir;
};

static AppState g_app;

static std::wstring toMsysPath(const std::wstring& winPath) {
    std::wstring p = winPath;
    for (auto& ch : p) {
        if (ch == L'\\') ch = L'/';
    }
    if (p.size() >= 2 && p[1] == L':') {
        wchar_t drive = p[0];
        if (drive >= L'A' && drive <= L'Z') drive = static_cast<wchar_t>(drive - L'A' + L'a');
        p = L"/" + std::wstring(1, drive) + p.substr(2);
    }
    return p;
}

static void terminateProc(HANDLE& hProc, HANDLE& hJob) {
    if (hJob) {
        TerminateJobObject(hJob, 0);
        CloseHandle(hJob);
        hJob = nullptr;
    }
    if (hProc) {
        WaitForSingleObject(hProc, 3000);
        CloseHandle(hProc);
        hProc = nullptr;
    }
}

static HANDLE createKillOnCloseJob() {
    HANDLE j = CreateJobObjectW(nullptr, nullptr);
    if (j) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = {};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(j, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }
    return j;
}

static HANDLE spawnHidden(const std::wstring& cmdLine, const std::wstring& workDir,
                          const std::wstring& extraPath, HANDLE& hJobOut) {
    std::wstring oldPath;
    DWORD len = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (len > 0) {
        oldPath.resize(len - 1);
        GetEnvironmentVariableW(L"PATH", &oldPath[0], len);
    }
    if (!extraPath.empty()) {
        std::wstring newPath = extraPath + L";" + oldPath;
        SetEnvironmentVariableW(L"PATH", newPath.c_str());
    }

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi = {};
    std::wstring mutableCmd = cmdLine;
    BOOL ok = CreateProcessW(nullptr, &mutableCmd[0], nullptr, nullptr, FALSE,
                             CREATE_NO_WINDOW | CREATE_BREAKAWAY_FROM_JOB,
                             nullptr, workDir.empty() ? nullptr : workDir.c_str(),
                             &si, &pi);
    if (!ok) {
        ok = CreateProcessW(nullptr, &mutableCmd[0], nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW,
                            nullptr, workDir.empty() ? nullptr : workDir.c_str(),
                            &si, &pi);
    }

    if (!extraPath.empty()) {
        SetEnvironmentVariableW(L"PATH", oldPath.c_str());
    }

    if (!ok) return nullptr;
    hJobOut = createKillOnCloseJob();
    if (hJobOut) AssignProcessToJobObject(hJobOut, pi.hProcess);
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static void startBridge() {
    terminateProc(g_app.bridgeProc, g_app.bridgeJob);
    std::wstring bridgeDir = g_app.baseDir + L"\\vc3000-bridge";
    std::wstring bridgeExe = bridgeDir + L"\\vc3000-modbus-bridge.exe";
    if (GetFileAttributesW(bridgeExe.c_str()) == INVALID_FILE_ATTRIBUTES) return;

    std::wstring extraPath = g_app.baseDir + L"\\msys64\\usr\\bin;" +
                             bridgeDir + L"\\resources\\bin\\win32\\x64\\vc3000";
    std::wstring cmd = L"\"" + bridgeExe + L"\"";
    g_app.bridgeProc = spawnHidden(cmd, bridgeDir, extraPath, g_app.bridgeJob);
}

static void startRuntime() {
    terminateProc(g_app.runtimeProc, g_app.runtimeJob);
    std::wstring msysRoot = g_app.baseDir + L"\\msys64";
    std::wstring bashExe = msysRoot + L"\\usr\\bin\\bash.exe";
    if (GetFileAttributesW(bashExe.c_str()) == INVALID_FILE_ATTRIBUTES) return;

    CreateDirectoryW((msysRoot + L"\\run").c_str(), nullptr);
    CreateDirectoryW((msysRoot + L"\\run\\runtime").c_str(), nullptr);
    CreateDirectoryW((msysRoot + L"\\tmp").c_str(), nullptr);

    SetEnvironmentVariableW(L"CHERE_INVOKING", L"1");
    SetEnvironmentVariableW(L"MSYSTEM", L"MSYS");
    SetEnvironmentVariableW(L"HOME", L"/home/openplc");
    SetEnvironmentVariableW(L"PYTHONUNBUFFERED", L"1");

    std::wstring openplcMsys = toMsysPath(g_app.baseDir + L"\\openplc-runtime");
    std::wstring logFile = g_app.baseDir + L"\\openplc-runtime.log";
    std::wstring cmd = L"cmd.exe /c \"\"" + bashExe + L"\" -lc \"cd '" + openplcMsys +
                       L"' && exec ./venvs/runtime/bin/python3 -u -m webserver.app\" >> \"" +
                       logFile + L"\" 2>&1\"";
    g_app.runtimeProc = spawnHidden(cmd, g_app.baseDir, msysRoot + L"\\usr\\bin", g_app.runtimeJob);
}

static void showTrayMenu(HWND hwnd) {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | MF_GRAYED, IDM_STATUS, L"OpenPLC Runtime && VC3000 Bridge");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_OPEN_RUNTIME_LOG, L"Open Runtime Log");
    AppendMenuW(menu, MF_STRING, IDM_OPEN_BRIDGE_LOG, L"Open VC3000 Bridge Log");
    AppendMenuW(menu, MF_STRING, IDM_EDIT_CONFIG, L"Edit VC3000 Config (vc3000-bridge.json)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_RESTART_BRIDGE, L"Restart VC3000 Bridge");
    AppendMenuW(menu, MF_STRING, IDM_RESTART_RUNTIME, L"Restart OpenPLC Runtime");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_EXIT, L"Exit (Stop Runtime && Bridge)");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_TRAYICON:
            if (lParam == WM_RBUTTONUP || lParam == WM_LBUTTONUP) {
                showTrayMenu(hwnd);
            }
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
                case IDM_OPEN_RUNTIME_LOG:
                    ShellExecuteW(nullptr, L"open", (g_app.baseDir + L"\\openplc-runtime.log").c_str(),
                                  nullptr, g_app.baseDir.c_str(), SW_SHOWNORMAL);
                    break;
                case IDM_OPEN_BRIDGE_LOG:
                    ShellExecuteW(nullptr, L"open", (g_app.baseDir + L"\\vc3000-bridge.log").c_str(),
                                  nullptr, g_app.baseDir.c_str(), SW_SHOWNORMAL);
                    break;
                case IDM_EDIT_CONFIG:
                    ShellExecuteW(nullptr, L"open", (g_app.baseDir + L"\\vc3000-bridge.json").c_str(),
                                  nullptr, g_app.baseDir.c_str(), SW_SHOWNORMAL);
                    break;
                case IDM_RESTART_BRIDGE:
                    startBridge();
                    break;
                case IDM_RESTART_RUNTIME:
                    startRuntime();
                    break;
                case IDM_EXIT:
                    DestroyWindow(hwnd);
                    break;
            }
            return 0;
        case WM_DESTROY:
            Shell_NotifyIconW(NIM_DELETE, &g_app.nid);
            terminateProc(g_app.runtimeProc, g_app.runtimeJob);
            terminateProc(g_app.bridgeProc, g_app.bridgeJob);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int) {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\OpenPLCTraySingleton");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr,
                    L"OpenPLC Runtime & VC3000 Bridge are already running in the system tray (hidden icons).",
                    L"OpenPLC Runtime", MB_OK | MB_ICONINFORMATION);
        CloseHandle(mutex);
        return 0;
    }

    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    g_app.baseDir = exePath;
    auto slash = g_app.baseDir.find_last_of(L"\\/");
    g_app.baseDir = (slash != std::wstring::npos) ? g_app.baseDir.substr(0, slash) : L".";

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"OpenPLCTrayWindow";
    RegisterClassW(&wc);

    g_app.hwnd = CreateWindowExW(0, wc.lpszClassName, L"OpenPLC Runtime", 0,
                                 0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);

    HICON hIcon = reinterpret_cast<HICON>(
        LoadImageW(nullptr, (g_app.baseDir + L"\\openplc.ico").c_str(),
                   IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE));
    if (!hIcon) hIcon = LoadIconW(nullptr, IDI_APPLICATION);

    g_app.nid.cbSize = sizeof(g_app.nid);
    g_app.nid.hWnd = g_app.hwnd;
    g_app.nid.uID = ID_TRAY_ICON;
    g_app.nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_INFO;
    g_app.nid.uCallbackMessage = WM_TRAYICON;
    g_app.nid.hIcon = hIcon;
    lstrcpynW(g_app.nid.szTip, L"OpenPLC Runtime & VC3000 Bridge", ARRAYSIZE(g_app.nid.szTip));
    lstrcpynW(g_app.nid.szInfoTitle, L"OpenPLC Runtime", ARRAYSIZE(g_app.nid.szInfoTitle));
    lstrcpynW(g_app.nid.szInfo,
              L"OpenPLC Runtime and VC3000 Bridge are running in the system tray.",
              ARRAYSIZE(g_app.nid.szInfo));
    g_app.nid.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_ADD, &g_app.nid);

    startBridge();
    startRuntime();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (mutex) CloseHandle(mutex);
    return 0;
}
