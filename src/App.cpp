// App.cpp
// CornerstoneDesigner
//
// Embedded 循环 + LoadLayout 骨架 + RegisterAction 桥接（阶段一）。

#include "Designer/App.h"

#include "Designer/CanvasPane.h"
#include "Designer/ControlModel.h"
#include "Designer/DialogFocus.h"
#include "Designer/DialogStyle.h"
#include "Designer/DesignerPalette.h"
#include "Designer/LogFile.h"

#include "UICornerstone.h"
#include "Control.h"
#include "Event.h"
#include "PropertyNames.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>

#ifndef CORNERSTONE_BUILD_TIMESTAMP
#define CORNERSTONE_BUILD_TIMESTAMP __DATE__ " " __TIME__
#endif

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#undef CreateDialog   // 避免 Win32 宏（CreateDialogA/W）污染引擎 API 符号
#endif

namespace {

// exe 同目录 + 相对路径（运行期依赖与 exe 同目录，见 CMake POST_BUILD）
std::string exeDirPath() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring path(buf);
    auto pos = path.find_last_of(L"\\/");
    if (pos != std::wstring::npos) path = path.substr(0, pos);
    int len = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, out.data(), len, nullptr, nullptr);
    return out;
#else
    return ".";
#endif
}

std::string exeRelative(const std::string& rel) {
    return exeDirPath() + "/" + rel;
}

// UTF-8 ↔ 宽字符（对话框路径：Win32 文件 API 需宽字符；空串安全）
std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring out(len > 0 ? (size_t)(len - 1) : 0, L'\0');
    if (len > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), len);
    return out;
}
std::string wideToUtf8(const wchar_t* w) {
    if (!w) return std::string();
    const int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string out(len > 0 ? (size_t)(len - 1) : 0, '\0');
    if (len > 0) WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), len, nullptr, nullptr);
    return out;
}

// 对话框记忆目录配置文件（exe 同目录；F5.4 最近文件规划复用同一配置）
constexpr const char* kSettingsFileName = "designer_settings.json";
constexpr int kDefaultWindowWidth = 1920;
constexpr int kDefaultWindowHeight = 1080;
constexpr int kMinWindowWidth = 320;
constexpr int kMinWindowHeight = 240;
constexpr int kMaxSavedWindowSide = 16384;   // settings 中窗口尺寸上限（非法值忽略）
constexpr unsigned long long kSdlWindowMinimizedFlag = 0x40ULL;   // SDL_WINDOW_MINIMIZED
constexpr unsigned long long kSdlWindowMaximizedFlag = 0x80ULL;   // SDL_WINDOW_MAXIMIZED

// 设计 21 阶段 2：退出确认对话框布局（具名常量，避免魔鬼数字）
constexpr float kExitConfirmDlgW = 620.0f;
constexpr float kExitConfirmDlgH = 320.0f;
constexpr float kExitConfirmLabelX = 20.0f;
constexpr float kExitConfirmLabelY = 18.0f;
constexpr float kExitConfirmLabelW = 580.0f;
constexpr float kExitConfirmLabelH = 226.0f;
constexpr float kExitConfirmBtnY = 262.0f;
constexpr float kExitConfirmBtnW = 160.0f;
constexpr float kExitConfirmBtnH = 32.0f;
constexpr float kExitConfirmBtnGap = 12.0f;
constexpr float kExitConfirmSaveBtnX = 58.0f;
constexpr float kExitConfirmDiscardBtnX =
    kExitConfirmSaveBtnX + kExitConfirmBtnW + kExitConfirmBtnGap;
constexpr float kExitConfirmCancelBtnX =
    kExitConfirmDiscardBtnX + kExitConfirmBtnW + kExitConfirmBtnGap;
constexpr float kExitConfirmLabelFontSize = 16.0f;
constexpr int kAutoProbeDialogWaitFrames = 60;
constexpr int kAutoProbeAbortCleanupFrames = 2;
constexpr int kAutoProbeDeadlineSeconds = 15;
constexpr int kAuto6DeadlineSeconds = 45;   // auto=6 单模态联动步骤更多，Debug 慢速帧/磁盘抖动下留足余量
constexpr int kProbeKeyF5 = 62;       // SDL_SCANCODE_F5
constexpr int kProbeKeyZ = 29;        // SDL_SCANCODE_Z
constexpr int kProbeKeyY = 28;        // SDL_SCANCODE_Y
constexpr int kProbeKeyJ = 13;        // SDL_SCANCODE_J
constexpr int kProbeKeyLCtrl = 224;   // SDL_SCANCODE_LCTRL
constexpr int kProbeKeyLShift = 225;  // SDL_SCANCODE_LSHIFT
constexpr int kProbeKeyEscape = 0x1B;
constexpr int kAuto6EscSettleFrames = 3;
constexpr const char* kAuto6EventsLocal = "/* stage2_auto6_events_local */";
constexpr const char* kAuto6EventsExternal = "/* stage2_auto6_events_external */";
constexpr const char* kAuto6MainLocal = "/* stage2_auto6_main_local */";
constexpr const char* kAuto6MainExternal = "/* stage2_auto6_main_external */";
constexpr float kAutoLayoutProbeW = 1337.0f;   // auto=4/5/7 画布脏/保存探针尺寸
constexpr float kAutoLayoutProbeH = 777.0f;

#ifdef _WIN32
constexpr const wchar_t* kMainWndAppProp = L"CornerstoneDesigner.App";
constexpr const wchar_t* kMainWndPrevProcProp = L"CornerstoneDesigner.PrevWndProc";
#endif

}  // namespace

namespace Designer {

// 设计 21 阶段 2：主窗口 WndProc 子类化（仅拦截 WM_CLOSE，不占用 GWLP_USERDATA；
// App*/原 WndProc 经 SetPropW/GetPropW 保存，shutdown/析构恢复原 WndProc 并清属性）。
struct AppMainWindowHook {
    static void install(App& app);
    static void uninstall(App& app);
#ifdef _WIN32
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
#endif
};

#ifdef _WIN32
LRESULT CALLBACK AppMainWindowHook::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE) {
        if (App* app = static_cast<App*>(GetPropW(hwnd, kMainWndAppProp)))
            app->m_wndProcCloseRequested = true;
        return 0;   // 仅置宿主标志，下一帧主循环统一处理退出请求
    }
    WNDPROC prev = reinterpret_cast<WNDPROC>(GetPropW(hwnd, kMainWndPrevProcProp));
    if (prev) return CallWindowProcW(prev, hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}
#endif

void AppMainWindowHook::install(App& app) {
#ifdef _WIN32
    if (app.m_mainWndProcHooked) return;
    if (!app.m_sdl.getWindowProperties || !app.m_sdl.getPointerProperty) return;
    void* win = app.m_sdl.mainWin ? app.m_sdl.mainWin : app.m_sdl.windowHandle();
    if (!win) return;
    const unsigned props = app.m_sdl.getWindowProperties(win);
    if (!props) return;
    void* hwnd = app.m_sdl.getPointerProperty(props, "SDL.window.win32.hwnd", nullptr);
    if (!hwnd) return;
    HWND h = static_cast<HWND>(hwnd);
    if (!IsWindow(h)) return;
    const LONG_PTR prev = GetWindowLongPtrW(h, GWLP_WNDPROC);
    if (!prev) return;
    if (!SetPropW(h, kMainWndAppProp, static_cast<HANDLE>(&app))) return;
    if (!SetPropW(h, kMainWndPrevProcProp, reinterpret_cast<HANDLE>(prev))) {
        RemovePropW(h, kMainWndAppProp);
        return;
    }
    SetLastError(0);
    const LONG_PTR old = SetWindowLongPtrW(h, GWLP_WNDPROC,
                                           reinterpret_cast<LONG_PTR>(&AppMainWindowHook::wndProc));
    if (!old && GetLastError() != 0) {
        RemovePropW(h, kMainWndAppProp);
        RemovePropW(h, kMainWndPrevProcProp);
        return;
    }
    app.m_mainHwnd = hwnd;
    app.m_prevMainWndProc = reinterpret_cast<void*>(prev);
    app.m_mainWndProcHooked = true;
    std::printf("[App] main window WM_CLOSE hook installed\n");
#else
    (void)app;
#endif
}

void AppMainWindowHook::uninstall(App& app) {
#ifdef _WIN32
    if (!app.m_mainWndProcHooked) return;
    HWND h = static_cast<HWND>(app.m_mainHwnd);
    if (h && IsWindow(h)) {
        WNDPROC prev = reinterpret_cast<WNDPROC>(app.m_prevMainWndProc);
        if (prev) SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(prev));
        RemovePropW(h, kMainWndAppProp);
        RemovePropW(h, kMainWndPrevProcProp);
    }
    app.m_mainWndProcHooked = false;
    app.m_mainHwnd = nullptr;
    app.m_prevMainWndProc = nullptr;
#else
    (void)app;
#endif
}

App::App() = default;
App::~App() {
    AppMainWindowHook::uninstall(*this);
}

// ───────────────────────── SDL3 动态解析（窗口 API）─────────────────────────

bool App::SdlApi::load() {
#ifdef _WIN32
    dll = LoadLibraryA("SDL3.dll");
#else
    dll = dlopen("SDL3.dll", RTLD_LAZY);
#endif
    if (!dll) return false;
#ifdef _WIN32
    getWindows   = reinterpret_cast<void*(*)(int*)>(GetProcAddress((HMODULE)dll, "SDL_GetWindows"));
    setWindowSize = reinterpret_cast<bool(*)(void*, int, int)>(GetProcAddress((HMODULE)dll, "SDL_SetWindowSize"));
    getWindowSize = reinterpret_cast<bool(*)(void*, int*, int*)>(GetProcAddress((HMODULE)dll, "SDL_GetWindowSize"));
    getDisplayForWindow = reinterpret_cast<unsigned(*)(void*)>(GetProcAddress((HMODULE)dll, "SDL_GetDisplayForWindow"));
    getPrimaryDisplay = reinterpret_cast<unsigned(*)()>(GetProcAddress((HMODULE)dll, "SDL_GetPrimaryDisplay"));
    getDisplayUsableBounds = reinterpret_cast<bool(*)(unsigned, SdlRect*)>(
        GetProcAddress((HMODULE)dll, "SDL_GetDisplayUsableBounds"));
    getDisplayBounds = reinterpret_cast<bool(*)(unsigned, SdlRect*)>(
        GetProcAddress((HMODULE)dll, "SDL_GetDisplayBounds"));
    getWindowFlags = reinterpret_cast<unsigned long long(*)(void*)>(GetProcAddress((HMODULE)dll, "SDL_GetWindowFlags"));
    maximizeWindow = reinterpret_cast<bool(*)(void*)>(GetProcAddress((HMODULE)dll, "SDL_MaximizeWindow"));
    setWindowPosition = reinterpret_cast<bool(*)(void*, int, int)>(GetProcAddress((HMODULE)dll, "SDL_SetWindowPosition"));
    getWindowBordersSize = reinterpret_cast<bool(*)(void*, int*, int*, int*, int*)>(
        GetProcAddress((HMODULE)dll, "SDL_GetWindowBordersSize"));
    setWindowTitle = reinterpret_cast<void(*)(void*, const char*)>(GetProcAddress((HMODULE)dll, "SDL_SetWindowTitle"));
    getMouseState = reinterpret_cast<unsigned(*)(float*, float*)>(GetProcAddress((HMODULE)dll, "SDL_GetMouseState"));
    getMouseFocus = reinterpret_cast<void*(*)()>(GetProcAddress((HMODULE)dll, "SDL_GetMouseFocus"));
    getKeyboardFocus = reinterpret_cast<void*(*)()>(GetProcAddress((HMODULE)dll, "SDL_GetKeyboardFocus"));
    getKeyboardState = reinterpret_cast<const unsigned char*(*)(int*)>(GetProcAddress((HMODULE)dll, "SDL_GetKeyboardState"));
    getWindowProperties = reinterpret_cast<unsigned(*)(void*)>(GetProcAddress((HMODULE)dll, "SDL_GetWindowProperties"));
    getPointerProperty = reinterpret_cast<void*(*)(unsigned, const char*, void*)>(
        GetProcAddress((HMODULE)dll, "SDL_GetPointerProperty"));
    createSystemCursor = reinterpret_cast<void*(*)(int)>(GetProcAddress((HMODULE)dll, "SDL_CreateSystemCursor"));
    setCursor = reinterpret_cast<void*(*)(void*)>(GetProcAddress((HMODULE)dll, "SDL_SetCursor"));
    destroyCursor = reinterpret_cast<void(*)(void*)>(GetProcAddress((HMODULE)dll, "SDL_DestroyCursor"));
#else
    getWindows   = reinterpret_cast<void*(*)(int*)>(dlsym(dll, "SDL_GetWindows"));
    setWindowSize = reinterpret_cast<bool(*)(void*, int, int)>(dlsym(dll, "SDL_SetWindowSize"));
    getWindowSize = reinterpret_cast<bool(*)(void*, int*, int*)>(dlsym(dll, "SDL_GetWindowSize"));
    getDisplayForWindow = reinterpret_cast<unsigned(*)(void*)>(dlsym(dll, "SDL_GetDisplayForWindow"));
    getPrimaryDisplay = reinterpret_cast<unsigned(*)()>(dlsym(dll, "SDL_GetPrimaryDisplay"));
    getDisplayUsableBounds = reinterpret_cast<bool(*)(unsigned, SdlRect*)>(
        dlsym(dll, "SDL_GetDisplayUsableBounds"));
    getDisplayBounds = reinterpret_cast<bool(*)(unsigned, SdlRect*)>(
        dlsym(dll, "SDL_GetDisplayBounds"));
    getWindowFlags = reinterpret_cast<unsigned long long(*)(void*)>(dlsym(dll, "SDL_GetWindowFlags"));
    maximizeWindow = reinterpret_cast<bool(*)(void*)>(dlsym(dll, "SDL_MaximizeWindow"));
    setWindowPosition = reinterpret_cast<bool(*)(void*, int, int)>(dlsym(dll, "SDL_SetWindowPosition"));
    getWindowBordersSize = reinterpret_cast<bool(*)(void*, int*, int*, int*, int*)>(
        dlsym(dll, "SDL_GetWindowBordersSize"));
    setWindowTitle = reinterpret_cast<void(*)(void*, const char*)>(dlsym(dll, "SDL_SetWindowTitle"));
    getMouseState = reinterpret_cast<unsigned(*)(float*, float*)>(dlsym(dll, "SDL_GetMouseState"));
    getMouseFocus = reinterpret_cast<void*(*)()>(dlsym(dll, "SDL_GetMouseFocus"));
    getKeyboardFocus = reinterpret_cast<void*(*)()>(dlsym(dll, "SDL_GetKeyboardFocus"));
    getKeyboardState = reinterpret_cast<const unsigned char*(*)(int*)>(dlsym(dll, "SDL_GetKeyboardState"));
    getWindowProperties = reinterpret_cast<unsigned(*)(void*)>(dlsym(dll, "SDL_GetWindowProperties"));
    getPointerProperty = reinterpret_cast<void*(*)(unsigned, const char*, void*)>(
        dlsym(dll, "SDL_GetPointerProperty"));
    createSystemCursor = reinterpret_cast<void*(*)(int)>(dlsym(dll, "SDL_CreateSystemCursor"));
    setCursor = reinterpret_cast<void*(*)(void*)>(dlsym(dll, "SDL_SetCursor"));
    destroyCursor = reinterpret_cast<void(*)(void*)>(dlsym(dll, "SDL_DestroyCursor"));
#endif
    loaded = getWindows && getWindowSize;
    return loaded;
}

// 左键状态 + 窗口内坐标（SDL_GetMouseState 相对当前焦点窗口，与引擎事件坐标同系）
bool App::SdlApi::pollMouse(float& x, float& y) {
    if (!getMouseState) return false;
    // 焦点守卫：鼠标不在主窗口（如预览独立窗体）时 SDL_GetMouseState 的坐标是
    // 相对焦点窗口的——误读会致画布假框选/假点击；此时报告"远离+未按下"
    if (mainWindow && getMouseFocus) {
        void* focus = getMouseFocus();
        if (focus != mainWindow) {
            x = -100000.0f; y = -100000.0f;
            return false;
        }
    }
    float mx = 0, my = 0;
    unsigned buttons = getMouseState(&mx, &my);
    x = mx; y = my;
    return (buttons & 0x01u) != 0;   // SDL_BUTTON_LMASK
}

// ── 仅 auto=4/5 UI 探针：可控合成键盘状态（正常路径仍读 SDL_GetKeyboardState）──
void App::SdlApi::clearSyntheticKeys() {
    for (int i = 0; i < kSyntheticKeyCount; ++i) syntheticKeys[i] = 0;
}

void App::SdlApi::setSyntheticKey(int scancode, bool down) {
    if (scancode < 0 || scancode >= kSyntheticKeyCount) return;
    syntheticKeys[scancode] = down ? 1 : 0;
}

const unsigned char* App::SdlApi::readKeyboardState(int& numkeys) {
    numkeys = 0;
    if (useSyntheticKeyboard) {
        numkeys = kSyntheticKeyCount;
        return syntheticKeys;
    }
    if (!getKeyboardState) return nullptr;
    return getKeyboardState(&numkeys);
}

// Delete 键按下沿（SDL_SCANCODE_DELETE = 76；SDL_GetKeyboardState 返回常驻数组，直接索引）
bool App::SdlApi::pollDeleteKey() {
    static bool wasDown = false;
    if (!useSyntheticKeyboard && mainWindow && getKeyboardFocus && getKeyboardFocus() != mainWindow) {
        wasDown = false;
        return false;
    }
    int numkeys = 0;
    const unsigned char* state = readKeyboardState(numkeys);
    if (!state || numkeys <= 76) return false;
    const bool down = state[76] != 0;
    const bool edge = down && !wasDown;
    wasDown = down;
    return edge;
}

// F5 键按下沿（SDL_SCANCODE_F5 = 62；预览切换）
bool App::SdlApi::pollF5Key() {
    static bool wasDown = false;
    if (!useSyntheticKeyboard && mainWindow && getKeyboardFocus && getKeyboardFocus() != mainWindow) {
        wasDown = false;
        return false;
    }
    int numkeys = 0;
    const unsigned char* state = readKeyboardState(numkeys);
    if (!state || numkeys <= 62) return false;
    const bool down = state[62] != 0;
    const bool edge = down && !wasDown;
    wasDown = down;
    return edge;
}

// Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z 按下沿（F2.5 撤销/重做快捷键；每帧调一次保持边沿状态）
// 修饰键口径与引擎 EditBox::handleUndoRedoKey 对齐：需 Ctrl、排除 Alt/Gui；Shift+Y 不绑定；
// 按物理 Z/Y 键沿判定，避免按住 Z 时切换 Shift 误触发。
bool App::SdlApi::pollUndoKey() {
    static bool wasZDown = false;
    if (!useSyntheticKeyboard && mainWindow && getKeyboardFocus && getKeyboardFocus() != mainWindow) {
        wasZDown = false;
        return false;
    }
    int numkeys = 0;
    const unsigned char* state = readKeyboardState(numkeys);
    if (!state || numkeys <= 231) return false;
    const bool ctrl = state[224] != 0 || state[228] != 0;   // LCTRL/RCTRL
    const bool shift = state[225] != 0 || state[229] != 0;  // LSHIFT/RSHIFT
    const bool alt = state[226] != 0 || state[230] != 0;    // LALT/RALT
    const bool gui = state[227] != 0 || state[231] != 0;    // LGUI/RGUI
    const bool zDown = state[29] != 0;                      // SDL_SCANCODE_Z=29
    const bool edge = zDown && !wasZDown && ctrl && !shift && !alt && !gui;
    wasZDown = zDown;
    return edge;
}

bool App::SdlApi::pollJsonKey() {
    static bool wasDown = false;
    if (!useSyntheticKeyboard && mainWindow && getKeyboardFocus && getKeyboardFocus() != mainWindow) {
        wasDown = false;
        return false;
    }
    int numkeys = 0;
    const unsigned char* state = readKeyboardState(numkeys);
    if (!state || numkeys <= 13) return false;
    const bool ctrl = numkeys > 228 && (state[224] != 0 || state[228] != 0);   // LCTRL/RCTRL
    const bool down = ctrl && state[13] != 0;   // SDL_SCANCODE_J=13
    const bool edge = down && !wasDown;
    wasDown = down;
    return edge;
}

bool App::SdlApi::pollRedoKey() {
    static bool wasYDown = false;
    static bool wasZDown = false;
    if (!useSyntheticKeyboard && mainWindow && getKeyboardFocus && getKeyboardFocus() != mainWindow) {
        wasYDown = false;
        wasZDown = false;
        return false;
    }
    int numkeys = 0;
    const unsigned char* state = readKeyboardState(numkeys);
    if (!state || numkeys <= 231) return false;
    const bool ctrl = state[224] != 0 || state[228] != 0;   // LCTRL/RCTRL
    const bool shift = state[225] != 0 || state[229] != 0;  // LSHIFT/RSHIFT
    const bool alt = state[226] != 0 || state[230] != 0;    // LALT/RALT
    const bool gui = state[227] != 0 || state[231] != 0;    // LGUI/RGUI
    const bool yDown = state[28] != 0;                      // SDL_SCANCODE_Y=28
    const bool zDown = state[29] != 0;                      // SDL_SCANCODE_Z=29
    const bool yEdge = yDown && !wasYDown && ctrl && !shift && !alt && !gui;
    const bool shiftZEdge = zDown && !wasZDown && ctrl && shift && !alt && !gui;
    wasYDown = yDown;
    wasZDown = zDown;
    return yEdge || shiftZEdge;
}

// 右键按下沿（P0-105：控件树上下文菜单）+ 窗口坐标
bool App::SdlApi::pollRight(float& x, float& y) {
    static bool wasDown = false;
    if (!getMouseState) return false;
    if (mainWindow && getMouseFocus && getMouseFocus() != mainWindow) {
        x = -100000.0f; y = -100000.0f;
        wasDown = false;
        return false;
    }
    float mx = 0, my = 0;
    const unsigned buttons = getMouseState(&mx, &my);
    x = mx; y = my;
    const bool down = (buttons & 0x04u) != 0;   // SDL_BUTTON_RMASK
    const bool edge = down && !wasDown;
    wasDown = down;
    return edge;
}

// 中键状态 + 窗口坐标（画布平移）
bool App::SdlApi::pollMiddle(float& x, float& y) {
    if (!getMouseState) return false;
    if (mainWindow && getMouseFocus && getMouseFocus() != mainWindow) {
        x = -100000.0f; y = -100000.0f;
        return false;
    }
    float mx = 0, my = 0;
    unsigned buttons = getMouseState(&mx, &my);
    x = mx; y = my;
    return (buttons & 0x02u) != 0;   // SDL_BUTTON_MMASK（中键；0x04 是右键）
}

// 空格按住态（SDL_SCANCODE_SPACE = 44；空格+左键拖拽平移）
bool App::SdlApi::pollSpace() {
    int numkeys = 0;
    const unsigned char* state = readKeyboardState(numkeys);
    if (!state || numkeys <= 44) return false;
    return state[44] != 0;
}

// Ctrl 按住态（SDL_SCANCODE_LCTRL = 224 / RCTRL = 228；多选修饰键）
bool App::SdlApi::pollCtrl() {
    int numkeys = 0;
    const unsigned char* state = readKeyboardState(numkeys);
    if (!state || numkeys <= 228) return false;
    return state[224] != 0 || state[228] != 0;
}

// Shift 按住态（SDL_SCANCODE_LSHIFT = 225 / RSHIFT = 229；组件实例角手柄自由非等比）
bool App::SdlApi::pollShift() {
    int numkeys = 0;
    const unsigned char* state = readKeyboardState(numkeys);
    if (!state || numkeys <= 229) return false;
    return state[225] != 0 || state[229] != 0;
}

void App::SdlApi::unload() {
#ifdef _WIN32
    if (dll) FreeLibrary((HMODULE)dll);
#else
    if (dll) dlclose(dll);
#endif
    dll = nullptr;
    loaded = false;
}

void* App::SdlApi::windowHandle() {
    if (mainWin) return mainWin;   // 主窗口固定（预览等多实例窗口创建后 [0] 可能变化）
    int count = 0;
    void* arr = getWindows ? getWindows(&count) : nullptr;
    if (count > 0 && arr && ((void**)arr)[0]) return ((void**)arr)[0];
    return nullptr;
}

// 窗口尺寸变化 → root.SetRect(0,0,w,h)。
// root 为 v-flow 布局容器（menuBar/middleArea/statusBar）：menu-bar/status-bar 挂入 v-flow
// 时自动切换手动定位参与布局引擎重排；middleArea 内 h-flow + splitter(引擎模式) 由引擎
// 整链重排（面板 + splitter 链式移动，无需应用侧手动同步 splitter 位置）。
void App::syncRootToWindow() {
    if (!m_sdl.loaded || !m_sdl.getWindowSize || !m_ui) return;
    void* win = m_sdl.windowHandle();
    if (!win) return;
    int w = 0, h = 0;
    m_sdl.getWindowSize(win, &w, &h);
    if (w <= 0 || h <= 0) return;
    if (w == m_lastWinW && h == m_lastWinH) return;

    auto root = m_ui->FindControl("root");
    if (root.IsValid()) {
        root.SetRect(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h));
        std::printf("[App] window resized to %dx%d, root->SetRect\n", w, h);
    }

    // 普通态持续记录最新客户区尺寸；最大化/最小化不覆盖正常尺寸。
    if (m_sdl.getWindowFlags) {
        const unsigned long long flags = m_sdl.getWindowFlags(win);
        const bool maximized = (flags & kSdlWindowMaximizedFlag) != 0;
        const bool minimized = (flags & kSdlWindowMinimizedFlag) != 0;
        if (!maximized && !minimized && w <= kMaxSavedWindowSide && h <= kMaxSavedWindowSide) {
            m_windowW = w;
            m_windowH = h;
        }
    }
    m_lastWinW = w;
    m_lastWinH = h;
}

// 当前主窗口所在显示器的可用工作区：窗口显示器不可用时回退主显示器；
// 可用区查询失败时回退 display bounds。
bool App::queryUsableDisplayBounds(int& x, int& y, int& w, int& h) const {
    x = 0;
    y = 0;
    w = 0;
    h = 0;
    if (!m_sdl.loaded) return false;
    unsigned display = 0;
    if (m_sdl.getDisplayForWindow && m_sdl.mainWindow)
        display = m_sdl.getDisplayForWindow(m_sdl.mainWindow);
    if (!display && m_sdl.getPrimaryDisplay) display = m_sdl.getPrimaryDisplay();
    if (!display) return false;
    SdlApi::SdlRect r{};
    if (m_sdl.getDisplayUsableBounds && m_sdl.getDisplayUsableBounds(display, &r) &&
        r.w > 0 && r.h > 0) {
        x = r.x;
        y = r.y;
        w = r.w;
        h = r.h;
        return true;
    }
    r = SdlApi::SdlRect{};
    if (m_sdl.getDisplayBounds && m_sdl.getDisplayBounds(display, &r) &&
        r.w > 0 && r.h > 0) {
        x = r.x;
        y = r.y;
        w = r.w;
        h = r.h;
        return true;
    }
    return false;
}

// 启动窗口几何：恢复上次正常尺寸；若尺寸超过当前屏幕可用区或上次为最大化，则最大化。
void App::applyStartupWindowGeometry() {
    if (!m_sdl.loaded || !m_sdl.getWindowSize || !m_sdl.mainWindow) return;
    int curW = 0, curH = 0;
    if (!m_sdl.getWindowSize(m_sdl.mainWindow, &curW, &curH) || curW <= 0 || curH <= 0) return;
    const int savedW = m_windowW;
    const int savedH = m_windowH;
    const bool savedMax = m_windowMaximized;
    int normalW = (savedW > 0 ? savedW : curW);
    int normalH = (savedH > 0 ? savedH : curH);
    if (normalW < kMinWindowWidth) normalW = kMinWindowWidth;
    if (normalH < kMinWindowHeight) normalH = kMinWindowHeight;
    int availX = 0, availY = 0, availW = 0, availH = 0;
    const bool haveBounds = queryUsableDisplayBounds(availX, availY, availW, availH);
    int borderT = 0, borderL = 0, borderB = 0, borderR = 0;
    if (haveBounds && m_sdl.getWindowBordersSize)
        m_sdl.getWindowBordersSize(m_sdl.mainWindow, &borderT, &borderL, &borderB, &borderR);
    const int maxClientW = (availW - borderL - borderR > 0) ? availW - borderL - borderR : availW;
    const int maxClientH = (availH - borderT - borderB > 0) ? availH - borderT - borderB : availH;
    bool wantMax = savedMax;
    if (haveBounds) {
        if (normalW > maxClientW || normalH > maxClientH) {
            wantMax = true;
            if (normalW > maxClientW) normalW = maxClientW;
            if (normalH > maxClientH) normalH = maxClientH;
        }
    } else {
        // 无法查询显示器尺寸：保留创建/运行期已收口尺寸，不反向放大到超大保存值。
        if (normalW > curW) normalW = curW;
        if (normalH > curH) normalH = curH;
    }
    bool resized = false;
    if (normalW != curW || normalH != curH) {
        if (m_sdl.setWindowSize &&
            m_sdl.setWindowSize(m_sdl.mainWindow, normalW, normalH)) {
            resized = true;
        }
    }
    if (haveBounds && m_sdl.setWindowPosition && (resized || wantMax)) {
        // 调整尺寸或即将最大化前居中到当前显示器可用区（计入窗口边框），
        // 避免取消最大化后窗口标题栏/边框/内容落出屏幕。
        const int outerW = normalW + borderL + borderR;
        const int outerH = normalH + borderT + borderB;
        const int px = availX + (availW > outerW ? (availW - outerW) / 2 : 0) + borderL;
        const int py = availY + (availH > outerH ? (availH - outerH) / 2 : 0) + borderT;
        m_sdl.setWindowPosition(m_sdl.mainWindow, px, py);
    }
    if (wantMax && m_sdl.maximizeWindow) m_sdl.maximizeWindow(m_sdl.mainWindow);
    m_windowW = normalW;
    m_windowH = normalH;
    m_windowMaximized = wantMax;
    std::printf("[App] startup window saved=%dx%d max=%d usable=%dx%d normal=%dx%d -> maximize=%d\n",
                savedW, savedH, savedMax ? 1 : 0, availW, availH, normalW, normalH,
                wantMax ? 1 : 0);
}

// 退出保存：最大化时保留上次正常尺寸并记录最大化；普通态记录当前客户区尺寸。
void App::captureWindowGeometry() {
    if (!m_sdl.loaded || !m_sdl.mainWindow) return;
    if (!m_sdl.getWindowFlags) return;   // 无法判定窗口形态时不改写已有正常尺寸/最大化记录
    const unsigned long long flags = m_sdl.getWindowFlags(m_sdl.mainWindow);
    const bool maximized = (flags & kSdlWindowMaximizedFlag) != 0;
    const bool minimized = (flags & kSdlWindowMinimizedFlag) != 0;
    m_windowMaximized = maximized;
    if (!maximized && !minimized && m_sdl.getWindowSize) {
        int w = 0, h = 0;
        if (m_sdl.getWindowSize(m_sdl.mainWindow, &w, &h) && w > 0 && h > 0 &&
            w <= kMaxSavedWindowSide && h <= kMaxSavedWindowSide) {
            m_windowW = w;
            m_windowH = h;
        }
    }
}

void App::emitStartupProgress(const char* phase, int progress) const {
    if (!m_startupProgressStdio && m_startupProgressFile.empty()) return;
    char line[256] = {0};
    std::snprintf(line, sizeof(line),
                  "[StartupProgress] {\"phase\":\"%s\",\"progress\":%d}\n",
                  phase, progress);
    if (!m_startupProgressFile.empty()) {
        std::ofstream f(std::filesystem::u8path(m_startupProgressFile),
                        std::ios::app | std::ios::binary);
        if (f) { f << line; f.flush(); }
    }
    if (m_startupProgressStdio) {
        std::fputs(line, stdout);
        std::fflush(stdout);
    }
}

void App::enableLogFile(const char* header) {
#ifdef _WIN32
    const std::string path = exeRelative("designer.log");
    if (LogFile::openAppend(path, header, LogFile::kDesignerMaxBytes)) {
        m_logFilePath = path;
    }
#else
    (void)header;
#endif
}

// Launcher 启动：ready 前把 Console 输出切到 designer.log 并脱离 Console。
// Launcher 随后可立即退出，不驻留；Designer 运行期日志也不再影响 shell 提示符。
void App::detachConsoleToLog() {
#ifdef _WIN32
    enableLogFile("CornerstoneDesigner console detached");
    FreeConsole();
#endif
}

bool App::init() {
    // 设置需在窗口创建前加载（窗口尺寸/最大化状态参与初始窗口几何）
    loadSettings();   // 对话框记忆目录（exe 同目录 designer_settings.json）
    if (m_autoModeHint) {
        // 自动化回归使用确定性窗口基线，不受用户保存的尺寸/最大化状态影响
        m_windowW = kDefaultWindowWidth;
        m_windowH = kDefaultWindowHeight;
        m_windowMaximized = false;
    } else {
        if (m_windowW <= 0) m_windowW = kDefaultWindowWidth;
        if (m_windowH <= 0) m_windowH = kDefaultWindowHeight;
    }
    int initW = m_windowW;
    int initH = m_windowH;
#ifdef _WIN32
    // 创建期先按主显示器工作区收口，避免超大恢复尺寸创建过大的离屏缓冲；
    // 实际最大化判定随后按窗口所在显示器可用工作区执行。
    // auto 回归模式不按工作区收口，保持确定性窗口基线（即使主机可用区较小）。
    if (!m_autoModeHint) {
        RECT workArea{};
        if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0)) {
            const int workW = static_cast<int>(workArea.right - workArea.left);
            const int workH = static_cast<int>(workArea.bottom - workArea.top);
            if (workW > 0 && workH > 0) {
                if (initW > workW) initW = workW;
                if (initH > workH) initH = workH;
            }
        }
    }
#endif
    m_ui = UICornerstone::UICornerstone::Create(
        UICornerstone::UICornerstone::Config{}
            .WithBackend("sdl3")
            .WithResourceRoot(exeRelative("assets"))
            .WithWindow("CornerstoneDesigner", initW, initH)
            .WithWindowFlags(UIWindowFlags::Resizable |
                             (m_startupHidden ? UIWindowFlags::Hidden : 0u)));
    if (!m_ui) {
        std::printf("[App] Create failed\n");
        return false;
    }
    emitStartupProgress("init", 5);
    if (m_startupHidden && !m_ui->SetWindowVisible(false)) {
        std::printf("[App] startup-hidden failed; main window remains visible\n");
    }
    // 动作注册必须先于布局解析：引擎在 LoadLayout 解析期将 instance->actions 注入
    // parser handlers 绑定菜单项 onClick——先解析后注册会导致所有菜单项无回调（静默失效）
    Palette::SetLight(m_designerTheme == "light");
    registerActions();
    emitStartupProgress("layout_start", 20);
    if (!loadSkeleton()) {
        std::printf("[App] LoadLayout failed: %s\n", m_lastError.c_str());
        emitStartupProgress("error", 0);
        return false;
    }
    emitStartupProgress("layout_done", 75);
    m_sdl.load();
    if (!m_sdl.loaded) {
        std::printf("[App] SDL3.dll 未解析（窗口 resize 同步降级）\n");
    }
    // P0-100：OS 文件拖入（资源管理器 → 窗口）——泵内仅轻量记录（接入约定：重活延后）
    m_ui->SetDropFileCallback([this](const std::string& path, float, float, int) {
        if (m_pendingDropPath.empty()) m_pendingDropPath = path;   // 多文件取首个
    });
    // 焦点守卫主窗 = 设计器自身 SDL 枚举的首窗（SDL_Window*）。
    // 注：引擎 binding 的 GetNativeWindowHandle() 返回的不是 SDL_Window*（与 SDL_GetMouseFocus
    // 的指针空间不一致），曾致守卫恒阻塞——设计器 SDL 全部输入失效（工具拖放/页签拖动死、假框选消失）。
    m_sdl.mainWindow = m_sdl.windowHandle();
    if (!m_autoModeHint) applyStartupWindowGeometry();
    setupCanvas();
    emitStartupProgress("canvas", 80);
    setupTreeContextMenu();   // P0-105：控件树右键菜单
    bindToolbar();
    if (m_canvas) {
        m_canvas->SetMouseSource([this](float& x, float& y) { return m_sdl.pollMouse(x, y); });
        m_canvas->SetKeySource([this] { return m_sdl.pollDeleteKey(); });
        m_canvas->SetCtrlSource([this] { return m_sdl.pollCtrl(); });   // P2 多选修饰键
        m_canvas->SetShiftSource([this] { return m_sdl.pollShift(); }); // 组件角手柄比例锁/右键自由
        m_canvas->SetMiddleSource([this](float& x, float& y) { return m_sdl.pollMiddle(x, y); });
        m_canvas->SetSpaceSource([this] { return m_sdl.pollSpace(); });
        m_canvas->SetZoomChangedFn([this] { syncZoomCombo(); });   // 缩放变化（含滚轮）同步档位
        m_canvas->SetDirtyChangedFn([this] {                       // F5.4：编辑→窗口标题 *
            if (!m_dirty) { m_dirty = true; updateWindowTitle(); }
        });
        m_canvas->SetSourceDirtyChangedFn([this] { updateWindowTitle(); });
        m_canvas->SetCanvasTree(m_ui->FindControl("tvTree"));
        m_canvas->SetStatusTarget(m_ui->FindControl("statusBar"));   // P1-b 放置目标提示
        m_canvas->SetPropertyPanel(m_ui->FindControl("propertyPanel"));   // Delete 归属判定
        m_canvas->LoadSchema(exeRelative("schema/declarative-ui.schema.json"));
        m_canvas->LoadPartTypes(exeRelative("schema/part-types.json"));
        m_canvas->SetDynamicPropsContainer(m_ui->FindControl("propDynamic"));
        // 滚轮双订阅：动态区内 propDynamic 消费；面板其他区域由 tabProperty 兜底
        // （最近订阅者语义——内层无订阅 Panel 透传，修复后由本层消费）
        m_ui->FindControl("tabProperty").SetCallback(
            PropertyNames::kEventMouseWheel, [this](const Event& e) {
                m_canvas->ScrollDynamicBy(e.GetValueChanged());
            });
        m_canvas->SetToolboxTree(m_ui->FindControl("tvToolbox"));
        // 资源面板：列表 + 插入/修改/删除按钮（弹窗收集名称 + 系统目录对话框选路径）
        m_canvas->SetResourcePanel(m_ui->FindControl("lvResource"));
        if (auto b = m_ui->FindControl("btnResInsert"); b.IsValid())
            b.SetCallback(PropertyNames::kEventClick,
                          [this](const Event&) { openResourceDialog(false); });
        if (auto b = m_ui->FindControl("btnResEdit"); b.IsValid())
            b.SetCallback(PropertyNames::kEventClick,
                          [this](const Event&) { openResourceDialog(true); });
        if (auto b = m_ui->FindControl("btnResRemove"); b.IsValid())
            b.SetCallback(PropertyNames::kEventClick,
                          [this](const Event&) { if (m_canvas) m_canvas->RemoveSelectedResourceProvider(); });
        m_canvas->SetEventPanel(m_ui->FindControl("ev_type"),
                                m_ui->FindControl("ev_handler"),
                                m_ui->FindControl("ev_suggest"),
                                m_ui->FindControl("ev_add"),
                                m_ui->FindControl("ev_err"),
                                m_ui->FindControl("tabEvent"));
        if (auto pt = m_ui->FindControl("propertyTabs"); pt.IsValid())
            pt.SetCallback(PropertyNames::kEventTabChanged, [this](const Event& e) {
                if (m_canvas) m_canvas->SetEventPanelVisible(e.GetTabChangedIndex() == 1);
            });
        m_canvas->SetPropertyControls(m_ui->FindControl("prop_x"),
                                      m_ui->FindControl("prop_y"),
                                      m_ui->FindControl("prop_w"),
                                      m_ui->FindControl("prop_h"),
                                      m_ui->FindControl("prop_caption"),
                                      m_ui->FindControl("prop_color"),
                                      m_ui->FindControl("prop_visible"),
                                      m_ui->FindControl("prop_enabled"));
        if (auto b = m_ui->FindControl("propSlots"); b.IsValid())
            b.SetCallback(PropertyNames::kEventClick,
                          [this](const Event&) { if (m_canvas) m_canvas->ShowSlotManagerDialog(); });
        if (auto b = m_ui->FindControl("propReset"); b.IsValid())
            b.SetCallback(PropertyNames::kEventClick,
                          [this](const Event&) { if (m_canvas) m_canvas->ResetSelectedDefaults(); });
    }

    // 捕获主窗口句柄并按初始/恢复后的窗口尺寸同步 root（最大化可能在下一帧才反映到 SDL 尺寸）
    if (m_sdl.loaded && m_sdl.getWindowSize) {
        void* win = m_sdl.windowHandle();
        if (win) {
            m_sdl.mainWin = win;
            m_lastWinW = 0;
            m_lastWinH = 0;
            syncRootToWindow();
        }
    }
    // 设计 21 阶段 2：子类化主窗口 WndProc 拦截 WM_CLOSE（设置宿主标志，下一帧统一处理退出请求）
    AppMainWindowHook::install(*this);
    // F5.4：最近文件菜单回填 + 窗口标题（项目名 + 未保存 *）
    emitStartupProgress("recent", 85);
    refreshRecentMenu();
    emitStartupProgress("theme_start", 90);
    if (!applyDesignerTheme()) {
        if (m_designerTheme != "dark") {
            std::printf("[Theme] designer theme fallback to dark\n");
            m_designerTheme = "dark";
            applyDesignerTheme();
        }
    }
    emitStartupProgress("theme_done", 95);
    updateWindowTitle();
    if (m_startupHidden) {
        if (!m_ui->SetWindowVisible(true)) {
            std::printf("[App] startup show failed; window may remain hidden\n");
        }
        m_startupBringFrontPending = true;
    }
    if (m_detachConsoleAfterReady) detachConsoleToLog();
    emitStartupProgress("ready", 100);
    return true;
}

// 文件系统路径（UTF-8 → path；超长路径 \\?\ 前缀规避 Windows MAX_PATH——与 CanvasPane::utf8Path 同口径）
static std::filesystem::path appFsPath(const std::string& s) {
    std::filesystem::path p = std::filesystem::u8path(s);
#ifdef _WIN32
    if (p.wstring().size() > 250) {
        std::wstring ws = std::filesystem::absolute(p).lexically_normal().wstring();
        if (ws.rfind(L"\\\\?\\", 0) != 0) {
            if (ws.rfind(L"\\\\", 0) == 0)
                ws = L"\\\\?\\UNC\\" + ws.substr(2);
            else
                ws = L"\\\\?\\" + ws;
        }
        return std::filesystem::path(ws);
    }
#endif
    return p;
}

// F5.4：菜单标题路径压缩——超长路径保留"…\尾部目录段\文件名"（显示宽度预算内；CJK 按 2 计）。
// 点击仍打开完整路径（caption 仅显示用；完整路径持久化于 designer_settings.json）。
static std::string compactPathForMenu(const std::string& p) {
    constexpr size_t kBudget = 128;  // 显示宽度预算（P0-99 钳制落地后放宽：翻转/收边不出屏）
    auto textWidth = [](const std::string& s) {
        size_t w = 0;
        for (size_t i = 0; i < s.size();) {
            const unsigned char c = (unsigned char)s[i];
            if (c < 0x80) { w += 1; i += 1; }
            else if ((c >> 5) == 0x6) { w += 2; i += 2; }
            else if ((c >> 4) == 0xE) { w += 2; i += 3; }
            else { w += 2; i += 4; }
        }
        return w;
    };
    if (textWidth(p) <= kBudget) return p;
    const size_t budget = kBudget - 2;   // 预留"…"（宽度 2）
    size_t start = p.size();
    size_t acc = 0;
    while (start > 0) {
        const size_t sep = p.rfind('\\', start - 1);
        const size_t segStart = (sep == std::string::npos) ? 0 : sep;
        const size_t segW = textWidth(p.substr(segStart, start - segStart));
        if (acc + segW > budget) break;
        acc += segW;
        start = segStart;
        if (sep == std::string::npos) break;
    }
    if (start == 0) return p;            // 整路径恰好放下（理论不达）
    if (start == p.size()) {             // 文件名本身超预算 → 按宽度硬截尾
        size_t i = p.size();
        size_t acc2 = 0;
        while (i > 0) {
            size_t j = i - 1;
            while (j > 0 && ((unsigned char)p[j] & 0xC0) == 0x80) --j;
            const size_t cw = textWidth(p.substr(j, i - j));
            if (acc2 + cw > budget) break;
            acc2 += cw;
            i = j;
        }
        return "\xE2\x80\xA6" + p.substr(i);   // "…" + 尾段
    }
    return "\xE2\x80\xA6" + p.substr(start);
}

// 最近文件路径规范化：Windows 路径的 '/' 与 '\' 等价，统一为 '\' 后再比较/去重。
// 保留原始相对/绝对形态（不解析、不访问文件系统）；菜单显示与打开用规范路径。
static std::string canonicalRecentPath(std::string path) {
    for (char& c : path) {
        if (c == '/') c = '\\';
    }
    return path;
}

// 设计器自身 UI 主题：与项目 theme 分离，避免影响用户布局/预览。
// 文件缺失/非法时仅诊断，不阻塞启动；菜单“视图→重新加载设计器主题”可热重载。
bool App::applyDesignerTheme() {
    if (!m_ui) return false;
    const bool light = (m_designerTheme == "light");
    const std::string path = exeRelative(light ? "designer_theme_light.json" : "designer_theme.json");
    std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
    if (!f) {
        std::printf("[Theme] designer theme not found: %s\n", path.c_str());
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(f)),
                           std::istreambuf_iterator<char>());
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        std::printf("[Theme] designer theme invalid JSON: %s\n", path.c_str());
        return false;
    }
    if (!m_ui->ApplyTheme(text)) {
        std::printf("[Theme] ApplyTheme failed: %s\n", m_ui->GetLastError().c_str());
        return false;
    }
    Palette::SetLight(light);
    if (m_canvas) m_canvas->OnDesignerThemeChanged();
    std::printf("[Theme] designer UI theme applied (%s): %s\n", light ? "light" : "dark", path.c_str());
    return true;
}

bool App::loadSkeleton() {
    if (!m_ui->LoadLayoutFromFile(exeRelative("main_layout.json"))) {
        m_lastError = m_ui->GetLastError();
        return false;
    }
    return true;
}

// 系统目录选择（导出代码等）——宽字符 → UTF-8；取消返回空串
// 旧 SDK 头未暴露 BFFM 常量时兜底（值取自 Win32 文档）
#ifndef BFFM_INITIALIZER
#define BFFM_INITIALIZER 1
#endif
#ifndef BFFM_SETSELECTIONW
#define BFFM_SETSELECTIONW (WM_USER + 103)
#endif

// SHBrowseForFolderW 初始定位回调（BFFM_INITIALIZER 时按 lParam 选中目录）
static int CALLBACK browseInitProc(HWND hwnd, UINT msg, LPARAM lp, LPARAM data) {
    (void)lp;
    if (msg == BFFM_INITIALIZER && data)
        SendMessageW(hwnd, BFFM_SETSELECTIONW, TRUE, data);
    return 0;
}

static std::string pickFolderDialog(const wchar_t* title, const std::string& initDir) {
    std::wstring wInit;
    if (!initDir.empty() && std::filesystem::exists(std::filesystem::u8path(initDir)))
        wInit = utf8ToWide(initDir);
    BROWSEINFOW bi{};
    bi.hwndOwner = GetActiveWindow();
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    if (!wInit.empty()) {
        bi.lpfn = browseInitProc;
        bi.lParam = (LPARAM)wInit.c_str();
    }
    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return "";
    wchar_t wpath[MAX_PATH] = L"";
    SHGetPathFromIDListW(pidl, wpath);
    ILFree(pidl);
    const int len = WideCharToMultiByte(CP_UTF8, 0, wpath, -1, nullptr, 0, nullptr, nullptr);
    std::string out(len > 0 ? (size_t)(len - 1) : 0, '\0');
    if (len > 0)
        WideCharToMultiByte(CP_UTF8, 0, wpath, -1, out.data(), len, nullptr, nullptr);
    return out;
}

// 对话框记忆目录：settings 读写（exe 同目录 designer_settings.json；容错——缺失/损坏即空）
void App::loadSettings() {
    std::ifstream f(std::filesystem::u8path(exeRelative(kSettingsFileName)), std::ios::binary);
    if (!f) return;
    const nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
    if (!j.is_object()) return;
    if (j.contains("lastFileDir") && j["lastFileDir"].is_string())
        m_lastFileDir = j["lastFileDir"].get<std::string>();
    if (j.contains("lastFolderDir") && j["lastFolderDir"].is_string())
        m_lastFolderDir = j["lastFolderDir"].get<std::string>();
    if (!m_autoSettingsGuard && j.contains("designerTheme") && j["designerTheme"].is_string()) {
        const std::string dt = j["designerTheme"].get<std::string>();
        if (dt == "light" || dt == "dark") m_designerTheme = dt;
    }
    if (j.contains("windowWidth") && j["windowWidth"].is_number_integer()) {
        const long long v = j["windowWidth"].get<long long>();
        if (v > 0 && v <= kMaxSavedWindowSide) m_windowW = static_cast<int>(v);
    }
    if (j.contains("windowHeight") && j["windowHeight"].is_number_integer()) {
        const long long v = j["windowHeight"].get<long long>();
        if (v > 0 && v <= kMaxSavedWindowSide) m_windowH = static_cast<int>(v);
    }
    if (j.contains("windowMaximized") && j["windowMaximized"].is_boolean())
        m_windowMaximized = j["windowMaximized"].get<bool>();
    if (j.contains("codeEditor") && j["codeEditor"].is_object()) {
        const nlohmann::json& eo = j["codeEditor"];
        if (eo.contains("font") && eo["font"].is_string()) m_codeEditorOptions.fontName = eo["font"].get<std::string>();
        if (eo.contains("fontSize") && eo["fontSize"].is_number_integer())
            m_codeEditorOptions.fontSize = eo["fontSize"].get<int>();
        if (eo.contains("lineHeight") && eo["lineHeight"].is_number_integer())
            m_codeEditorOptions.lineHeight = eo["lineHeight"].get<int>();
        if (eo.contains("showLineNumbers") && eo["showLineNumbers"].is_boolean())
            m_codeEditorOptions.showLineNumbers = eo["showLineNumbers"].get<bool>();
        if (eo.contains("currentLineHighlight") && eo["currentLineHighlight"].is_boolean())
            m_codeEditorOptions.currentLineHighlight = eo["currentLineHighlight"].get<bool>();
        if (eo.contains("tabWidth") && eo["tabWidth"].is_number_integer()) {
            const int tw = eo["tabWidth"].get<int>();
            if (tw >= CodeEditorOptions::kMinTabWidth && tw <= CodeEditorOptions::kMaxTabWidth)
                m_codeEditorOptions.tabWidth = tw;
        }
    }
    m_recentFiles.clear();
    if (j.contains("recentFiles") && j["recentFiles"].is_array()) {
        for (const auto& raw : j["recentFiles"]) {
            if (!raw.is_string()) continue;
            if (m_recentFiles.size() >= 10) break;
            const std::string& value = raw.get_ref<const std::string&>();
            if (value.empty()) continue;
            const std::string p = canonicalRecentPath(value);
            if (std::find(m_recentFiles.begin(), m_recentFiles.end(), p) != m_recentFiles.end())
                continue;   // 旧设置里 '/' 与 '\' 变体只保留最前一条
            m_recentFiles.push_back(p);
        }
    }
    // 启动清理：已删除/不可达路径不保留（用户报障：资源管理器删除后仍留在列表）
    // 注：exists 走 appFsPath（\\?\ 前缀）——超长路径（>260）不再被误判为失效 ✗
    m_recentFiles.erase(
        std::remove_if(m_recentFiles.begin(), m_recentFiles.end(),
                       [](const std::string& p) {
                           return !std::filesystem::exists(appFsPath(p));
                       }),
        m_recentFiles.end());
}

void App::saveSettings() const {
    if (m_autoSettingsWriteBlocked) return;
    nlohmann::json j;
    j["lastFileDir"] = m_lastFileDir;
    j["lastFolderDir"] = m_lastFolderDir;
    j["designerTheme"] = m_autoSettingsGuard ? m_autoOriginalDesignerTheme : m_designerTheme;
    j["windowWidth"] = m_windowW;
    j["windowHeight"] = m_windowH;
    j["windowMaximized"] = m_windowMaximized;
    j["recentFiles"] = m_recentFiles;   // F5.4 最近文件（≤10）
    j["codeEditor"] = {
        { "font", m_codeEditorOptions.fontName },
        { "fontSize", m_codeEditorOptions.fontSize },
        { "lineHeight", m_codeEditorOptions.lineHeight },
        { "showLineNumbers", m_codeEditorOptions.showLineNumbers },
        { "currentLineHighlight", m_codeEditorOptions.currentLineHighlight },
        { "tabWidth", m_codeEditorOptions.tabWidth }
    };
    std::ofstream f(std::filesystem::u8path(exeRelative(kSettingsFileName)), std::ios::binary);
    if (f) f << j.dump(2);
}

// F5.4：最近文件记录（去重提升到顶 + 上限 10；persist=false 供自测免写盘）
// 路径分隔符统一为 '\'（'/' 与 '\' 视为同一路径），避免同一文件保留两条记录。
void App::recordRecentFile(const std::string& path, bool persist, bool deferRefresh) {
    if (path.empty()) return;
    const std::string canonical = canonicalRecentPath(path);
    m_recentFiles.erase(std::remove(m_recentFiles.begin(), m_recentFiles.end(), canonical),
                        m_recentFiles.end());
    m_recentFiles.insert(m_recentFiles.begin(), canonical);
    if (m_recentFiles.size() > 10) m_recentFiles.resize(10);
    if (!deferRefresh) refreshRecentMenu();
    if (persist) saveSettings();
}

// F5.4：动态重建"最近文件"子菜单（P0-98 已闭环——SetCallback("click") 对动态项生效 ✓）。
// 自持面板复用：RemoveItem 旧项 → AddItem 新项（零面板泄漏）；仅实际项、无预留空槽；
// 标题=压缩路径；点击=索引回调（即时打开）。主题由引擎菜单遍历/挂接继承自动同步。
void App::refreshRecentMenu() {
    if (!m_ui) return;
    auto item = m_ui->FindControl("recentMenu");
    if (!item.IsValid()) return;
    item.SetBool(PropertyNames::kEnabled, !m_recentFiles.empty());   // 空列表：整项置灰
    if (!m_recentPanel.IsValid()) {          // 首次：创建自持面板并挂上（替代布局空面板）
        m_recentPanel = m_ui->CreateMenuPanel();
        if (!m_recentPanel.IsValid()) return;
        m_ui->MenuItemSetSubMenu(item, m_recentPanel);
    }
    for (auto& c : m_recentItems)            // 移除旧项（面板复用——零泄漏）
        m_ui->MenuPanelRemoveItem(m_recentPanel, c);
    m_recentItems.clear();
    for (size_t i = 0; i < m_recentFiles.size() && i < 10; ++i) {
        Control mi = m_ui->CreateMenuItem(compactPathForMenu(m_recentFiles[i]), 0);
        if (!mi.IsValid()) continue;
        m_ui->MenuPanelAddItem(m_recentPanel, mi);
        mi.SetCallback(PropertyNames::kEventClick, [this, i](const Event&) {
            if (m_canvas) m_canvas->SuppressCanvasClickThisFrame();
            // 最近文件没有模态对话框缓冲：立即打开会与菜单关闭同帧，旧 Recent 面板可能闪一帧。
            m_pendingRecentOpen = (int)i;
            m_pendingRecentWait = 2;
        });
        m_recentItems.push_back(mi);
    }
    std::printf("[Recent] menu rebuilt: %zu item(s)\n", m_recentItems.size());
}

// F5.4：最近文件打开（失效路径清理 + 状态栏提示；成功后提升到顶）
void App::openRecentFile(size_t idx) {
    if (!m_canvas || idx >= m_recentFiles.size()) return;
    const std::string p = m_recentFiles[idx];
    if (!std::filesystem::exists(appFsPath(p))) {
        m_recentFiles.erase(m_recentFiles.begin() + static_cast<std::ptrdiff_t>(idx));
        refreshRecentMenu();
        saveSettings();
        m_canvas->SetStatusHint("文件不存在，已从最近列表移除");
        return;
    }
    if (!confirmDiscardSourceChanges("打开工程项目", true)) return;
    std::string ext;
    const size_t dot = p.find_last_of('.');
    if (dot != std::string::npos) ext = p.substr(dot);
    for (auto& ch : ext) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    bool ok = false;
    std::string err;
    if (ext == ".cdproj") {
        ok = m_canvas->OpenProjectDocument(p, err);
    } else {
        ok = m_canvas->OpenProject(p);
    }
    if (ok) {
        // 打开 Recent 时主菜单/子菜单仍在收尾：延迟重建 Recent 子菜单，避免面板闪动。
        recordRecentFile(p, true, true);
        m_pendingRecentRefresh = true;
        m_pendingRecentRefreshWait = 2;
        m_dirty = false;
        updateWindowTitle();
        presentCleanFrame();         // 打开后立即呈现新布局，避免旧菜单帧残留
    } else if (!err.empty()) {
        m_canvas->SetStatusHint(u8"打开失败：" + err);
    }
}

// 窗口标题（工程名/项目文件名 + 未保存 *；代码编辑器源文件未保存同样计入）
void App::updateWindowTitle() {
    std::string name = "未命名";
    if (m_canvas) {
        const std::string dn = m_canvas->ProjectDisplayName();
        if (!dn.empty()) name = dn;
        else if (!m_canvas->ProjectPath().empty())
            name = std::filesystem::u8path(m_canvas->ProjectPath()).filename().u8string();
    }
    const bool codeDirty = m_canvas && m_canvas->IsCodeEditorDirty();
    const std::string t = name + ((m_dirty || codeDirty) ? " *" : "") + " — CornerstoneDesigner";
    if (m_sdl.setWindowTitle && m_sdl.mainWindow) m_sdl.setWindowTitle(m_sdl.mainWindow, t.c_str());
}

void App::presentCleanFrame() {
    if (!m_ui) return;
    m_ui->Clear();
    m_ui->Render();
    if (m_canvas) m_canvas->RenderViewport();
    m_ui->RenderOverlays();
    m_ui->Present();
}

constexpr std::size_t kDialogPathBufferChars = 4096;
constexpr std::size_t kMultiFileDialogBufferChars = 64 * 1024;

static std::string ensureCompositeExt(std::string path, const char* ext) {
    const size_t slash = path.find_last_of("/\\");
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
        path += ext;
    } else if (dot + 1 == path.size()) {
        path.pop_back();
        path += ext;
    }
    return path;
}

std::string App::chooseFileDialog(bool save, const wchar_t* filter, const wchar_t* defExt,
                                 const wchar_t* title, const std::string& initialName) {
    wchar_t buf[kDialogPathBufferChars] = L"";   // 大缓冲：注册表启用长路径后对话框可返回超 MAX_PATH 路径
    if (!initialName.empty()) {
        const std::wstring wf = utf8ToWide(initialName);
        const size_t nCopy = (std::min)(wf.size(), kDialogPathBufferChars - 1);
        std::copy_n(wf.begin(), nCopy, buf);
        buf[nCopy] = L'\0';
    }
    std::wstring wInit;
    if (!m_lastFileDir.empty() &&
        std::filesystem::exists(appFsPath(m_lastFileDir)))
        wInit = utf8ToWide(m_lastFileDir);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = static_cast<DWORD>(kDialogPathBufferChars);
    ofn.lpstrDefExt = defExt;
    ofn.lpstrTitle = title;
    if (!wInit.empty()) ofn.lpstrInitialDir = wInit.c_str();
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR |
                (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    const BOOL ok = save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
    if (!ok) return "";
    const std::wstring wsel(buf);
    const size_t slash = wsel.find_last_of(L"/\\");
    if (slash != std::wstring::npos) {
        m_lastFileDir = wideToUtf8(wsel.substr(0, slash).c_str());
        saveSettings();
    }
    return wideToUtf8(buf);
}

std::vector<std::string> App::chooseFilesDialog(const wchar_t* filter, const wchar_t* title) {
    std::vector<std::string> out;
    std::vector<wchar_t> buf(kMultiFileDialogBufferChars, L'\0');   // 多选列表缓冲（长路径/多文件）
    std::wstring wInit;
    if (!m_lastFileDir.empty() &&
        std::filesystem::exists(appFsPath(m_lastFileDir)))
        wInit = utf8ToWide(m_lastFileDir);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrTitle = title;
    if (!wInit.empty()) ofn.lpstrInitialDir = wInit.c_str();
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR |
                OFN_ALLOWMULTISELECT | OFN_EXPLORER;
    if (!GetOpenFileNameW(&ofn)) return out;
    const wchar_t* p = buf.data();
    const std::wstring first = p;
    p += first.size() + 1;
    if (*p == L'\0') {
        out.push_back(wideToUtf8(first.c_str()));
        const size_t slash = first.find_last_of(L"/\\");
        if (slash != std::wstring::npos) {
            m_lastFileDir = wideToUtf8(first.substr(0, slash).c_str());
            saveSettings();
        }
        return out;
    }
    const std::wstring dir = first;
    while (*p != L'\0') {
        const std::wstring name = p;
        p += name.size() + 1;
        std::wstring full = dir;
        if (!full.empty() && full.back() != L'\\' && full.back() != L'/') full += L'\\';
        full += name;
        out.push_back(wideToUtf8(full.c_str()));
    }
    if (!dir.empty()) {
        m_lastFileDir = wideToUtf8(dir.c_str());
        saveSettings();
    }
    return out;
}

void App::registerActions() {
    // 全部 JSON 事件动作先注册为占位（未实现的动作给出提示），后续阶段逐一接线。
    auto placeholder = [this](Control ctl) {
        (void)ctl;
        std::printf("[App] action not implemented yet\n");
    };
    // 菜单浮层项点击包装。
    // P0-103 后引擎统一延迟菜单回调（帧起始 flush）；画布穿透抑制由主循环按
    // "菜单开启态帧起始快照"标记（见 run 循环）。
    // P0-104：执行动作前先呈现一帧干净画面——否则模态对话框（文件/目录对话框）关
    // 闭时 DWM 会露出"末次呈现帧"（即点击菜单项时菜单仍开启的旧画面 → 面板闪动 ✗）。
    auto guard = [this](std::function<void(Control)> fn) {
        return [this, fn](Control ctl) {
            presentCleanFrame();   // 干净帧（菜单已关闭）→ 模态关闭后不再露出旧菜单画面
            fn(ctl);
        };
    };
    // F5.4：最近文件项动作（骨架生成 onMenuRecentN——动作回调 ctl 上下文不可用，按索引直取）
    for (int i = 0; i < 10; ++i) {
        m_ui->RegisterAction("onMenuRecent" + std::to_string(i),
                             [this, i](Control) {
                                 m_pendingRecentOpen = i;
                                 m_pendingRecentWait = 2;
                             });
    }
    const char* actions[] = {
        "onMenuNew", "onMenuOpen", "onMenuSave", "onMenuSaveAs",
        "onMenuConvertProject", "onMenuCodeEditor",
        "onMenuImportJson", "onMenuExportJson",
        "onMenuExportReport", "onMenuExit",
        "onMenuUndo", "onMenuRedo", "onMenuCopy", "onMenuPaste", "onMenuDelete",
        "onMenuSlots",
        "onMenuEditJson", "onMenuTheme", "onMenuThemeJson",
        "onMenuThemeLight", "onMenuThemeDark", "onMenuThemeLoad",
        "onMenuThemeExportPkg",
        "onMenuCreateComponent", "onMenuEditComponent", "onMenuRenameComponent",
        "onMenuInstanceProps", "onMenuDeleteComponent",
        "onMenuImportComponentPkg", "onMenuExportSelectedComponentPkg",
        "onMenuExportAllComponentPkg", "onMenuGenerateComponentMap",
        "onMenuOptions",
        "onMenuFront", "onMenuBack", "onMenuMoveUp", "onMenuMoveDown",
        "onMenuZoom25", "onMenuZoom50", "onMenuZoom75", "onMenuZoom100",
        "onMenuZoom150", "onMenuZoom200",
        "onMenuToggleGrid", "onMenuToggleSnap", "onMenuPreview",
        "onMenuDesignerThemeDark", "onMenuDesignerThemeLight",
        "onMenuReloadDesignerTheme", "onMenuAbout",
    };
    static const wchar_t* kCsdFilter =
        L"CornerstoneDesigner 项目 (*.csd)\0*.csd\0所有文件 (*.*)\0*.*\0";
    static const wchar_t* kProjectOpenFilter =
        L"CornerstoneDesigner 工程 (*.cdproj)\0*.cdproj\0CornerstoneDesigner 旧项目 (*.csd)\0*.csd\0所有文件 (*.*)\0*.*\0";
    static const wchar_t* kJsonFilter =
        L"UICornerstone 布局 (*.json)\0*.json\0所有文件 (*.*)\0*.*\0";
    static const wchar_t* kThemeFilter =
        L"Cornerstone 主题包 (*.ctheme.json;*.json)\0*.ctheme.json;*.json\0主题 JSON (*.json)\0*.json\0所有文件 (*.*)\0*.*\0";
    static const wchar_t* kThemePackageSaveFilter =
        L"Cornerstone 主题包 (*.ctheme.json;*.json)\0*.ctheme.json;*.json\0所有文件 (*.*)\0*.*\0";
    static const wchar_t* kComponentPackageFilter =
        L"Cornerstone 组件包 (*.ccomp.json;*.json)\0*.ccomp.json;*.json\0所有文件 (*.*)\0*.*\0";
    static const wchar_t* kComponentPackageSaveFilter =
        L"Cornerstone 组件包 (*.ccomp.json;*.json)\0*.ccomp.json;*.json\0所有文件 (*.*)\0*.*\0";
    static const wchar_t* kComponentMapSaveFilter =
        L"Cornerstone 组件映射表 (*.ccompmap.json;*.json)\0*.ccompmap.json;*.json\0所有文件 (*.*)\0*.*\0";
    auto applyProjectTheme = [this](const std::string& path) {
        if (!m_canvas) return;
        if (!m_canvas->ApplyThemeFile(path)) {
            const std::string msg = m_canvas->StatusHintText();
            if (!msg.empty()) m_canvas->ShowMessageDialog(msg);
            return;
        }
        if (m_previewUi) {          // 预览已打开：重建预览以立即看到模板效果
            closePreviewWindow();
            openPreviewWindow();
        }
    };
    for (const char* name : actions) {
        if (std::string(name) == "onMenuExit") {
            m_ui->RegisterAction(name, guard([this](Control) { requestExit(); }));
        } else if (std::string(name) == "onMenuNew") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                if (!confirmDiscardSourceChanges("新建工程", true)) return;
                openProjectDialog(ProjectDialogMode::New);   // 必须选择 C/C++ 工程类型
            }));
        } else if (std::string(name) == "onMenuOpen") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                if (!confirmDiscardSourceChanges("打开工程/项目", true)) return;
                const std::string p = chooseFileDialog(false, kProjectOpenFilter, L"cdproj", L"打开工程/项目");
                if (p.empty()) return;
                presentCleanFrame();   // 模态关闭后先呈现干净帧，再加载工程
                std::string ext;
                const size_t dot = p.find_last_of('.');
                if (dot != std::string::npos) ext = p.substr(dot);
                for (auto& ch : ext) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                std::string err;
                bool ok = false;
                if (ext == ".cdproj") ok = m_canvas->OpenProjectDocument(p, err);
                else ok = m_canvas->OpenProject(p);
                if (ok) {
                    recordRecentFile(p, true);   // F5.4
                    m_dirty = false;
                    updateWindowTitle();
                    presentCleanFrame();         // 打开后立即呈现新布局，避免旧菜单帧残留
                } else if (!err.empty()) {
                    m_canvas->SetStatusHint(u8"打开失败：" + err);
                    m_canvas->ShowMessageDialog(err);
                }
            }));
        } else if (std::string(name) == "onMenuSave") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                if (m_canvas->IsProjectMode()) {
                    std::string err;
                    if (m_canvas->SaveProjectDocument(err)) {
                        const std::string mp = m_canvas->ProjectManifestPath();
                        if (!mp.empty()) recordRecentFile(mp, true);
                        m_dirty = false;
                        updateWindowTitle();
                    } else {
                        m_canvas->SetStatusHint(u8"保存失败：" + err);
                        m_canvas->ShowMessageDialog(err);
                    }
                    return;
                }
                std::string p = m_canvas->ProjectPath();
                if (p.empty())
                    p = chooseFileDialog(true, kCsdFilter, L"csd", L"保存项目");
                if (!p.empty() && m_canvas->SaveProject(p)) {
                    recordRecentFile(p, true);   // F5.4
                    m_dirty = false;
                    updateWindowTitle();
                }
            }));
        } else if (std::string(name) == "onMenuSaveAs") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                if (m_canvas->IsProjectMode()) {
                    if (!confirmDiscardSourceChanges("工程另存为")) return;
                    openProjectDialog(ProjectDialogMode::SaveAs);
                    return;
                }
                const std::string p = chooseFileDialog(true, kCsdFilter, L"csd", L"另存为");
                if (!p.empty() && m_canvas->SaveProject(p)) {
                    recordRecentFile(p, true);   // F5.4
                    m_dirty = false;
                    updateWindowTitle();
                }
            }));
        } else if (std::string(name) == "onMenuConvertProject") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                if (m_canvas->IsProjectMode()) {
                    m_canvas->SetStatusHint(u8"当前已是工程模式，无需转换");
                    return;
                }
                if (!confirmDiscardSourceChanges("转换工程")) return;
                openProjectDialog(ProjectDialogMode::Convert);
            }));
        } else if (std::string(name) == "onMenuCodeEditor") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                if (m_canvas->IsCodeEditorOpen()) m_canvas->RequestCloseCodeEditor();
                else m_canvas->OpenCodeEditor();   // 无工程且无虚拟文档时给出提示
            }));
        } else if (std::string(name) == "onMenuImportJson") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                const std::string p = chooseFileDialog(false, kJsonFilter, L"json", L"导入 JSON 布局");
                if (!p.empty()) m_canvas->ImportLayout(p);
            }));
        } else if (std::string(name) == "onMenuExportJson") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                const std::string p = chooseFileDialog(true, kJsonFilter, L"json", L"导出 JSON 布局");
                if (!p.empty()) m_canvas->ExportLayout(p);
            }));
        } else if (std::string(name) == "onMenuExportReport") {
            // F7.3：选目录 → report.md + screenshot.png（截图走预览实例——纯净无设计器界面/网格/选中框）
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                const std::string rdir = pickFolderDialog(L"选择项目报告导出目录", m_lastFolderDir);
                if (rdir.empty()) return;
                m_lastFolderDir = rdir;
                saveSettings();
                if (!m_previewUi) {
                    openPreviewWindow();                 // 未开预览 → 临时打开（截图源）
                    m_reportPreviewOpened = true;        // 截后关闭恢复原状态
                }
                m_reportPendingDir = rdir;
                m_reportPendingDelay = 2;                // 等预览渲染两帧后泵内捕获
            }));
        } else if (std::string(name) == "onMenuDesignerThemeDark" ||
                   std::string(name) == "onMenuDesignerThemeLight") {
            const bool light = (std::string(name) == "onMenuDesignerThemeLight");
            m_ui->RegisterAction(name, guard([this, light](Control) {
                const std::string prev = m_designerTheme;
                m_designerTheme = light ? "light" : "dark";
                if (applyDesignerTheme()) {
                    saveSettings();
                    if (m_canvas)
                        m_canvas->SetStatusHint(light ? u8"设计器主题：明亮（极光玻璃）"
                                                      : u8"设计器主题：暗色");
                } else {
                    m_designerTheme = prev;   // 应用失败保留原主题选择
                    if (m_canvas)
                        m_canvas->SetStatusHint(u8"设计器主题切换失败：保留当前主题");
                }
            }));
        } else if (std::string(name) == "onMenuReloadDesignerTheme") {
            m_ui->RegisterAction(name, guard([this](Control) { applyDesignerTheme(); }));
        } else if (std::string(name) == "onMenuAbout") {
            m_ui->RegisterAction(name, guard([this](Control) {
                const std::string info =
                    std::string("CornerstoneDesigner build ") + CORNERSTONE_BUILD_TIMESTAMP;
                std::printf("[App] %s\n", info.c_str());
                if (m_canvas) m_canvas->ShowAboutPopup(info);
            }));
        } else if (std::string(name) == "onMenuPreview") {
            m_ui->RegisterAction(name, guard([this](Control) { togglePreview(); }));   // 预览模式 F5
        } else if (std::string(name) == "onMenuUndo") {
            m_ui->RegisterAction(name, guard([this](Control) { performUndoRedo(false, true); }));
        } else if (std::string(name) == "onMenuRedo") {
            m_ui->RegisterAction(name, guard([this](Control) { performUndoRedo(true, true); }));
        } else if (std::string(name) == "onMenuDeleteComponent") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (m_canvas) m_canvas->DeleteSelectedComponent();
            }));
        } else if (std::string(name) == "onMenuOptions") {
            m_ui->RegisterAction(name, guard([this](Control) { openOptionsDialog(); }));
        } else if (std::string(name) == "onMenuInstanceProps") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (m_canvas) m_canvas->ShowInstancePropsDialog();
            }));
        } else if (std::string(name) == "onMenuEditComponent") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (m_canvas) m_canvas->EditSelectedComponent();
            }));
        } else if (std::string(name) == "onMenuRenameComponent") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (m_canvas) m_canvas->RenameSelectedComponent();
            }));
        } else if (std::string(name) == "onMenuCreateComponent") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (m_canvas) m_canvas->ShowCreateComponentDialog();   // 组件系统：选中控件 → 组件
            }));
        } else if (std::string(name) == "onMenuTheme") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (m_canvas) m_canvas->ShowThemeManagerDialog();
            }));
        } else if (std::string(name) == "onMenuThemeJson") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (m_canvas) m_canvas->ShowThemeDialog();
            }));
        } else if (std::string(name) == "onMenuThemeLight") {
            m_ui->RegisterAction(name, guard([this, applyProjectTheme](Control) {
                applyProjectTheme(exeRelative("themes/theme_light.json"));
            }));
        } else if (std::string(name) == "onMenuThemeDark") {
            m_ui->RegisterAction(name, guard([this, applyProjectTheme](Control) {
                applyProjectTheme(exeRelative("themes/theme_dark.json"));
            }));
        } else if (std::string(name) == "onMenuThemeLoad") {
            m_ui->RegisterAction(name, guard([this, applyProjectTheme](Control) {
                if (!m_canvas) return;
                const std::string p = chooseFileDialog(false, kThemeFilter, L"json", L"导入主题包/主题文件");
                if (!p.empty()) applyProjectTheme(p);
            }));
        } else if (std::string(name) == "onMenuThemeExportPkg") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                std::string initName = m_canvas->SuggestedConvertProjectName();
                if (initName.empty()) initName = "MyProject";
                initName += ".ctheme.json";
                std::string p = chooseFileDialog(true, kThemePackageSaveFilter, nullptr,
                                                 L"导出主题包", initName);
                if (p.empty()) return;
                p = ensureCompositeExt(std::move(p), ".ctheme.json");
                if (!m_canvas->ExportThemePackage(p)) {
                    const std::string msg = m_canvas->StatusHintText();
                    if (!msg.empty()) m_canvas->ShowMessageDialog(msg);
                }
            }));
        } else if (std::string(name) == "onMenuImportComponentPkg") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                const std::string p = chooseFileDialog(false, kComponentPackageFilter, L"json", L"导入组件包");
                if (p.empty()) return;
                if (!m_canvas->ImportComponentPackage(p)) {
                    const std::string msg = m_canvas->StatusHintText();
                    if (!msg.empty()) m_canvas->ShowMessageDialog(msg);
                }
            }));
        } else if (std::string(name) == "onMenuExportSelectedComponentPkg") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                std::string initName = m_canvas->SuggestedConvertProjectName();
                if (initName.empty()) initName = "MyProject";
                initName += ".ccomp.json";
                std::string p = chooseFileDialog(true, kComponentPackageSaveFilter, nullptr,
                                                 L"导出选中组件包", initName);
                if (p.empty()) return;
                p = ensureCompositeExt(std::move(p), ".ccomp.json");
                if (!m_canvas->ExportSelectedComponentPackage(p)) {
                    const std::string msg = m_canvas->StatusHintText();
                    if (!msg.empty()) m_canvas->ShowMessageDialog(msg);
                }
            }));
        } else if (std::string(name) == "onMenuExportAllComponentPkg") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                std::string initName = m_canvas->SuggestedConvertProjectName();
                if (initName.empty()) initName = "MyProject";
                initName += ".ccomp.json";
                std::string p = chooseFileDialog(true, kComponentPackageSaveFilter, nullptr,
                                                 L"导出全部组件包", initName);
                if (p.empty()) return;
                p = ensureCompositeExt(std::move(p), ".ccomp.json");
                if (!m_canvas->ExportComponentPackage(p)) {
                    const std::string msg = m_canvas->StatusHintText();
                    if (!msg.empty()) m_canvas->ShowMessageDialog(msg);
                }
            }));
        } else if (std::string(name) == "onMenuGenerateComponentMap") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (!m_canvas) return;
                const std::vector<std::string> pkgs =
                    chooseFilesDialog(kComponentPackageFilter, L"选择要生成映射表的组件包（可多选）");
                if (pkgs.empty()) return;
                std::string initName = m_canvas->SuggestedConvertProjectName();
                if (initName.empty()) initName = "MyProject";
                initName += ".ccompmap.json";
                std::string out = chooseFileDialog(true, kComponentMapSaveFilter, nullptr,
                                                   L"保存组件映射表", initName);
                if (out.empty()) return;
                out = ensureCompositeExt(std::move(out), ".ccompmap.json");
                m_canvas->ShowGenerateComponentMapDialog(pkgs, out);
            }));
        } else if (std::string(name) == "onMenuEditJson") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (m_canvas) m_canvas->ShowRawJsonDialog();   // F3.5：原始 JSON（有选中=该控件；无=整布局 ✗）
            }));
        } else if (std::string(name) == "onMenuDelete") {
            m_ui->RegisterAction(name, guard([this](Control) { if (m_canvas) m_canvas->deleteSelected(); }));
        } else if (std::string(name) == "onMenuSlots") {
            m_ui->RegisterAction(name, guard([this](Control) {
                if (m_canvas) m_canvas->ShowSlotManagerDialog();
            }));
        } else if (std::string(name).rfind("onMenuZoom", 0) == 0) {
            // 视图菜单缩放档（onMenuZoomNN → NN%）——与工具栏档位同路径
            const float z = std::stof(std::string(name).substr(10)) / 100.0f;
            m_ui->RegisterAction(name, guard([this, z](Control) {
                if (m_canvas) m_canvas->SetZoom(z);
            }));
        } else {
            m_ui->RegisterAction(name, guard(placeholder));
        }
    }
}

void App::setupCanvas() {
    // 顶部工作区 TabControl 40px（画布/文件页签）+ 画布工具栏 40px；子视口从其下开始
    static constexpr float kToolbarH = 40.0f + 40.0f;
    auto area = m_ui->FindControl("canvasArea");
    if (!area.IsValid()) {
        std::printf("[App] canvasArea not found\n");
        return;
    }
    m_canvas = std::make_unique<CanvasPane>();
    if (!m_canvas->Create(*m_ui, area, kToolbarH, exeRelative("assets"))) {
        std::printf("[App] CanvasPane.Create failed\n");
        m_canvas.reset();
        return;
    }
    m_canvas->SetShareDir(exeDirPath());   // F7.3：导出宿主工程分发件来源（exe/sdk、DLL、assets）
    m_canvas->SetCodeEditorOptions(m_codeEditorOptions);   // 启动加载的代码编辑显示选项
    // 拖放光标：工具拖放中 → 十字（懒创建缓存）；结束恢复系统缺省
    m_canvas->SetDragCursorFn([this](bool on) {
        if (!m_sdl.setCursor) return;
        if (on && !m_sdl.crossCursor && m_sdl.createSystemCursor)
            m_sdl.crossCursor = m_sdl.createSystemCursor(3);   // SDL_SYSTEM_CURSOR_CROSSHAIR
        m_sdl.setCursor(on ? m_sdl.crossCursor : nullptr);
    });
    m_canvas->SetClickHandler([this](const std::string& id, float cx, float cy) {
        (void)cx; (void)cy;
    });
}

// P0-105：控件树右键菜单（持久 ContextMenu；条目经 ContextMenuAddItemEx 绑定动作 ✗）
void App::setupTreeContextMenu() {
    m_treeMenu = m_ui->CreateContextMenu(0, 0, 220, 130);
    if (!m_treeMenu.IsValid()) return;
    auto addAct = [this](const char* cap, std::function<void()> fn) {
        Control item = m_ui->ContextMenuAddItemEx(m_treeMenu, cap);
        if (!item.IsValid()) return;
        item.SetCallback(PropertyNames::kEventClick, [fn](const Event&) { fn(); });
    };
    addAct(u8"删除", [this] { if (m_canvas) m_canvas->treeDelete(); });
    addAct(u8"上移", [this] { if (m_canvas) m_canvas->treeMoveInParent(-1); });
    addAct(u8"下移", [this] { if (m_canvas) m_canvas->treeMoveInParent(+1); });
    addAct(u8"移到画布根", [this] { if (m_canvas) m_canvas->treeMoveToRoot(); });
    // C4：树中右键组件实例 → 编辑/重命名组件（用户直觉入口；非实例时提示 ✗）
    addAct(u8"编辑组件…", [this] { if (m_canvas) m_canvas->EditSelectedComponent(); });
    addAct(u8"重命名组件…", [this] { if (m_canvas) m_canvas->RenameSelectedComponent(); });

    // C3：工具箱组件右键（编辑/重命名/删除定义 ✗）
    m_toolboxMenu = m_ui->CreateContextMenu(0, 0, 220, 112);
    if (m_toolboxMenu.IsValid()) {
        auto addTb = [this](const char* cap, std::function<void()> fn) {
            Control item = m_ui->ContextMenuAddItemEx(m_toolboxMenu, cap);
            if (!item.IsValid()) return;
            item.SetCallback(PropertyNames::kEventClick, [this, fn](const Event&) {
                m_canvas->SuppressCanvasClickThisFrame();
                fn();
            });
        };
        addTb(u8"编辑组件…", [this] {
            if (m_canvas && !m_toolboxMenuTarget.empty())
                m_canvas->EditComponentByName(m_toolboxMenuTarget);
        });
        addTb(u8"重命名组件…", [this] {
            if (m_canvas && !m_toolboxMenuTarget.empty())
                m_canvas->RenameComponentByName(m_toolboxMenuTarget);
        });
        addTb(u8"删除组件…", [this] {
            if (m_canvas && !m_toolboxMenuTarget.empty())
                m_canvas->DeleteComponentByName(m_toolboxMenuTarget);
        });
    }
}

void App::bindToolbar() {
    if (!m_canvas) return;

    auto gridCtl = m_ui->FindControl("tb_grid");
    if (gridCtl.IsValid()) {
        gridCtl.SetBool(PropertyNames::kTriState, false);   // 两态开关
        gridCtl.SetCallback(PropertyNames::kEventCheckChanged, [this](const Event& e) {
            if (m_canvas->IsPreviewMode()) return;   // 预览态：网格为编辑辅助，忽略
            m_canvas->SetGridVisible(e.GetCheckState() != 0);
        });
    }

    // 网格间距档位（5-200px——拖动/吸附随 SetGridCellSize 同步瓦片重建）
    auto gcCtl = m_ui->FindControl("cb_gridcell");
    if (gcCtl.IsValid()) {
        gcCtl.SetCallback(PropertyNames::kEventSelectionChanged, [this](const Event&) {
            m_canvas->SuppressCanvasClickThisFrame();   // 弹层项点击不误触画布
            auto gc = m_ui->FindControl("cb_gridcell");
            const int idx = gc.GetInt(PropertyNames::kSelectedIndex);
            static const float kCells[] = { 5, 10, 20, 25, 40, 50, 100, 200 };
            if (idx >= 0 && idx < 8) m_canvas->SetGridCellSize(kCells[idx]);
        });
    }

    // P0-114：状态预览（每控件记忆：选中控件显示自己的预览态 ✗）
    auto stCtl = m_ui->FindControl("cb_state");
    if (stCtl.IsValid()) {
        stCtl.SetCallback(PropertyNames::kEventSelectionChanged, [this](const Event&) {
            if (m_syncingStateCombo) return;            // 程序化回显不当作设置 ✗
            m_canvas->SuppressCanvasClickThisFrame();   // 弹层项点击不误触画布
            auto sc = m_ui->FindControl("cb_state");
            m_canvas->SetStatePreview(sc.GetInt(PropertyNames::kSelectedIndex));
        });
        // 选中变化 → 组合框回显该控件自己的预览态（跟随=0 ✗）
        m_canvas->SetStatePreviewUiCallback([this](int mode) {
            auto sc = m_ui->FindControl("cb_state");
            if (!sc.IsValid()) return;
            if (sc.GetInt(PropertyNames::kSelectedIndex) == mode) return;
            m_syncingStateCombo = true;
            sc.SetInt(PropertyNames::kSelectedIndex, mode);
            m_syncingStateCombo = false;
        });
    }

    auto snapCtl = m_ui->FindControl("tb_snap");
    if (snapCtl.IsValid()) {
        snapCtl.SetBool(PropertyNames::kTriState, false);   // 两态开关
        snapCtl.SetCallback(PropertyNames::kEventCheckChanged, [this](const Event& e) {
            m_canvas->SetSnapEnabled(e.GetCheckState() != 0);   // 吸附到网格
        });
    }

    auto alignCtl = m_ui->FindControl("tb_alignctl");
    if (alignCtl.IsValid()) {
        alignCtl.SetBool(PropertyNames::kTriState, false);   // 两态开关
        alignCtl.SetCallback(PropertyNames::kEventCheckChanged, [this](const Event& e) {
            m_canvas->SetAlignEnabled(e.GetCheckState() != 0);   // 吸附到控件（智能对齐）
        });
    }

    // P2 多选：对齐命令下拉（0-5 左/水平居中/右/顶/垂直居中/底；≥2 启用；执行后清选中）
    auto alignCmd = m_ui->FindControl("tb_align");
    if (alignCmd.IsValid()) {
        m_canvas->SetAlignCommandControl(alignCmd);
        alignCmd.SetCallback(PropertyNames::kEventSelectionChanged, [this](const Event& e) {
            const int idx = e.GetSelectedIndex();
            if (idx >= 0 && idx < 10) {   // 0-5 对齐六模式 + 6 等宽 + 7 等高 + 8/9 水平/垂直分布
                m_canvas->SuppressCanvasClickThisFrame();   // 弹层项点击不误触画布
                m_canvas->AlignSelection(idx);
            }
        });
    }

    auto zoomCtl = m_ui->FindControl("tb_zoom");
    if (zoomCtl.IsValid()) {
        zoomCtl.SetCallback(PropertyNames::kEventSelectionChanged, [this](const Event& e) {
            if (m_zoomComboSync) return;   // 程序化同步（±/1:1 后）不触发
            m_canvas->SuppressCanvasClickThisFrame();   // 弹层项点击不误触画布
            static const float kZooms[] = { 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f };
            int idx = e.GetSelectedIndex();
            if (idx >= 0 && idx < 6) m_canvas->SetZoom(kZooms[idx]);
        });
    }

    auto zoomIn = m_ui->FindControl("tb_zoom_in");
    if (zoomIn.IsValid()) {
        zoomIn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            // 按档位步进（非 ±0.25）——下拉恒命中：取大于当前的最小档
            static const float kZooms[] = { 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f };
            const float z = m_canvas->GetZoom();
            float nz = kZooms[5];
            for (int i = 0; i < 6; ++i)
                if (kZooms[i] > z + 0.001f) { nz = kZooms[i]; break; }
            m_canvas->SetZoom(nz);   // 档位下拉经 SetZoomChangedFn 回调同步
        });
    }

    auto zoomOut = m_ui->FindControl("tb_zoom_out");
    if (zoomOut.IsValid()) {
        zoomOut.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            // 按档位步进：取小于当前的最大档
            static const float kZooms[] = { 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f };
            const float z = m_canvas->GetZoom();
            float nz = kZooms[0];
            for (int i = 5; i >= 0; --i)
                if (kZooms[i] < z - 0.001f) { nz = kZooms[i]; break; }
            m_canvas->SetZoom(nz);   // 档位下拉经 SetZoomChangedFn 回调同步
        });
    }

    auto zoom100 = m_ui->FindControl("tb_zoom_100");
    if (zoom100.IsValid()) {
        zoom100.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            m_canvas->SetZoom(1.0f);   // 1:1（实际大小）——重置为 100%
        });
    }

    // 设计画布尺寸（基准窗体）档位下拉（含"自定义…"→ 对话框）
    auto canvasCtl = m_ui->FindControl("cb_canvas");
    if (canvasCtl.IsValid()) {
        canvasCtl.SetCallback(PropertyNames::kEventSelectionChanged, [this](const Event& e) {
            if (m_canvasComboSync) return;   // 程序化同步不触发
            const int idx = e.GetSelectedIndex();
            if (idx == 4) { openCanvasSizeDialog(); return; }   // 自定义…
            if (idx >= 0 && idx < 4) {
                m_canvas->SuppressCanvasClickThisFrame();   // 弹层项点击不误触画布
                static const float kSizes[4][2] = { {1024, 768}, {1280, 800}, {1440, 900}, {1920, 1080} };
                m_canvas->SetCanvasSize(kSizes[idx][0], kSizes[idx][1]);
            }
        });
        syncCanvasCombo();
    }

    auto preview = m_ui->FindControl("tb_preview");
    if (preview.IsValid()) {
        preview.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            togglePreview();
        });
    }

    syncZoomCombo();   // 初始档位显示（100%）
}

// 缩放档下拉同步：命中档位→选中；非档位（±/1:1 步进值）→清空（实际值由状态栏右段显示）。
void App::syncZoomCombo() {
    if (!m_canvas) return;
    auto zc = m_ui->FindControl("tb_zoom");
    if (!zc.IsValid()) return;
    static const float kZooms[] = { 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f };
    const float z = m_canvas->GetZoom();
    int idx = -1;
    for (int i = 0; i < 6; ++i)
        if (z > kZooms[i] - 0.001f && z < kZooms[i] + 0.001f) { idx = i; break; }
    m_zoomComboSync = true;
    zc.SetInt(PropertyNames::kSelectedIndex, idx);
    m_zoomComboSync = false;
}

// 画布尺寸档下拉同步：命中预设→选中；非预设（自定义）→清空。
void App::syncCanvasCombo() {
    if (!m_canvas) return;
    auto cb = m_ui->FindControl("cb_canvas");
    if (!cb.IsValid()) return;
    static const float kSizes[4][2] = { {1024, 768}, {1280, 800}, {1440, 900}, {1920, 1080} };
    const float w = m_canvas->GetCanvasW(), h = m_canvas->GetCanvasH();
    int idx = -1;
    for (int i = 0; i < 4; ++i)
        if (kSizes[i][0] == w && kSizes[i][1] == h) { idx = i; break; }
    m_canvasComboSync = true;
    cb.SetInt(PropertyNames::kSelectedIndex, idx);
    m_canvasComboSync = false;
}

// 自定义画布尺寸对话框：懒建一次（CreateDialog 自动打开→立即关闭准备复用；
// Popup::setBool(kVisible) 即 open/close），确定后应用 SetCanvasSize。
void App::openCanvasSizeDialog() {
    if (!m_canvas) return;
    if (!m_canvasSizeDlg.IsValid()) {
        m_canvasSizeDlg = m_ui->CreateDialog(u8"确定", u8"取消", 0, 0, 320, 190);
        if (!m_canvasSizeDlg.IsValid()) return;
        DialogStyle::styleDialogChrome(m_ui.get(), m_canvasSizeDlg);
        auto lbW = m_ui->CreateLabel(u8"宽", 16.0f, 20, 24, 40, 28);
        m_dlgCanvasW = m_ui->CreateNumericUpDown(70, 23, 140, 30);
        auto lbH = m_ui->CreateLabel(u8"高", 16.0f, 20, 64, 40, 28);
        m_dlgCanvasH = m_ui->CreateNumericUpDown(70, 63, 140, 30);
        DialogStyle::styleLabel(lbW);
        DialogStyle::styleLabel(lbH);
        DialogStyle::styleInput(m_dlgCanvasW);
        DialogStyle::styleInput(m_dlgCanvasH);
        DialogFocus::registerDialogInputs(m_canvasSizeDlg, {m_dlgCanvasW, m_dlgCanvasH});
        m_dlgCanvasW.SetFloat(PropertyNames::kRangeMin, 320.0f);
        m_dlgCanvasW.SetFloat(PropertyNames::kRangeMax, 3840.0f);
        m_dlgCanvasH.SetFloat(PropertyNames::kRangeMin, 240.0f);
        m_dlgCanvasH.SetFloat(PropertyNames::kRangeMax, 2160.0f);
        m_canvasSizeDlg.AddChild(lbW);
        m_canvasSizeDlg.AddChild(m_dlgCanvasW);
        m_canvasSizeDlg.AddChild(lbH);
        m_canvasSizeDlg.AddChild(m_dlgCanvasH);
        m_canvasSizeDlg.SetCallback(PropertyNames::kEventClose, [this](const Event& e) {
            DialogFocus::releaseAfterDialogClose(m_ui.get(), m_canvasSizeDlg);
            if (e.GetCloseResult() == 1 && m_canvas)   // Confirmed
                m_canvas->SetCanvasSize(m_dlgCanvasW.GetFloat(PropertyNames::kValue),
                                        m_dlgCanvasH.GetFloat(PropertyNames::kValue));
            syncCanvasCombo();
        });
        m_canvasSizeDlg.SetBool(PropertyNames::kVisible, 0);   // 首开即关（准备复用）
    }
    m_dlgCanvasW.SetFloat(PropertyNames::kValue, m_canvas->GetCanvasW());
    m_dlgCanvasH.SetFloat(PropertyNames::kValue, m_canvas->GetCanvasH());
    m_canvasSizeDlg.SetBool(PropertyNames::kVisible, 1);
}

void App::openOptionsDialog() {
    if (!m_ui || !m_canvas) return;
    static const char* const kFontLabels[] = {
        u8"MapleMono NF CN Regular（等宽）", u8"HarmonyOS Sans SC Regular",
        u8"HarmonyOS Sans SC Thin", u8"Quando Regular", u8"Asul Bold", u8"Muyao Softbrush"
    };
    static const char* const kFontValues[] = {
        "maplemono-nf-cn-regular", "harmonyos-sans-sc-regular", "harmonyos-sans-sc-thin",
        "quando-regular", "asul-bold", "muyao-softbrush"
    };
    static const int kSizes[] = { 12, 14, 16, 18, 20, 24 };
    static const int kLineHeights[] = { 18, 20, 22, 24, 26, 28 };
    static const int kTabWidths[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
    constexpr int kFontCount = (int)(sizeof(kFontValues) / sizeof(kFontValues[0]));
    constexpr int kSizeCount = (int)(sizeof(kSizes) / sizeof(kSizes[0]));
    constexpr int kLineCount = (int)(sizeof(kLineHeights) / sizeof(kLineHeights[0]));
    constexpr int kTabWidthCount = (int)(sizeof(kTabWidths) / sizeof(kTabWidths[0]));
    if (!m_optionsDlg.IsValid()) {
        m_optionsDlg = m_ui->CreateDialog(u8"确定", u8"取消", 0, 0, 560, 300);
        if (!m_optionsDlg.IsValid()) return;
        DialogStyle::styleDialogChrome(m_ui.get(), m_optionsDlg);
        Control title = m_ui->CreateLabel(u8"代码编辑选项", 18.0f, 24, 16, 240, 30);
        Control lbFont = m_ui->CreateLabel(u8"字体名", 16.0f, 24, 58, 90, 28);
        m_optFontCombo = Palette::CreateThemedComboBox(m_ui.get(), 128, 56, 380, 30);
        Control lbSize = m_ui->CreateLabel(u8"字号", 16.0f, 24, 98, 90, 28);
        m_optSizeCombo = Palette::CreateThemedComboBox(m_ui.get(), 128, 96, 160, 30);
        Control lbLine = m_ui->CreateLabel(u8"行高", 16.0f, 24, 138, 90, 28);
        m_optLineHeightCombo = Palette::CreateThemedComboBox(m_ui.get(), 128, 136, 160, 30);
        Control lbStyle = m_ui->CreateLabel(u8"样式", 16.0f, 24, 180, 90, 28);
        m_optShowLineNumbers = m_ui->CreateCheckBox(u8"显示行号", 128, 178, 170, 28);
        m_optCurrentLineHighlight = m_ui->CreateCheckBox(u8"当前行高亮", 316, 178, 190, 28);
        Control lbIndent = m_ui->CreateLabel(u8"缩进宽度", 16.0f, 24, 218, 90, 28);
        m_optTabWidthCombo = Palette::CreateThemedComboBox(m_ui.get(), 128, 216, 160, 30);
        DialogStyle::styleLabel(title, 18);
        DialogStyle::styleLabel(lbFont);
        DialogStyle::styleLabel(lbSize);
        DialogStyle::styleLabel(lbLine);
        DialogStyle::styleLabel(lbStyle);
        DialogStyle::styleLabel(lbIndent);
        DialogStyle::styleInput(m_optFontCombo);
        DialogStyle::styleInput(m_optSizeCombo);
        DialogStyle::styleInput(m_optLineHeightCombo);
        DialogStyle::styleInput(m_optShowLineNumbers);
        DialogStyle::styleInput(m_optCurrentLineHighlight);
        DialogStyle::styleInput(m_optTabWidthCombo);
        DialogFocus::registerDialogInputs(m_optionsDlg, {m_optFontCombo, m_optSizeCombo, m_optLineHeightCombo, m_optTabWidthCombo});
        m_optionsDlg.AddChild(title);
        m_optionsDlg.AddChild(lbFont);
        m_optionsDlg.AddChild(m_optFontCombo);
        m_optionsDlg.AddChild(lbSize);
        m_optionsDlg.AddChild(m_optSizeCombo);
        m_optionsDlg.AddChild(lbLine);
        m_optionsDlg.AddChild(m_optLineHeightCombo);
        m_optionsDlg.AddChild(lbStyle);
        m_optionsDlg.AddChild(m_optShowLineNumbers);
        m_optionsDlg.AddChild(m_optCurrentLineHighlight);
        m_optionsDlg.AddChild(lbIndent);
        m_optionsDlg.AddChild(m_optTabWidthCombo);
        if (!title.IsValid() || !lbFont.IsValid() || !m_optFontCombo.IsValid() ||
            !lbSize.IsValid() || !m_optSizeCombo.IsValid() || !lbLine.IsValid() ||
            !m_optLineHeightCombo.IsValid() || !lbStyle.IsValid() ||
            !m_optShowLineNumbers.IsValid() || !m_optCurrentLineHighlight.IsValid() ||
            !lbIndent.IsValid() || !m_optTabWidthCombo.IsValid()) {
            m_optionsDlg = Control();
            m_optFontCombo = Control();
            m_optSizeCombo = Control();
            m_optLineHeightCombo = Control();
            m_optShowLineNumbers = Control();
            m_optCurrentLineHighlight = Control();
            m_optTabWidthCombo = Control();
            return;
        }
        for (int i = 0; i < kFontCount; ++i)
            m_ui->ComboBoxAddItem(m_optFontCombo, kFontLabels[i], kFontValues[i]);
        for (int i = 0; i < kSizeCount; ++i)
            m_ui->ComboBoxAddItem(m_optSizeCombo, std::to_string(kSizes[i]), std::to_string(kSizes[i]));
        for (int i = 0; i < kLineCount; ++i)
            m_ui->ComboBoxAddItem(m_optLineHeightCombo, std::to_string(kLineHeights[i]),
                                  std::to_string(kLineHeights[i]));
        for (int i = 0; i < kTabWidthCount; ++i)
            m_ui->ComboBoxAddItem(m_optTabWidthCombo,
                                  std::to_string(kTabWidths[i]) + u8" 空格",
                                  std::to_string(kTabWidths[i]));
        m_optionsDlg.SetCallback(PropertyNames::kEventClose,
                                 [this, kFontCount, kSizeCount, kLineCount, kTabWidthCount](const Event& e) {
            DialogFocus::releaseAfterDialogClose(m_ui.get(), m_optionsDlg);
            if (e.GetCloseResult() != 1 || !m_canvas) return;
            const int fi = std::clamp(m_optFontCombo.GetInt(PropertyNames::kSelectedIndex), 0, kFontCount - 1);
            const int si = std::clamp(m_optSizeCombo.GetInt(PropertyNames::kSelectedIndex), 0, kSizeCount - 1);
            const int li = std::clamp(m_optLineHeightCombo.GetInt(PropertyNames::kSelectedIndex), 0, kLineCount - 1);
            const int ti = std::clamp(m_optTabWidthCombo.GetInt(PropertyNames::kSelectedIndex), 0, kTabWidthCount - 1);
            m_codeEditorOptions.fontName = kFontValues[fi];
            m_codeEditorOptions.fontSize = kSizes[si];
            m_codeEditorOptions.lineHeight = kLineHeights[li] > m_codeEditorOptions.fontSize
                ? kLineHeights[li] : m_codeEditorOptions.fontSize;
            m_codeEditorOptions.showLineNumbers =
                m_optShowLineNumbers.GetBool(PropertyNames::kChecked) != 0;
            m_codeEditorOptions.currentLineHighlight =
                m_optCurrentLineHighlight.GetBool(PropertyNames::kChecked) != 0;
            m_codeEditorOptions.tabWidth = kTabWidths[ti];
            m_canvas->SetCodeEditorOptions(m_codeEditorOptions);
            saveSettings();
            m_canvas->SetStatusHint(u8"已更新代码编辑选项");
            std::printf("[App] code editor options: font=%s size=%d line=%d lineNumbers=%d currentLine=%d tabWidth=%d\n",
                        m_codeEditorOptions.fontName.c_str(), m_codeEditorOptions.fontSize,
                        m_codeEditorOptions.lineHeight, (int)m_codeEditorOptions.showLineNumbers,
                        (int)m_codeEditorOptions.currentLineHighlight, m_codeEditorOptions.tabWidth);
        });
        m_optionsDlg.SetBool(PropertyNames::kVisible, 0);
    }
    int fi = 0;
    for (int i = 0; i < kFontCount; ++i)
        if (m_codeEditorOptions.fontName == kFontValues[i]) { fi = i; break; }
    int si = 2, best = 1 << 30;
    for (int i = 0; i < kSizeCount; ++i)
        if (std::abs(kSizes[i] - m_codeEditorOptions.fontSize) < best) {
            best = std::abs(kSizes[i] - m_codeEditorOptions.fontSize);
            si = i;
        }
    int li = 2;
    best = 1 << 30;
    for (int i = 0; i < kLineCount; ++i)
        if (std::abs(kLineHeights[i] - m_codeEditorOptions.lineHeight) < best) {
            best = std::abs(kLineHeights[i] - m_codeEditorOptions.lineHeight);
            li = i;
        }
    int ti = CodeEditorOptions::kDefaultTabWidth - 1;
    for (int i = 0; i < kTabWidthCount; ++i) {
        if (kTabWidths[i] == m_codeEditorOptions.tabWidth) { ti = i; break; }
    }
    m_optFontCombo.SetInt(PropertyNames::kSelectedIndex, fi);
    m_optSizeCombo.SetInt(PropertyNames::kSelectedIndex, si);
    m_optLineHeightCombo.SetInt(PropertyNames::kSelectedIndex, li);
    m_optTabWidthCombo.SetInt(PropertyNames::kSelectedIndex, ti);
    m_optShowLineNumbers.SetBool(PropertyNames::kChecked, m_codeEditorOptions.showLineNumbers);
    m_optCurrentLineHighlight.SetBool(PropertyNames::kChecked, m_codeEditorOptions.currentLineHighlight);
    m_optionsDlg.SetEnum(PropertyNames::kCenteredMode, PropertyNames::kCentered);
    m_optionsDlg.SetBool(PropertyNames::kVisible, 0);
    m_optionsDlg.SetBool(PropertyNames::kVisible, 1);
}

// 设计 21 阶段 1：工程对话框（新建 C/C++ 工程 / 旧 .csd 转换 / 工程另存为）
bool App::hasAnyUnsavedChanges() const {
    return m_dirty || (m_canvas && m_canvas->HasUnsavedSourceChanges());
}

bool App::saveCurrentDocument(std::string& err) {
    err.clear();
    if (!m_canvas) {
        err = u8"画布未就绪";
        return false;
    }
    if (m_canvas->IsProjectMode()) {
        if (!m_canvas->SaveProjectDocument(err)) {
            if (err.empty()) err = u8"保存工程失败";
            return false;
        }
        const std::string mp = m_canvas->ProjectManifestPath();
        if (!mp.empty()) recordRecentFile(mp, true);
        m_dirty = false;
        updateWindowTitle();
        return true;
    }
    std::string p = m_canvas->ProjectPath();
    if (p.empty()) {
        static const wchar_t* kLegacyCsdFilter =
            L"CornerstoneDesigner 项目 (*.csd)\0*.csd\0所有文件 (*.*)\0*.*\0";
        p = chooseFileDialog(true, kLegacyCsdFilter, L"csd", L"保存项目");
        if (p.empty()) {
            err = u8"已取消保存";
            return false;
        }
    }
    if (!m_canvas->SaveProject(p)) {
        err = u8"保存项目失败：" + p;
        return false;
    }
    recordRecentFile(p, true);
    m_dirty = false;
    updateWindowTitle();
    return true;
}

bool App::confirmDiscardSourceChanges(const char* action, bool includeCanvasChanges) {
    const bool codeDirty = m_canvas && m_canvas->HasUnsavedSourceChanges();
    const bool canvasDirty = includeCanvasChanges && m_dirty;
    if (!codeDirty && !canvasDirty) return true;
    std::string msg;
    if (canvasDirty) msg += u8"当前工程/布局有未保存的修改。\n";
    if (codeDirty) msg += u8"代码编辑器中有未保存的源文件/虚拟文档修改。\n";
    if (action && *action) msg += std::string(action) + u8" 将放弃这些修改。\n";
    msg += u8"是否继续？";
    const std::wstring wmsg = utf8ToWide(msg);
    const int r = MessageBoxW(GetActiveWindow(), wmsg.c_str(),
                              L"未保存的修改", MB_OKCANCEL | MB_ICONWARNING);
    return r == IDOK;
}

static bool appReadFileBytes(const std::string& path, std::string& out) {
    out.clear();
    std::ifstream f(appFsPath(path), std::ios::binary);
    if (!f) return false;
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return true;
}

static bool appWriteFileBytes(const std::string& path, const std::string& bytes) {
    std::ofstream f(appFsPath(path), std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(f);
}

static bool appReadSavedCanvasSize(const std::string& layoutPath, float& w, float& h) {
    w = 0.0f;
    h = 0.0f;
    std::string text;
    if (!appReadFileBytes(layoutPath, text)) return false;
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("metadata") ||
        !j["metadata"].is_object() || !j["metadata"].contains("canvas") ||
        !j["metadata"]["canvas"].is_object())
        return false;
    const nlohmann::json& canvas = j["metadata"]["canvas"];
    if (!canvas.contains("width") || !canvas.contains("height")) return false;
    w = canvas.value("width", 0.0f);
    h = canvas.value("height", 0.0f);
    return true;
}

bool App::ensureExitConfirmDialog() {
    if (!m_ui) return false;
    if (m_exitConfirmDlg.IsValid() && m_exitConfirmLabel.IsValid() &&
        m_exitConfirmSaveBtn.IsValid() && m_exitConfirmDiscardBtn.IsValid() &&
        m_exitConfirmCancelBtn.IsValid()) {
        return true;
    }
    m_exitConfirmDlg = m_ui->CreateDialog(u8"确定", u8"取消", 0.0f, 0.0f,
                                          kExitConfirmDlgW, kExitConfirmDlgH);
    if (!m_exitConfirmDlg.IsValid()) {
        m_exitConfirmDlg = Control();
        m_exitConfirmLabel = Control();
        m_exitConfirmSaveBtn = Control();
        m_exitConfirmDiscardBtn = Control();
        m_exitConfirmCancelBtn = Control();
        return false;
    }
    m_exitConfirmDlg.SetBool(PropertyNames::kConfirmVisible, false);
    if (void* h = m_exitConfirmDlg.GetPtr(PropertyNames::kConfirmButton)) {
        Control b = m_ui->FromHandle(h);
        if (b.IsValid()) b.SetBool(PropertyNames::kVisible, false);
    }
    if (void* h = m_exitConfirmDlg.GetPtr(PropertyNames::kCancelButton)) {
        Control b = m_ui->FromHandle(h);
        if (b.IsValid()) b.SetBool(PropertyNames::kVisible, false);
    }
    m_exitConfirmDlg.SetBool(PropertyNames::kCloseOnClickOutside, false);
    m_exitConfirmDlg.SetBool(PropertyNames::kCloseOnEsc, true);
    DialogStyle::styleDialogChrome(m_ui.get(), m_exitConfirmDlg);

    m_exitConfirmLabel = m_ui->CreateLabel("", kExitConfirmLabelFontSize,
                                           kExitConfirmLabelX, kExitConfirmLabelY,
                                           kExitConfirmLabelW, kExitConfirmLabelH);
    m_exitConfirmSaveBtn = m_ui->CreateButton(u8"保存全部并退出", kExitConfirmSaveBtnX,
                                              kExitConfirmBtnY, kExitConfirmBtnW,
                                              kExitConfirmBtnH);
    m_exitConfirmDiscardBtn = m_ui->CreateButton(u8"放弃修改并退出", kExitConfirmDiscardBtnX,
                                                 kExitConfirmBtnY, kExitConfirmBtnW,
                                                 kExitConfirmBtnH);
    m_exitConfirmCancelBtn = m_ui->CreateButton(u8"取消", kExitConfirmCancelBtnX,
                                                kExitConfirmBtnY, kExitConfirmBtnW,
                                                kExitConfirmBtnH);
    DialogStyle::styleLabel(m_exitConfirmLabel);
    DialogStyle::styleButton(m_exitConfirmSaveBtn);
    DialogStyle::styleButton(m_exitConfirmDiscardBtn);
    DialogStyle::styleButton(m_exitConfirmCancelBtn);
    if (!m_exitConfirmLabel.IsValid() || !m_exitConfirmSaveBtn.IsValid() ||
        !m_exitConfirmDiscardBtn.IsValid() || !m_exitConfirmCancelBtn.IsValid()) {
        if (m_exitConfirmDlg.IsValid() && m_exitConfirmDlg.GetBool(PropertyNames::kPopupVisible)) {
            m_exitConfirmDlg.SetBool(PropertyNames::kVisible, false);
        }
        m_exitConfirmDlg = Control();
        m_exitConfirmLabel = Control();
        m_exitConfirmSaveBtn = Control();
        m_exitConfirmDiscardBtn = Control();
        m_exitConfirmCancelBtn = Control();
        return false;
    }
    m_exitConfirmDlg.AddChild(m_exitConfirmLabel);
    m_exitConfirmDlg.AddChild(m_exitConfirmSaveBtn);
    m_exitConfirmDlg.AddChild(m_exitConfirmDiscardBtn);
    m_exitConfirmDlg.AddChild(m_exitConfirmCancelBtn);
    m_exitConfirmSaveBtn.SetCallback(PropertyNames::kEventClick,
                                     [this](const Event&) { onExitConfirmSaveAll(); });
    m_exitConfirmDiscardBtn.SetCallback(PropertyNames::kEventClick,
                                        [this](const Event&) { onExitConfirmDiscard(); });
    m_exitConfirmCancelBtn.SetCallback(PropertyNames::kEventClick,
                                       [this](const Event&) { onExitConfirmCancel(); });
    m_exitConfirmDlg.SetCallback(PropertyNames::kEventClose, [this](const Event&) {
        if (m_exitConfirmProgrammaticHide) return;
        onExitConfirmCancel();   // ESC / 其他关闭来源统一视为取消
    });
    // CreateDialog 自动打开：立即程序化关闭准备复用（避免误触发取消逻辑）
    m_exitConfirmProgrammaticHide = true;
    m_exitConfirmDlg.SetBool(PropertyNames::kVisible, false);
    m_exitConfirmProgrammaticHide = false;
    return true;
}

void App::refreshExitConfirmText() {
    if (!m_exitConfirmLabel.IsValid() || !m_canvas) return;
    std::string s = u8"以下内容有未保存的修改，退出前请选择：\n";
    int dirtyCount = 0;
    if (m_dirty) {
        std::string name = m_canvas->ProjectDisplayName();
        if (name.empty()) name = u8"未命名工程/项目";
        s += u8"  [工程/布局] " + name + u8"\n";
        ++dirtyCount;
    }
    const std::vector<std::string> labels = m_canvas->CodeEditorWindow().DirtyTabLabels();
    for (const auto& label : labels) {
        s += u8"  " + label + "\n";
        ++dirtyCount;
    }
    if (dirtyCount == 0) s += u8"  （无）\n";
    s += u8"\n保存全部并退出：保存工程/布局并写入所有已修改文件后退出。\n"
         u8"放弃修改并退出：丢弃所有未保存修改并退出。\n"
         u8"取消：返回设计器继续编辑。";
    if (!m_exitConfirmError.empty()) s += u8"\n上次操作失败：" + m_exitConfirmError;
    m_exitConfirmLabel.SetString(PropertyNames::kCaption, s);
}

void App::hideExitConfirmDialog() {
    if (!m_exitConfirmDlg.IsValid() || !m_exitConfirmDlg.GetBool(PropertyNames::kPopupVisible)) return;
    m_exitConfirmProgrammaticHide = true;
    m_exitConfirmDlg.SetBool(PropertyNames::kVisible, false);
    m_exitConfirmProgrammaticHide = false;
}

bool App::showExitConfirmDialog() {
    if (!ensureExitConfirmDialog()) return false;
    refreshExitConfirmText();
    m_exitConfirmDlg.SetEnum(PropertyNames::kCenteredMode, PropertyNames::kCentered);
    if (!m_exitConfirmDlg.GetBool(PropertyNames::kPopupVisible)) {
        m_exitConfirmDlg.SetBool(PropertyNames::kVisible, true);
    }
    return true;
}

bool App::codeEditorPromptActive() const {
    if (!m_canvas) return false;
    const CodeEditor& ed = m_canvas->CodeEditorWindow();
    if (!ed.IsOpen()) return false;
    return ed.IsSaveConflictPromptOpen() || ed.IsExternalChangePromptOpen() ||
           ed.IsWindowCloseConfirmOpen();
}

void App::resumeExitConfirmIfSuspended() {
    if (!m_canvas) return;
    if (m_exitConfirmSuspended) {
        if (codeEditorPromptActive()) {
            if (autoProbeConfirmDialogVisible()) hideExitConfirmDialog();
            return;
        }
        m_exitConfirmSuspended = false;
        if (!hasAnyUnsavedChanges()) {
            hideExitConfirmDialog();
            m_exitConfirmError.clear();
            m_exitRequested = true;
            std::printf("[App] exit resumed after CodeEditor prompt: no unsaved changes -> exit\n");
            std::fflush(stdout);
            return;
        }
        if (!m_exitConfirmError.empty())
            m_exitConfirmError = u8"上次保存未完成（仍有未保存内容），请重新保存全部并退出或放弃修改";
        if (showExitConfirmDialog()) {
            std::printf("[App] exit confirmation restored after CodeEditor prompt\n");
            std::fflush(stdout);
        }
        return;
    }
    if (m_exitConfirmDlg.IsValid() && m_exitConfirmDlg.GetBool(PropertyNames::kPopupVisible) &&
        codeEditorPromptActive()) {
        // 单模态优先级：外部 watcher/CodeEditor 提示出现时临时挂起退出确认，绝不叠加
        hideExitConfirmDialog();
        m_exitConfirmSuspended = true;
        std::printf("[App] exit confirmation suspended: CodeEditor prompt takes precedence\n");
        std::fflush(stdout);
    }
}

void App::requestExit() {
    if (m_exitRequested) return;
    if (m_canvas && m_canvas->IsEditingComponent()) {
        // 组件编辑中先应用模板回画布（延迟到帧外 handleExitRequestFlags），再走统一退出确认
        m_exitPendingComponentEdit = true;
        return;
    }
    if (!m_canvas || !hasAnyUnsavedChanges()) {
        m_exitRequested = true;
        return;
    }
    if (!ensureExitConfirmDialog()) {
        std::printf("[App] exit confirm dialog unavailable; exit canceled\n");
        return;
    }
    if (codeEditorPromptActive()) {
        if (m_exitConfirmDlg.GetBool(PropertyNames::kPopupVisible)) hideExitConfirmDialog();
        m_exitConfirmSuspended = true;
        std::printf("[App] exit request deferred: CodeEditor prompt active\n");
        std::fflush(stdout);
        return;
    }
    if (m_exitConfirmDlg.GetBool(PropertyNames::kPopupVisible)) {
        refreshExitConfirmText();
        return;
    }
    m_exitConfirmError.clear();
    m_exitConfirmSuspended = false;
    showExitConfirmDialog();
    std::printf("[App] unsaved changes: exit confirmation shown\n");
}

void App::handleExitRequestFlags() {
    if (m_exitPendingComponentEdit) {
        m_exitPendingComponentEdit = false;
        // 先消费发起退出的宿主/引擎标志：模板根非法取消退出时也不再每帧重弹提示。
        m_wndProcCloseRequested = false;
        if (m_ui && m_ui->IsQuitRequested()) m_engineQuitHandled = true;
        if (m_canvas && m_canvas->IsEditingComponent()) {
            m_canvas->ExitComponentEdit(true);
            if (m_canvas->IsEditingComponent()) {
                std::printf("[App] exit canceled: component edit apply failed (template root invalid)\n");
                return;
            }
        }
        requestExit();
        if (m_exitRequested) return;
    }
    if (m_wndProcCloseRequested) {
        m_wndProcCloseRequested = false;
        requestExit();
    }
    if (m_ui && m_ui->IsQuitRequested() && !m_engineQuitHandled) {
        // 引擎 quit 一旦锁存不会自动复位：仅处理一次；取消后仍可继续运行，
        // 后续真实 WM_CLOSE 由 WndProc 宿主标志独立触发。
        m_engineQuitHandled = true;
        requestExit();
    }
}

void App::onExitConfirmSaveAll() {
    if (!m_canvas) return;
    // 单模态优先级：保存前先隐藏退出确认并挂起；保存过程触发 CodeEditor 冲突/外部提示时只显示优先提示，
    // 避免两个确认框叠加（CodeEditor 冲突框 close-on-esc=false，ESC 只作用于可见顶层）。
    hideExitConfirmDialog();
    std::string err;
    auto failSaveAll = [this](const std::string& message) {
        m_exitConfirmError = message.empty() ? std::string(u8"保存失败") : message;
        std::printf("[App] exit save-all failed: %s\n", m_exitConfirmError.c_str());
        std::fflush(stdout);
        if (codeEditorPromptActive()) {
            m_exitConfirmSuspended = true;
            std::printf("[App] exit save-all deferred: CodeEditor prompt active (single-modal)\n");
            std::fflush(stdout);
            return;
        }
        m_exitConfirmSuspended = false;
        if (!showExitConfirmDialog()) {
            std::printf("[App] exit save-all failed and exit dialog unavailable; staying running\n");
            std::fflush(stdout);
        }
    };
    // 1) 画布/工程脏先保存：布局/清单落盘时若已打开同名脏页签走外部变更提示，不静默覆盖。
    if (m_dirty) {
        if (!saveCurrentDocument(err)) {
            failSaveAll(err);
            return;
        }
        if (codeEditorPromptActive()) {
            m_exitConfirmSuspended = true;
            std::printf("[App] exit save-all deferred: CodeEditor prompt active after document save\n");
            std::fflush(stdout);
            return;
        }
    }
    // 2) 编辑器真实文件 + 虚拟文档（虚拟文档 apply 可能再次改动画布）。
    if (m_canvas->HasUnsavedSourceChanges()) {
        if (!m_canvas->CodeEditorWindow().SaveAll(err)) {
            failSaveAll(err);
            return;
        }
        if (m_dirty) {
            if (!saveCurrentDocument(err)) {
                failSaveAll(err);
                return;
            }
            if (codeEditorPromptActive()) {
                m_exitConfirmSuspended = true;
                std::printf("[App] exit save-all deferred: CodeEditor prompt active after apply/save\n");
                std::fflush(stdout);
                return;
            }
        }
    }
    if (codeEditorPromptActive()) {
        m_exitConfirmSuspended = true;
        std::printf("[App] exit save-all deferred: CodeEditor prompt active\n");
        std::fflush(stdout);
        return;
    }
    if (hasAnyUnsavedChanges()) {
        failSaveAll(u8"仍有未保存内容，请重新保存全部并退出或放弃修改");
        return;
    }
    m_exitConfirmError.clear();
    m_exitConfirmSuspended = false;
    hideExitConfirmDialog();
    m_exitRequested = true;
    std::printf("[App] exit save-all succeeded\n");
}

void App::onExitConfirmDiscard() {
    hideExitConfirmDialog();
    m_exitConfirmError.clear();
    m_exitConfirmSuspended = false;
    m_exitRequested = true;
    std::printf("[App] exit discard-confirmed (buffers dropped without saving)\n");
}

void App::onExitConfirmCancel() {
    hideExitConfirmDialog();
    m_exitConfirmError.clear();
    m_exitConfirmSuspended = false;
    m_exitRequested = false;
    m_wndProcCloseRequested = false;
}

void App::openProjectDialog(ProjectDialogMode mode) {
    if (!m_ui || !m_canvas) return;
    m_projDlgMode = mode;
    if (!m_projDlg.IsValid()) {
        m_projDlg = m_ui->CreateDialog(u8"确定", u8"取消", 0, 0, 640, 330);
        if (!m_projDlg.IsValid()) return;
        DialogStyle::styleDialogChrome(m_ui.get(), m_projDlg);
        auto lbName = m_ui->CreateLabel(u8"工程名", 16.0f, 20, 55, 90, 28);
        m_projName = m_ui->CreateEditBox(116, 54, 350, 30);
        auto lbParent = m_ui->CreateLabel(u8"父目录", 16.0f, 20, 95, 90, 28);
        m_projParent = m_ui->CreateEditBox(116, 94, 430, 30);
        auto btnBrowse = m_ui->CreateButton(u8"浏览…", 552, 94, 76, 30);
        auto lbLang = m_ui->CreateLabel(u8"工程类型", 16.0f, 20, 135, 90, 28);
        m_projLang = Palette::CreateThemedComboBox(m_ui.get(), 116, 134, 220, 30);
        m_projHint = m_ui->CreateLabel(u8"", 16.0f, 20, 188, 600, 96);
        DialogStyle::styleLabel(lbName);
        DialogStyle::styleLabel(lbParent);
        DialogStyle::styleLabel(lbLang);
        DialogStyle::styleLabel(m_projHint);
        DialogStyle::styleInput(m_projName);
        DialogStyle::styleInput(m_projParent);
        DialogStyle::styleInput(m_projLang);
        DialogFocus::registerDialogInputs(m_projDlg, {m_projName, m_projParent, m_projLang});
        DialogStyle::styleButton(btnBrowse);
        if (lbName.IsValid()) m_projDlg.AddChild(lbName);
        if (m_projName.IsValid()) m_projDlg.AddChild(m_projName);
        if (lbParent.IsValid()) m_projDlg.AddChild(lbParent);
        if (m_projParent.IsValid()) m_projDlg.AddChild(m_projParent);
        if (btnBrowse.IsValid()) {
            btnBrowse.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
                const std::string init = m_projParent.IsValid()
                    ? m_projParent.GetString(PropertyNames::kTextContent) : m_lastFolderDir;
                const std::string out = pickFolderDialog(L"选择工程父目录", init);
                if (out.empty()) return;
                if (m_projParent.IsValid())
                    m_projParent.SetString(PropertyNames::kTextContent, out);
                m_lastFolderDir = out;
                saveSettings();
            });
            m_projDlg.AddChild(btnBrowse);
        }
        if (lbLang.IsValid()) m_projDlg.AddChild(lbLang);
        if (m_projLang.IsValid()) {
            m_ui->ComboBoxClearItems(m_projLang);
            m_ui->ComboBoxAddItem(m_projLang, u8"C 工程", "c");
            m_ui->ComboBoxAddItem(m_projLang, u8"C++ 工程", "cpp");
            m_projLang.SetInt(PropertyNames::kSelectedIndex, 0);
            m_projDlg.AddChild(m_projLang);
        }
        if (m_projHint.IsValid()) m_projDlg.AddChild(m_projHint);
        m_projDlg.SetCallback(PropertyNames::kEventClose, [this](const Event& e) {
            DialogFocus::releaseAfterDialogClose(m_ui.get(), m_projDlg);
            if (e.GetCloseResult() != 1 || !m_canvas) return;
            auto trim = [](std::string s) {
                while (!s.empty() && std::isspace((unsigned char)s.front())) s.erase(s.begin());
                while (!s.empty() && std::isspace((unsigned char)s.back())) s.pop_back();
                return s;
            };
            const std::string name = m_projName.IsValid()
                ? trim(m_projName.GetString(PropertyNames::kTextContent)) : std::string();
            const std::string parent = m_projParent.IsValid()
                ? trim(m_projParent.GetString(PropertyNames::kTextContent)) : std::string();
            std::string lang = "c";
            if (m_projLang.IsValid()) {
                const int idx = m_projLang.GetInt(PropertyNames::kSelectedIndex);
                if (idx == 1) lang = "cpp";
            }
            if (parent.empty()) {
                m_canvas->SetStatusHint(u8"请填写工程父目录");
                return;
            }
            std::string err;
            bool ok = false;
            if (m_projDlgMode == ProjectDialogMode::New) {
                ok = m_canvas->CreateProject(parent, name, lang, err);
            } else if (m_projDlgMode == ProjectDialogMode::Convert) {
                ok = m_canvas->ConvertLegacyToProject(parent, name, lang, err);
            } else {
                ok = m_canvas->SaveProjectAsDocument(parent, name, err);
            }
            if (ok) {
                m_dirty = false;
                const std::string mp = m_canvas->ProjectManifestPath();
                if (!mp.empty()) recordRecentFile(mp, true);
                updateWindowTitle();
                presentCleanFrame();
            } else if (!err.empty()) {
                m_canvas->SetStatusHint(u8"操作失败：" + err);
                m_canvas->ShowMessageDialog(err);
            }
        });
        m_projDlg.SetBool(PropertyNames::kVisible, 0);
    }
    if (m_projName.IsValid()) m_projName.SetString(PropertyNames::kTextContent, "");
    if (m_projParent.IsValid())
        m_projParent.SetString(PropertyNames::kTextContent, m_lastFolderDir);
    if (m_projLang.IsValid()) {
        int idx = 0;
        if (mode == ProjectDialogMode::Convert) idx = 1;   // 转换默认 C++，可切换
        if (mode == ProjectDialogMode::SaveAs && m_canvas->IsProjectMode())
            idx = m_canvas->ProjectInfo().isCpp() ? 1 : 0;
        m_projLang.SetInt(PropertyNames::kSelectedIndex, idx);
        m_projLang.SetBool(PropertyNames::kEnabled, mode != ProjectDialogMode::SaveAs);
    }
    if (mode == ProjectDialogMode::New) {
        if (m_projName.IsValid()) m_projName.SetString(PropertyNames::kTextContent, "MyProject");
        if (m_projHint.IsValid())
            m_projHint.SetString(PropertyNames::kCaption,
                u8"新建工程：选择工程类型（C / C++，创建后固定）、工程名与父目录。\n"
                u8"将生成 .cdproj、ui/main.csd、src/、SDK/runtime/assets 与初始胶水。");
    } else if (mode == ProjectDialogMode::Convert) {
        if (m_projName.IsValid())
            m_projName.SetString(PropertyNames::kTextContent, m_canvas->SuggestedConvertProjectName());
        if (m_projHint.IsValid())
            m_projHint.SetString(PropertyNames::kCaption,
                u8"将当前旧版 .csd（含 handlers）转换为新工程：选择工程类型、工程名与父目录。\n"
                u8"原旧 .csd 不会被覆盖；函数体迁入 src/events.c(pp) 并生成 callbackEntries。");
    } else {
        if (m_projName.IsValid()) {
            const std::string base = m_canvas->IsProjectMode()
                ? m_canvas->ProjectInfo().name + "_copy" : std::string("Project");
            m_projName.SetString(PropertyNames::kTextContent, base);
        }
        if (m_projHint.IsValid())
            m_projHint.SetString(PropertyNames::kCaption,
                u8"工程另存为：复制当前工程目录到新父目录/工程名并重开（语言类型固定）。");
    }
    m_projDlg.SetBool(PropertyNames::kVisible, 1);
}

// 资源插入/修改对话框（懒建复用）+ 系统目录选择（SHBrowseForFolderW）
void App::openResourceDialog(bool editMode) {
    if (!m_canvas) return;
    std::string initName, initPath;
    if (editMode && !m_canvas->SelectedResourceProvider(initName, initPath)) {
        m_canvas->SetStatusHint(u8"请先在资源列表中选择要修改的条目");
        return;
    }
    m_resDlgEditMode = editMode;
    if (!m_resDlg.IsValid()) {
        m_resDlg = m_ui->CreateDialog(u8"确定", u8"取消", 0, 0, 360, 240);
        if (!m_resDlg.IsValid()) return;
        DialogStyle::styleDialogChrome(m_ui.get(), m_resDlg);
        auto lbN = m_ui->CreateLabel(u8"名称", 16.0f, 20, 23, 50, 28);
        m_dlgResName = m_ui->CreateEditBox(80, 22, 240, 30);
        auto lbP = m_ui->CreateLabel(u8"路径", 16.0f, 20, 63, 50, 28);
        // 路径显示：只读 EditBox（P0-83：长路径内部滚动不越界、内容不可误改、选择/复制保留）
        m_dlgResPathEdit = m_ui->CreateEditBox(80, 62, 240, 30);
        DialogStyle::styleLabel(lbN);
        DialogStyle::styleLabel(lbP);
        DialogStyle::styleInput(m_dlgResName);
        DialogStyle::styleInput(m_dlgResPathEdit);
        DialogFocus::registerDialogInputs(m_resDlg, {m_dlgResName, m_dlgResPathEdit});
        // 两种形态并存：文件（name → 单文件）/ 目录（name → 目录，引用 provider:name/相对路径）
        auto setPath = [this](const std::string& out) {
            if (out.empty()) return;
            m_dlgResPath = out;
            if (m_dlgResPathEdit.IsValid())
                m_dlgResPathEdit.SetString(PropertyNames::kTextContent, out);
        };
        if (m_dlgResPathEdit.IsValid())
            m_dlgResPathEdit.SetBool(PropertyNames::kReadOnly, true);   // P0-83：真只读（选择/复制/滚动保留）
        auto btnFile = m_ui->CreateButton(u8"选择文件…", 80, 108, 120, 30);
        DialogStyle::styleButton(btnFile);
        btnFile.SetCallback(PropertyNames::kEventClick, [this, setPath](const Event&) {
            wchar_t buf[4096] = L"";
            std::wstring wInit;
            if (!m_lastFileDir.empty() &&
                std::filesystem::exists(appFsPath(m_lastFileDir)))
                wInit = utf8ToWide(m_lastFileDir);
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = GetActiveWindow();
            ofn.lpstrFilter = L"所有文件 (*.*)\0*.*\0";
            ofn.lpstrFile = buf;
            ofn.nMaxFile = 4096;
            ofn.lpstrTitle = L"选择资源文件";
            if (!wInit.empty()) ofn.lpstrInitialDir = wInit.c_str();
            ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
            if (!GetOpenFileNameW(&ofn)) return;
            const std::wstring wsel(buf);
            const size_t slash = wsel.find_last_of(L"/\\");
            if (slash != std::wstring::npos) {
                m_lastFileDir = wideToUtf8(wsel.substr(0, slash).c_str());
                saveSettings();
            }
            setPath(wideToUtf8(buf));
        });
        auto btnDir = m_ui->CreateButton(u8"选择目录…", 210, 108, 120, 30);
        DialogStyle::styleButton(btnDir);
        btnDir.SetCallback(PropertyNames::kEventClick, [this, setPath](const Event&) {
            const std::string out = pickFolderDialog(L"选择资源目录", m_lastFolderDir);
            if (out.empty()) return;
            m_lastFolderDir = out;
            saveSettings();
            setPath(out);
        });
        m_resDlg.AddChild(lbN);
        m_resDlg.AddChild(m_dlgResName);
        m_resDlg.AddChild(lbP);
        m_resDlg.AddChild(m_dlgResPathEdit);
        m_resDlg.AddChild(btnFile);
        m_resDlg.AddChild(btnDir);
        m_resDlg.SetCallback(PropertyNames::kEventClose, [this](const Event& e) {
            DialogFocus::releaseAfterDialogClose(m_ui.get(), m_resDlg);
            if (e.GetCloseResult() == 1 && m_canvas) {   // Confirmed
                const std::string name =
                    m_dlgResName.IsValid() ? m_dlgResName.GetString(PropertyNames::kTextContent) : "";
                if (m_resDlgEditMode) m_canvas->UpdateSelectedResourceProvider(name, m_dlgResPath);
                else                  m_canvas->AddResourceProvider(name, m_dlgResPath);
            }
        });
        m_resDlg.SetBool(PropertyNames::kVisible, 0);   // 首开即关（准备复用）
    }
    m_dlgResPath = editMode ? initPath : "";
    m_dlgResName.SetString(PropertyNames::kTextContent, editMode ? initName : "");
    m_dlgResPathEdit.SetString(PropertyNames::kTextContent,
                               m_dlgResPath.empty() ? u8"（未选择）" : m_dlgResPath);
    m_resDlg.SetBool(PropertyNames::kVisible, 1);
}

// CR20261226001：撤销/重做焦点路由。可见的 EditBox 系（含只读/不可编辑/禁用）
// 焦点不触发画布，可编辑时作用于该文本控件。焦点不在可见文本控件但代码编辑页可见时
// 作用于当前活动文档；否则作用于画布。菜单点击可能转移焦点，故允许使用帧首缓存文本目标。
// 控件自身不可见、对话框关闭后残留输入、ColorPicker 弹窗关闭后的隐藏 hex 焦点，
// 或代码编辑页隐藏后滞留的 m_edit 焦点，均按无文本焦点处理（回到活动文档/画布路由）。
bool App::isFocusedTextControl(const UICornerstone::FocusedEditInfo& focus) {
    if (!focus.IsEditControl() || !focus.control.IsValid()) return false;
    if (!focus.control.GetBool(PropertyNames::kVisible)) return false;
    if (DialogFocus::isStaleEditFocus(focus.control)) return false;
    if (DialogFocus::isStaleColorPickerFocus(m_ui.get(), focus.control)) return false;
    if (m_canvas) {
        const Control edit = m_canvas->CodeEditorWindow().EditAreaHandle();
        if (edit.IsValid() && focus.control.Handle() == edit.Handle() &&
            !m_canvas->IsCodeEditorOpen()) {
            return false;
        }
    }
    return true;
}

App::UndoRoute App::resolveUndoRoute(bool allowMenuFocusSnapshot) {
    UndoRoute route;
    if (!m_ui) return route;
    const UICornerstone::FocusedEditInfo focused = m_ui->GetFocusedEditInfo();
    Control target;
    bool editable = false;
    bool haveText = false;
    if (isFocusedTextControl(focused)) {
        target = focused.control;
        editable = focused.editable;
        haveText = true;
    } else if (allowMenuFocusSnapshot && m_menuFocusEditControl.IsValid()) {
        target = m_menuFocusEditControl;
        editable = m_menuFocusEditEditable;
        haveText = true;
    }
    if (haveText) {
        route.kind = UndoRoute::Kind::Text;
        route.control = target;
        route.editable = editable;
        if (editable && target.IsValid()) {
            route.canUndo = m_ui->EditBoxCanUndo(target);
            route.canRedo = m_ui->EditBoxCanRedo(target);
        }
        return route;
    }
    if (m_canvas && m_canvas->IsCodeEditorOpen()) {
        Control edit = m_canvas->CodeEditorWindow().EditAreaHandle();
        if (edit.IsValid()) {
            route.kind = UndoRoute::Kind::Text;
            route.control = edit;
            route.canUndo = m_ui->EditBoxCanUndo(edit);
            route.canRedo = m_ui->EditBoxCanRedo(edit);
            route.editable = route.canUndo || route.canRedo;
            return route;
        }
    }
    if (m_canvas) {
        route.kind = UndoRoute::Kind::Canvas;
        route.canUndo = m_canvas->CanUndo();
        route.canRedo = m_canvas->CanRedo();
    }
    return route;
}

bool App::performUndoRedo(bool redo, bool fromMenu) {
    if (!m_ui) return false;
    const UndoRoute route = resolveUndoRoute(fromMenu);
    if (route.kind == UndoRoute::Kind::Text) {
        Control target = route.control;
        if (!target.IsValid()) return false;
        if (!(redo ? route.canRedo : route.canUndo)) return false;
        return redo ? m_ui->EditBoxRedo(target) : m_ui->EditBoxUndo(target);
    }
    if (route.kind == UndoRoute::Kind::Canvas && m_canvas) {
        return redo ? m_canvas->Redo() : m_canvas->Undo();
    }
    return false;
}

// 菜单可用态：撤销/重做随当前焦点文本控件、活动代码编辑页或 CanvasPane 栈状态置灰
// （仅变化时写；依赖引擎把带 id 的菜单项注册进 id 表——FindControl 可达；清单 P0-87）
void App::refreshMenuStates() {
    if (!m_canvas || !m_ui) return;
    const UndoRoute undoRoute = resolveUndoRoute(false);
    const bool canUndo = undoRoute.canUndo;
    const bool canRedo = undoRoute.canRedo;
    if (canUndo != m_menuUndoEnabled) {
        Control c = m_ui->FindControl("miUndo");
        if (c.IsValid()) {
            c.SetBool(PropertyNames::kEnabled, canUndo);
            m_menuUndoEnabled = canUndo;
        }
    }
    if (canRedo != m_menuRedoEnabled) {
        Control c = m_ui->FindControl("miRedo");
        if (c.IsValid()) {
            c.SetBool(PropertyNames::kEnabled, canRedo);
            m_menuRedoEnabled = canRedo;
        }
    }
    const bool codeOpen = m_canvas->IsCodeEditorOpen();
    if (codeOpen != m_codeEditorMenuOpen) {
        Control c = m_ui->FindControl("miCodeEditor");
        if (c.IsValid()) {
            c.SetString(PropertyNames::kCaption, codeOpen ? u8"隐藏代码编辑器" : u8"代码编辑器");
            m_codeEditorMenuOpen = codeOpen;
        }
    }
}

// 预览：**独立窗体**呈现（引擎多实例）——未打开则创建并加载当前布局快照；
// 已打开则重建刷新（引擎 LoadLayout 不清旧控件——重建最稳）。窗体关闭由
// pumpPreviewWindow 检测回收。
void App::togglePreview() {
    if (!m_canvas) return;
    // 组件编辑期允许预览——预览内容 = 当前模板画布（serializeLayoutJson 含 components ✗）
    if (!m_previewUi) {
        openPreviewWindow();
        return;
    }
    closePreviewWindow();
    openPreviewWindow();
}

// 创建预览实例（独立窗口；尺寸=设计画布）+ 加载当前布局快照（含资源挂载点）
void App::openPreviewWindow() {
    if (!m_canvas || !m_ui) return;
    const int w = (int)m_canvas->GetCanvasW();
    const int h = (int)m_canvas->GetCanvasH();
    // 画布（Bench）窗口标题（用户设置非空时采用——设计产物窗口语义）
    std::string title = m_canvas->BenchWindowTitle();
    if (title.empty()) title = u8"预览 - CornerstoneDesigner";
    m_previewUi = UICornerstone::UICornerstone::Create(
        UICornerstone::UICornerstone::Config{}
            .WithBackend("sdl3")
            .WithResourceRoot(exeRelative("assets"))
            .WithWindow(title, w, h)
            .WithWindowFlags(UIWindowFlags::Resizable));
    if (!m_previewUi) {
        m_canvas->SetStatusHint(u8"预览窗口创建失败");
        std::printf("[App] preview instance create FAILED\n");
        return;
    }
    const nlohmann::json layout = m_canvas->serializeLayoutJson(true);
    const bool hasControls = layout.contains("controls") &&
                             layout["controls"].is_array() && !layout["controls"].empty();
    if (hasControls && !m_previewUi->LoadLayout(layout.dump())) {   // 空设计 → 空预览窗（引擎空布局返回 0）
        m_canvas->SetStatusHint(u8"预览布局加载失败");
        std::printf("[App] preview LoadLayout FAILED: %s\n", m_previewUi->GetLastError().c_str());
        closePreviewWindow();
        return;
    }
    m_canvas->ApplyContextMenuTargets(m_previewUi.get());   // metadata 目标绑定不在布局 JSON 内
    if (auto pb = m_ui->FindControl("tb_preview"); pb.IsValid())
        pb.SetString(PropertyNames::kCaption, u8"刷新预览");
    m_canvas->SetStatusHint(u8"预览窗口已打开（再次点击刷新；关闭窗口退出）");
    std::printf("[App] preview window opened (%dx%d)\n", w, h);
}

void App::closePreviewWindow() {
    if (m_previewUi) {
        m_previewUi.reset();
        std::printf("[App] preview window closed\n");
    }
    if (m_ui) {
        auto pb = m_ui->FindControl("tb_preview");
        if (pb.IsValid()) pb.SetString(PropertyNames::kCaption, u8"预览");
    }
}

// 主循环内泵预览实例（多实例：各自 ProcessEvents/Update/Render/Present）；
// 窗体关闭（IsQuitRequested）→ 回收实例 + 恢复按钮标题
void App::pumpPreviewWindow(double delta) {
    if (!m_previewUi) return;
    m_previewUi->ProcessEvents();
    if (m_previewUi->IsQuitRequested()) {
        closePreviewWindow();
        return;
    }
    m_previewUi->Update(delta);
    // 项目主题变更（主题管理器/JSON/撤销/打开工程）→ 预览实例即时同步，无需重开预览
    if (m_canvas) {
        const std::string themeNow = m_canvas->ProjectThemeText();
        if (themeNow != m_lastPreviewTheme) {
            m_previewUi->ApplyTheme(themeNow);
            m_lastPreviewTheme = themeNow;
        }
    }
    m_previewUi->Clear();
    m_previewUi->Render();
    m_previewUi->RenderOverlays();   // P0-52①：浮层通道（菜单弹层/下拉/右键菜单——预览缺此致主菜单点击"无反应"）
    // F7.3：报告截图（预览实例——Present 前 readback 读当前缓冲；纯净无设计器界面/网格/选中框）
    if (!m_reportPendingDir.empty() && --m_reportPendingDelay <= 0 && m_canvas) {
        const std::string rdir = m_reportPendingDir;
        m_reportPendingDir.clear();
        std::error_code ec;
        std::filesystem::create_directories(appFsPath(rdir), ec);   // 先建目录（PNG 写入先于报告）
        const int pw = (int)m_canvas->GetCanvasW();
        const int ph = (int)m_canvas->GetCanvasH();
        int sw = 0, sh = 0;
        bool shotOk = false;
        if (pw > 0 && ph > 0) {
            const size_t bytes = (size_t)pw * ph * 4 + 4096;   // 预览 1:1（含少量余量）
            std::vector<uint8_t> px(bytes);
            const bool capOk = m_previewUi->CaptureBench(px.data(), &sw, &sh);
            const bool fitOk = capOk && sw > 0 && sh > 0 && (size_t)sw * sh * 4 <= bytes;
            if (fitOk)
                shotOk = m_canvas->WriteScreenshotPng(rdir + "/screenshot.png", px.data(), sw, sh);
            std::printf("[Report] preview capture: canvas=%dx%d cap=%d dims=%dx%d fit=%d write=%d\n",
                        pw, ph, capOk ? 1 : 0, sw, sh, fitOk ? 1 : 0, shotOk ? 1 : 0);
        }
        m_canvas->ExportReport(rdir, shotOk ? sw : 0, shotOk ? sh : 0);
        if (m_reportPreviewOpened) {   // 临时预览用完即关（恢复导出前状态）
            closePreviewWindow();
            m_reportPreviewOpened = false;
        }
    }
    if (m_previewCheckPending) {     // auto=3 校验（Present 前——readback 读当前缓冲）
        m_previewCheckPending = false;
        runPreviewChecks();
    }
    m_previewUi->Present();
}

// auto=3：预览实例校验（颜色状态 + 像素捕获——Bench 背景 / 图片 / 动画内容）。
void App::runPreviewChecks() {
    if (!m_previewUi || !m_canvas) return;
    // StatusBar 部分对象语义：仅设 hover → normal 保持构造缺省蓝 (0,122,204)；
    // hover 须为样例绿（用户值应用）
    {
        auto sc = m_previewUi->FindControl(m_canvas->SelfTestIdOfType("status-bar"));
        bool ok = false;
        if (sc.IsValid()) {
            UIColor c = sc.GetColor(PropertyNames::kBackground);
            UIColor h = sc.GetColor(PropertyNames::kStateHover);
            ok = (c.r == 0 && c.g == 122 && c.b == 204) &&
                 (h.r == 0 && h.g == 255 && h.b == 0);
        }
        std::printf("[AUTO3] preview statusbar partial-color %s\n", ok ? "OK" : "FAIL");
    }
    // 菜单栏 pressed 色（用户问题 2：预览态生效回归——读回 m_activeBgColor）
    {
        auto mb = m_previewUi->FindControl(m_canvas->SelfTestIdOfType("menu-bar"));
        bool ok = false;
        if (mb.IsValid()) {
            UIColor c = mb.GetColor(PropertyNames::kStatePressed);
            ok = (c.r == 255 && c.g == 128 && c.b == 0);
        }
        std::printf("[AUTO3] preview menu pressed %s\n", ok ? "OK" : "FAIL");
    }
    // Bench 背景像素（样例灰 #C0C0C0FF——viewport.background 预览生效）
    {
        static std::vector<uint8_t> buf((size_t)1280 * 800 * 4);
        int w = 0, h = 0;
        bool bgOk = false;
        if (m_previewUi->CaptureBench(buf.data(), &w, &h) && w > 0 && h > 0) {
            int gray = 0;
            const size_t n = (size_t)w * h;
            const uint32_t* px = reinterpret_cast<const uint32_t*>(buf.data());
            for (size_t i = 0; i < n; ++i) {
                const uint32_t c = px[i];
                const int r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;
                if (r >= 150 && r <= 220 && g >= 150 && g <= 220 && b >= 150 && b <= 220 &&
                    std::abs(r - g) < 24 && std::abs(g - b) < 24)
                    ++gray;   // 灰主导（readback 字节序 [R,G,B,A]；alpha 不可靠不查 A）
            }
            bgOk = gray > (int)(n / 4);   // 背景占多数（控件覆盖其余）
        }
        std::printf("[AUTO3] preview bench bg %s\n", bgOk ? "OK" : "FAIL");
    }
    // P0-96：预览实例 Tab 拖拽旗标（导出携带 + 引擎解析端到端——内置重排三旗标）
    {
        const std::string tid = m_canvas->SelfTestIdOfType("tab-control");
        bool re = false, dr = false, dp = false;
        if (!tid.empty()) {
            auto t = m_previewUi->FindControl(tid);
            if (t.IsValid()) {
                re = t.GetBool(PropertyNames::kReorderable);
                dr = t.GetBool(PropertyNames::kDraggable);
                dp = t.GetBool(PropertyNames::kDroppable);
            }
        }
        std::printf("[AUTO3] preview tab reorder flags re=%d dr=%d dp=%d -> %s\n",
                    re ? 1 : 0, dr ? 1 : 0, dp ? 1 : 0,
                    re ? "OK" : "FAIL");   // P0-96 自含：仅 reorderable 即应可拖（dr/dp 仅参考）
    }
    // 图片/动画内容像素（非透明占比——预览资源加载回归，用户问题 5）
    for (const char* tp : { "image", "animation" }) {
        auto ic = m_previewUi->FindControl(m_canvas->SelfTestIdOfType(tp));
        bool contentOk = false;
        if (ic.IsValid()) {
            static std::vector<uint8_t> cbuf((size_t)512 * 512 * 4);
            int w = 0, h = 0;
            if (m_previewUi->CaptureControl(ic, cbuf.data(), &w, &h) && w > 0 && h > 0) {
                int vis = 0;
                const size_t n = (size_t)w * h;
                const uint32_t* px = reinterpret_cast<const uint32_t*>(cbuf.data());
                for (size_t i = 0; i < n; ++i) {
                    const uint32_t c = px[i];
                    const int r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;
                    // 非灰底像素（控件内容叠在样例灰画布上）——readback 字节序 [R,G,B,A]
                    const bool grayish = r >= 150 && r <= 220 && g >= 150 && g <= 220 &&
                                         b >= 150 && b <= 220 &&
                                         std::abs(r - g) < 24 && std::abs(g - b) < 24;
                    if (!grayish) ++vis;
                }
                contentOk = vis > (int)(n / 50);   // ≥2% 可见
                UICornerstone::UICornerstone::SavePixelsToFile(
                    cbuf.data(), w, h, std::string("Temp/preview_") + tp + ".bmp");
            }
        }
        std::printf("[AUTO3] preview %s content %s\n", tp, contentOk ? "OK" : "FAIL");
        if (std::string(tp) == "animation" && ic.IsValid())
            std::printf("[AUTO3] preview animation playing=%d loop=%d total=%d\n",
                        ic.GetBool(PropertyNames::kPlaying),
                        ic.GetBool(PropertyNames::kLoop),
                        ic.GetInt(PropertyNames::kTotalFrames));
    }
    // CR20261211002：Dialog/ConfirmPopup 按钮 part 端到端（引擎 LayoutParser fixture）。
    // 打开后校验 colors/text/font/font-size/border/rect；确认 open/layout 后 rect 不被覆盖。
    {
        auto checkPart = [&](const std::string& hostType, const char* part,
                             int er, int eg, int eb, const char* text,
                             int ex, int ey, int ew, int eh,
                             const char* fontName, int fontSize,
                             bool bold, bool italic, bool border) -> bool {
            auto host = m_previewUi->FindControl(m_canvas->SelfTestIdOfType(hostType));
            if (!host.IsValid()) return false;
            host.SetBool(PropertyNames::kVisible, 1);   // Dialog/ConfirmPopup open
            void* ph = host.GetPtr(part);
            Control b = ph ? m_previewUi->FromHandle(ph) : Control();
            if (!b.IsValid()) return false;
            const UIColor c = b.GetColor(PropertyNames::kBackground);
            const UIRect r = b.GetRect();
            const std::string capText = b.GetString(PropertyNames::kCaption);
            void* ch = b.GetPtr(PropertyNames::kCaptionLabel);
            Control cap = ch ? m_previewUi->FromHandle(ch) : Control();
            const bool colorOk = c.r == er && c.g == eg && c.b == eb;
            const bool textOk = capText == text;
            const bool rectOk = r.x == ex && r.y == ey && r.w == ew && r.h == eh;
            const bool borderOk = b.GetBool(PropertyNames::kBorderVisible) == (border ? 1 : 0);
            const bool fontOk = b.GetString(PropertyNames::kFont) == fontName &&
                   b.GetInt(PropertyNames::kFontSize) == fontSize &&
                   cap.IsValid() &&
                   cap.GetBool(PropertyNames::kFontBold) == (bold ? 1 : 0) &&
                   cap.GetBool(PropertyNames::kFontItalic) == (italic ? 1 : 0) &&
                   cap.GetBool(PropertyNames::kFontUnderline) == 0 &&
                   cap.GetBool(PropertyNames::kFontStrikethrough) == 0;
            return colorOk && textOk && rectOk && borderOk && fontOk;
        };
        const bool dlgOk =
            checkPart("dialog", "confirm-button", 0xAA, 0x00, 0x00, "DlgOK",
                      20, 120, 90, 26, "maplemono-nf-cn-regular", 18,
                      true, true, false) &&
            checkPart("dialog", "cancel-button", 0x00, 0xAA, 0x00, "DlgCancel",
                      120, 120, 90, 26, "asul-bold", 14,
                      false, false, true);
        const bool popOk =
            checkPart("confirm-popup", "confirm-button", 0x11, 0x22, 0x33, "PopOK",
                      20, 120, 90, 26, "harmonyos-sans-sc-regular", 16,
                      true, false, true);
        std::printf("[AUTO3] preview dialog buttons dlg=%d pop=%d -> %s\n",
                    dlgOk ? 1 : 0, popOk ? 1 : 0,
                    (dlgOk && popOk) ? "OK" : "FAIL");
    }
    // CheckBox 预览：caption 与深色 text 必须在浅色画布可见（不被剥离为引擎浅色默认）
    {
        auto cb = m_previewUi->FindControl(m_canvas->SelfTestIdOfType("check-box"));
        bool ok = cb.IsValid() && cb.GetString(PropertyNames::kCaption) == u8"复选框";
        if (cb.IsValid()) {
            const UIColor tc = cb.GetColor(PropertyNames::kText);
            ok = ok && tc.r == 0x33 && tc.g == 0x33 && tc.b == 0x33;
            void* ch = cb.GetPtr(PropertyNames::kCaptionLabel);
            Control cap = ch ? m_previewUi->FromHandle(ch) : Control();
            // caption Label 必须实际可见且带文本（CR20261212001 引擎 v1.4 修复；
            // 设计器临时兜底已移除，此处直接验证引擎解析结果）
            ok = ok && cap.IsValid() && cap.GetBool(PropertyNames::kVisible) &&
                 cap.GetString(PropertyNames::kCaption) == u8"复选框";
            // CheckBox 本体不应出现整块外框（仅勾选盒自身边框）
            ok = ok && !cb.GetBool(PropertyNames::kBorderVisible);
        }
        std::printf("[AUTO3] preview checkbox caption/border %s\n", ok ? "OK" : "FAIL");
    }
    // CR20261211003：组件实例 parts 预览（引擎 instantiate + 实例覆盖）
    {
        const std::string cid = m_canvas->SelfTestIdOfType("PreviewCard");
        auto title = m_previewUi->FindControl(cid + "__titleLabel");
        auto ok = m_previewUi->FindControl(cid + "__okBtn");
        bool okAll = title.IsValid() && ok.IsValid();
        if (okAll) {
            const UIColor tc = title.GetColor(PropertyNames::kText);
            const UIColor bg = ok.GetColor(PropertyNames::kBackground);
            const UIColor bs = ok.GetColor(PropertyNames::kBoxShadowColor);
            const UIColor bsh = ok.GetColor(PropertyNames::kBoxShadowColorHover);
            const UIColor bsp = ok.GetColor(PropertyNames::kBoxShadowColorPressed);
            const UIColor bsd = ok.GetColor(PropertyNames::kBoxShadowColorDisabled);
            std::printf("[AUTO3] part shadow on=%d box=(%d,%d,%d) states=(%d,%d,%d)\n",
                        ok.GetBool(PropertyNames::kShadow) ? 1 : 0,
                        bs.r, bs.g, bs.b, bsh.r, bsp.g, bsd.b);
            okAll = title.GetString(PropertyNames::kCaption) == "PartHello" &&
                    title.GetInt(PropertyNames::kFontSize) == 20 &&
                    title.GetEnum(PropertyNames::kAlign) == "mid-right" &&
                    tc.r == 0x11 && tc.g == 0x22 && tc.b == 0x33 &&
                    bg.r == 0x44 && bg.g == 0x55 && bg.b == 0x66 &&
                    ok.GetBool(PropertyNames::kShadow) &&
                    std::abs(ok.GetFloat(PropertyNames::kTextShadowBlur) - 4.0f) < 0.01f &&
                    bs.r == 0x11 && bs.g == 0x22 && bs.b == 0x33 &&
                    std::abs(ok.GetFloat(PropertyNames::kBoxShadowOffsetX) - 2.0f) < 0.01f &&
                    std::abs(ok.GetFloat(PropertyNames::kBoxShadowOffsetY) - 3.0f) < 0.01f &&
                    std::abs(ok.GetFloat(PropertyNames::kBoxShadowRadius) - 4.0f) < 0.01f &&
                    std::abs(ok.GetFloat(PropertyNames::kBoxShadowSpread) - 1.0f) < 0.01f &&
                    bsh.r == 0xAA && bsh.g == 0xBB && bsh.b == 0xCC &&
                    bsp.r == 0xDD && bsp.g == 0xEE && bsp.b == 0xFF &&
                    bsd.r == 0x01 && bsd.g == 0x02 && bsd.b == 0x03;
        }
        std::printf("[AUTO3] preview component parts %s\n", okAll ? "OK" : "FAIL");
    }
    // CR20261214003：模板根/Panel 叶 part 预览（$root + 直接子 Panel）
    {
        const std::string cid = m_canvas->SelfTestIdOfType("PanelCard");
        auto rootCtl = m_previewUi->FindControl(cid);
        auto bgCtl = m_previewUi->FindControl(cid + "__bg");
        bool ok = rootCtl.IsValid() && bgCtl.IsValid();
        if (ok) {
            const UIColor rb = rootCtl.GetColor(PropertyNames::kBackground);
            const UIColor bs = rootCtl.GetColor(PropertyNames::kBoxShadowColor);
            const UIColor bb = bgCtl.GetColor(PropertyNames::kBackground);
            ok = rb.r == 0x11 && rb.g == 0x22 && rb.b == 0x33 &&
                 bs.r == 0xAA && bs.g == 0xBB && bs.b == 0xCC &&
                 bb.r == 0x44 && bb.g == 0x55 && bb.b == 0x66 &&
                 !rootCtl.GetBool(PropertyNames::kBorderVisible);
        }
        std::printf("[AUTO3] preview root/panel parts %s\n", ok ? "OK" : "FAIL");
    }
    // CR20261215001/15002：11 类新叶 part 运行期预览回放
    {
        const std::string cid = m_canvas->SelfTestIdOfType("NewPartCard");
        auto part = [&](const char* suffix) {
            return m_previewUi->FindControl(cid + "__" + suffix);
        };
        auto colorIs = [](const UIColor& c, int r, int g, int b) {
            return c.r == r && c.g == g && c.b == b;
        };
        auto cb = part("cb");
        auto eb = part("eb");
        auto img = part("img");
        auto ani = part("ani");
        auto shp = part("shp");
        auto sld = part("sld");
        auto nud = part("nud");
        auto cmb = part("cmb");
        auto ta = part("ta");
        auto pb = part("pb");
        auto cp = part("cp");
        bool ok = !cid.empty() && cb.IsValid() && eb.IsValid() && img.IsValid() &&
                  ani.IsValid() && shp.IsValid() && sld.IsValid() && nud.IsValid() &&
                  cmb.IsValid() && ta.IsValid() && pb.IsValid() && cp.IsValid();
        if (ok) {
            ok = ok &&
                 cb.GetEnum(PropertyNames::kCheckState) == "indeterminate" &&
                 cb.GetBool(PropertyNames::kTriState) &&
                 colorIs(cb.GetColor(PropertyNames::kCheck), 0x11, 0x22, 0x33) &&
                 eb.GetString(PropertyNames::kTextContent) == "hi" &&
                 eb.GetInt(PropertyNames::kPasswordChar) == (int)'1' &&
                 eb.GetEnum(PropertyNames::kAlign) == "mid-right" &&
                 img.GetInt(PropertyNames::kAlpha) == 128 &&
                 img.GetEnum(PropertyNames::kScaleType) == "fit-center" &&
                 img.GetBool(PropertyNames::kMatchParentRect) &&
                 ani.GetBool(PropertyNames::kPlaying) &&
                 shp.GetEnum(PropertyNames::kShape) == "circle" &&
                 colorIs(shp.GetColor(PropertyNames::kFill), 0xAA, 0xBB, 0xCC) &&
                 std::fabs(shp.GetFloat(PropertyNames::kLineWidthProp) - 3.0f) < 0.01f &&
                 std::fabs(sld.GetFloat(PropertyNames::kTickInterval) - 7.0f) < 0.01f &&
                 std::fabs(sld.GetFloat(PropertyNames::kTrackThickness) - 4.0f) < 0.01f &&
                 sld.GetInt(PropertyNames::kLabelFontSize) == 16 &&
                 sld.GetEnum(PropertyNames::kThumbShape) == "circle" &&
                 colorIs(sld.GetColor(PropertyNames::kTrack), 0x01, 0x02, 0x03) &&
                 std::fabs(nud.GetFloat(PropertyNames::kValue) - 1.5f) < 0.01f &&
                 nud.GetInt(PropertyNames::kDecimals) == 2 &&
                 cmb.GetBool(PropertyNames::kEditable) &&
                 cmb.GetString(PropertyNames::kPlaceholder) == "p" &&
                 cmb.GetEnum(PropertyNames::kAlign) == "mid-right" &&
                 !ta.GetBool(PropertyNames::kWordWrap) &&
                 ta.GetInt(PropertyNames::kLineHeight) == 20 &&
                 ta.GetEnum(PropertyNames::kAlign) == "center" &&
                 pb.GetEnum(PropertyNames::kTextMode) == "custom" &&
                 pb.GetString(PropertyNames::kCustomText) == "C" &&
                 colorIs(pb.GetColor(PropertyNames::kProgress), 0xAA, 0xBB, 0xCC) &&
                 colorIs(cp.GetColor(PropertyNames::kClosedText), 0xFF, 0xEE, 0xDD) &&
                 colorIs(cp.GetColor(PropertyNames::kPopupBG), 0x11, 0x22, 0x33) &&
                 cp.GetInt(PropertyNames::kClosedFontSize) == 14;
            if (!ok) {
                std::printf("[AUTO3] new parts debug cb=%s eb=%s sld_ti=%.2f pb_mode=%s cp_fs=%d\n",
                            cb.GetEnum(PropertyNames::kCheckState).c_str(),
                            eb.GetEnum(PropertyNames::kAlign).c_str(),
                            sld.GetFloat(PropertyNames::kTickInterval),
                            pb.GetEnum(PropertyNames::kTextMode).c_str(),
                            cp.GetInt(PropertyNames::kClosedFontSize));
            }
        }
        std::printf("[AUTO3] preview new part types %s\n", ok ? "OK" : "FAIL");
    }
    // CR20261216001：组件实例整体缩放预览（等比 2x / 模板根 t=2 / 嵌套相乘）
    {
        auto centerColor = [](const std::vector<uint8_t>& buf, int w, int h,
                              int er, int eg, int eb) -> bool {
            if (w <= 0 || h <= 0) return false;
            const size_t idx = ((size_t)(h / 2) * (size_t)w + (size_t)(w / 2)) * 4;
            return std::abs((int)buf[idx] - er) <= 12 &&
                   std::abs((int)buf[idx + 1] - eg) <= 12 &&
                   std::abs((int)buf[idx + 2] - eb) <= 12;
        };
        static std::vector<uint8_t> sbuf((size_t)512 * 512 * 4);
        // 等比 2×：实例外部 R=200x100，模板 D=100x50，body 视觉 200x100
        {
            const std::string cid = m_canvas->SelfTestIdOfType("ScaleCard");
            auto root = m_previewUi->FindControl(cid);
            auto body = m_previewUi->FindControl(cid + "__body");
            bool ok = root.IsValid() && body.IsValid();
            if (ok) {
                const UIRect rr = root.GetRect();
                const UIRect br = body.GetRect();
                ok = std::fabs(rr.w - 200.0f) < 0.5f && std::fabs(rr.h - 100.0f) < 0.5f &&
                     std::fabs(root.GetScaleX() - 1.0f) < 0.001f &&
                     std::fabs(root.GetScaleY() - 1.0f) < 0.001f &&
                     std::fabs(br.w - 100.0f) < 0.5f && std::fabs(br.h - 50.0f) < 0.5f;
                int bw = 0, bh = 0;
                ok = ok && m_previewUi->CaptureControl(body, sbuf.data(), &bw, &bh) &&
                     bw == 200 && bh == 100 && centerColor(sbuf, bw, bh, 204, 51, 51);
                if (ok)
                    m_previewUi->SavePixelsToFile(sbuf.data(), bw, bh,
                                                  "Temp/preview_scale_card.bmp");
            }
            std::printf("[AUTO3] preview component scale 2x %s\n", ok ? "OK" : "FAIL");
        }
        // 模板根自有 scale=2：R=D=100x50，本地 t=2，body 视觉 200x100
        {
            const std::string cid = m_canvas->SelfTestIdOfType("TplScaleCard");
            auto root = m_previewUi->FindControl(cid);
            auto body = m_previewUi->FindControl(cid + "__body");
            bool ok = root.IsValid() && body.IsValid();
            if (ok) {
                const UIRect rr = root.GetRect();
                const UIRect br = body.GetRect();
                ok = std::fabs(rr.w - 100.0f) < 0.5f && std::fabs(rr.h - 50.0f) < 0.5f &&
                     std::fabs(root.GetScaleX() - 2.0f) < 0.001f &&
                     std::fabs(root.GetScaleY() - 2.0f) < 0.001f &&
                     std::fabs(br.w - 100.0f) < 0.5f && std::fabs(br.h - 50.0f) < 0.5f;
                int bw = 0, bh = 0;
                ok = ok && m_previewUi->CaptureControl(body, sbuf.data(), &bw, &bh) &&
                     bw == 200 && bh == 100 && centerColor(sbuf, bw, bh, 51, 204, 102);
            }
            std::printf("[AUTO3] preview component template t=2 %s\n", ok ? "OK" : "FAIL");
        }
        // 嵌套：外层 R=2×D_outer，内层 R_inner=1.5×D_inner → 内层 body 视觉 2×1.5×80=240
        {
            const std::string cid = m_canvas->SelfTestIdOfType("ScaleOuter");
            auto outer = m_previewUi->FindControl(cid);
            auto inner = m_previewUi->FindControl(cid + "__inner");
            auto body = m_previewUi->FindControl(cid + "__inner__body");
            bool ok = outer.IsValid() && inner.IsValid() && body.IsValid();
            if (ok) {
                const UIRect orr = outer.GetRect();
                const UIRect irr = inner.GetRect();
                const UIRect br = body.GetRect();
                ok = std::fabs(orr.w - 320.0f) < 0.5f && std::fabs(orr.h - 160.0f) < 0.5f &&
                     std::fabs(irr.w - 120.0f) < 0.5f && std::fabs(irr.h - 60.0f) < 0.5f &&
                     std::fabs(inner.GetScaleX() - 1.0f) < 0.001f &&
                     std::fabs(br.w - 80.0f) < 0.5f && std::fabs(br.h - 40.0f) < 0.5f;
                int bw = 0, bh = 0;
                ok = ok && m_previewUi->CaptureControl(body, sbuf.data(), &bw, &bh) &&
                     bw == 240 && bh == 120 && centerColor(sbuf, bw, bh, 51, 102, 204);
            }
            std::printf("[AUTO3] preview nested component scale %s\n", ok ? "OK" : "FAIL");
        }
    }
    // CR20261211005：预览标准加载 context-menu-id（普通目标由布局字段延迟绑定）
    {
        const std::string tid = m_canvas->SelfTestLastIdOfType("button");
        const std::string mid = m_canvas->SelfTestLastIdOfType("context-menu");
        auto target = m_previewUi->FindControl(tid);
        auto menu = m_previewUi->FindControl(mid);
        bool ok = target.IsValid() && menu.IsValid();
        if (ok) {
            const UIRect r = target.GetRect();
            const float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f;
            m_previewUi->PushMouseMove(cx, cy);
            m_previewUi->PushMouseButton(2, cx, cy, true);   // MouseButton::Right = 2
            m_previewUi->PushMouseButton(2, cx, cy, false);
            m_previewUi->ProcessEvents();
            m_previewUi->Update(0.0);
            ok = menu.GetBool(PropertyNames::kPopupVisible);
            if (ok) {
                // 菜单项存在性由右键弹出表示绑定成功；关闭后恢复隐藏
                m_previewUi->ContextMenuClose(menu);
                m_previewUi->Update(0.0);
                ok = !menu.GetBool(PropertyNames::kPopupVisible);
            }
        }
        std::printf("[AUTO3] preview context-menu-id bind %s\n", ok ? "OK" : "FAIL");
    }
    // F7.3：报告导出（预览截图）端到端——挂起待办（泵内 Present 前捕获 → 导出）
    m_reportPendingDir = "Temp/preview_report";
    m_reportPendingDelay = 2;
}

#ifdef _WIN32
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
// P0-105：未处理异常打印（偶发挂死——异常码/地址/模块偏移/栈回溯+符号行号 ✗）
static LONG WINAPI unhandledExceptionLog(EXCEPTION_POINTERS* info) {
    const auto* rec = info ? info->ExceptionRecord : nullptr;
    std::printf("[Crash] unhandled exception code=0x%08lX address=%p\n",
                rec ? (unsigned long)rec->ExceptionCode : 0ul,
                rec ? rec->ExceptionAddress : nullptr);
    if (rec && rec->ExceptionAddress) {
        HMODULE mod = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(rec->ExceptionAddress), &mod) && mod) {
            char path[MAX_PATH] = {0};
            GetModuleFileNameA(mod, path, MAX_PATH);
            std::printf("[Crash] module=%s offset=0x%llX\n", path,
                        static_cast<unsigned long long>(
                            reinterpret_cast<uintptr_t>(rec->ExceptionAddress) -
                            reinterpret_cast<uintptr_t>(mod)));
        }
    }
    void* frames[32] = {0};
    const USHORT n = RtlCaptureStackBackTrace(2, 32, frames, nullptr);
    HANDLE proc = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
    if (SymInitialize(proc, nullptr, TRUE)) {
        for (USHORT i = 0; i < n; ++i) {
            char symBuf[sizeof(SYMBOL_INFO) + 256] = {0};
            auto* si = reinterpret_cast<SYMBOL_INFO*>(symBuf);
            si->SizeOfStruct = sizeof(SYMBOL_INFO);
            si->MaxNameLen = 255;
            DWORD64 disp = 0;
            IMAGEHLP_LINE64 line{};
            line.SizeOfStruct = sizeof(line);
            DWORD lineDisp = 0;
            if (SymFromAddr(proc, reinterpret_cast<DWORD64>(frames[i]), &disp, si)) {
                if (SymGetLineFromAddr64(proc, reinterpret_cast<DWORD64>(frames[i]),
                                         &lineDisp, &line))
                    std::printf("[Crash]   #%d %s+0x%llX (%s:%lu)\n", i, si->Name,
                                static_cast<unsigned long long>(disp), line.FileName,
                                static_cast<unsigned long>(line.LineNumber));
                else
                    std::printf("[Crash]   #%d %s+0x%llX\n", i, si->Name,
                                static_cast<unsigned long long>(disp));
            } else {
                std::printf("[Crash]   #%d %p\n", i, frames[i]);
            }
        }
        SymCleanup(proc);
    }
    std::fflush(stdout);
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

namespace {
enum AutoProbeState : int {
    AP_INIT = 0,
    AP_A4_HOTKEY_OPEN_PRESS,
    AP_A4_HOTKEY_OPEN_VERIFY,
    AP_A4_HOTKEY_ROUTE_F5_PRESS,
    AP_A4_HOTKEY_ROUTE_F5_VERIFY,
    AP_A4_HOTKEY_ROUTE_UNDO_PRESS,
    AP_A4_HOTKEY_ROUTE_UNDO_VERIFY,
    AP_A4_HOTKEY_ROUTE_REDO_PRESS,
    AP_A4_HOTKEY_ROUTE_REDO_VERIFY,
    AP_A4_HOTKEY_ROUTE_JSON_PRESS,
    AP_A4_HOTKEY_ROUTE_JSON_VERIFY,
    AP_A4_HOTKEY_ROUTE_JSON_CLOSE_WAIT,
    AP_A4_FOCUS_DIALOG_OPEN,
    AP_A4_FOCUS_DIALOG_CLICK,
    AP_A4_FOCUS_DIALOG_FOCUS_VERIFY,
    AP_A4_FOCUS_DIALOG_MENU_DISABLED_VERIFY,
    AP_A4_FOCUS_DIALOG_TEXT_VERIFY,
    AP_A4_FOCUS_DIALOG_UNDO_KEY_VERIFY,
    AP_A4_FOCUS_DIALOG_ESC_VERIFY,
    AP_A4_FOCUS_DIALOG_MENU_RESTORE_VERIFY,
    AP_A4_FOCUS_CP_CREATE,
    AP_A4_FOCUS_CP_OPEN_VERIFY,
    AP_A4_FOCUS_CP_CLOSED_VERIFY,
    AP_A4_FOCUS_CP_UNDO_VERIFY,
    AP_A4_FOCUS_CP_REDO_VERIFY,
    AP_A4_FOCUS_VPCP_CREATE,
    AP_A4_FOCUS_VPCP_OPEN_WAIT,
    AP_A4_FOCUS_VPCP_OPEN_VERIFY,
    AP_A4_FOCUS_VPCP_CLOSED_WAIT,
    AP_A4_FOCUS_VPCP_CLOSED_VERIFY,
    AP_A4_FOCUS_VPCP_UNDO_VERIFY,
    AP_A4_FOCUS_VPCP_REDO_VERIFY,
    AP_A4_FOCUS_CP_CLEANUP,
    AP_A4_FOCUS_EDITOR_CLICK,
    AP_A4_FOCUS_EDITOR_FOCUS_VERIFY,
    AP_A4_FOCUS_HIDDEN_UNDO_PRESS,
    AP_A4_FOCUS_HIDDEN_UNDO_VERIFY,
    AP_A4_FOCUS_REDO_SHIFT_Y_PRESS,
    AP_A4_FOCUS_REDO_SHIFT_Y_VERIFY,
    AP_A4_FOCUS_REDO_SHIFT_Z_PRESS,
    AP_A4_FOCUS_REDO_SHIFT_Z_VERIFY,
    AP_A4_FOCUS_EDITOR_REOPEN,
    AP_A4_ENGINE_QUIT_POST,
    AP_A4_ENGINE_QUIT_CONFIRM,
    AP_A4_ENGINE_QUIT_CANCEL_WAIT,
    AP_A4_CLOSE1_POST,
    AP_A4_CLOSE1_CONFIRM,
    AP_A4_CANCEL_WAIT,
    AP_A4_CLOSE2_POST,
    AP_A4_CLOSE2_CONFIRM,
    AP_A4_SAVE_EXIT_WAIT,
    AP_A5_INIT,
    AP_A5_CLOSE_POST,
    AP_A5_CONFIRM,
    AP_A5_DISCARD_WAIT,
    AP_A6_INIT,
    AP_A6_CLOSE_POST,
    AP_A6_CONFIRM1,
    AP_A6_CONFLICT1_WAIT,
    AP_A6_CONFLICT1_ESC_WAIT,
    AP_A6_RESUME1_WAIT,
    AP_A6_CONFLICT2_WAIT,
    AP_A6_RESUME2_WAIT,
    AP_A6_CONFLICT3_WAIT,
    AP_A6_OVERWRITE_EXIT_WAIT,
    AP_A7_INIT,
    AP_A7_CONFIRM_CANCEL,
    AP_A7_CANCEL_WAIT,
    AP_A7_CLOSE2_POST,
    AP_A7_SAVE_WAIT,
    AP_DONE,
};

bool probeButtonHasThemeStates(const Control& b) {
    if (!b.IsValid()) return false;
    const UIStateColor bg = b.GetStateColor(PropertyNames::kBackground);
    const UIStateColor bd = b.GetStateColor(PropertyNames::kBorder);
    const UIStateColor tx = b.GetStateColor(PropertyNames::kText);
    return bg.normal.r == 0x2D && bg.normal.g == 0x34 && bg.normal.b == 0x40 &&
           bg.hover.r == 0x4C && bg.hover.g == 0x8D && bg.hover.b == 0xFF &&
           bg.pressed.r == 0x3B && bg.pressed.g == 0x73 && bg.pressed.b == 0xD1 &&
           bg.disabled.r == 0x2B && bg.disabled.g == 0x30 && bg.disabled.b == 0x38 &&
           bd.normal.r == 0x3C && bd.hover.r == 0x6A && bd.pressed.r == 0x3B &&
           tx.normal.r == 0xDC && tx.hover.r == 0xFF && tx.pressed.r == 0xFF &&
           b.GetBool(PropertyNames::kBorderVisible);
}

void probePopupCenter(const App& app, float& cx, float& cy, void* uiPtr) {
    (void)app;
    UIRect rr{0.0f, 0.0f, 1920.0f, 1080.0f};
    auto* ui = static_cast<UICornerstone::UICornerstone*>(uiPtr);
    if (ui) {
        auto root = ui->Root();
        if (root.IsValid()) rr = root.GetRect();
    }
    cx = rr.x + rr.w * 0.5f;
    cy = rr.y + rr.h * 0.5f;
}
}  // namespace

bool App::autoProbeExpect(bool ok, const char* name, const std::string& detail) {
    if (ok) {
        ++m_autoProbePass;
        std::printf("[AUTO%d] %s ... OK\n", m_autoProbeMode, name);
    } else {
        ++m_autoProbeFail;
        if (detail.empty())
            std::printf("[AUTO%d] %s ... FAIL\n", m_autoProbeMode, name);
        else
            std::printf("[AUTO%d] %s ... FAIL : %s\n", m_autoProbeMode, name, detail.c_str());
    }
    std::fflush(stdout);
    return ok;
}

bool App::autoProbeConfirmDialogVisible() const {
    return m_exitConfirmDlg.IsValid() &&
           m_exitConfirmDlg.GetBool(PropertyNames::kPopupVisible);
}

void App::autoProbeClickButton(const Control& dlg, const Control& btn, const char* label) {
    if (!m_ui || !dlg.IsValid() || !btn.IsValid()) return;
    const UIRect dr = dlg.GetRect();
    const UIRect br = btn.GetRect();
    const float cx = dr.x + br.x + br.w * 0.5f;
    const float cy = dr.y + br.y + br.h * 0.5f;
    std::printf("[AUTO%d] click %s at (%.0f,%.0f) dialog=(%.0f,%.0f,%.0f,%.0f) button=(%.0f,%.0f,%.0f,%.0f)\n",
                m_autoProbeMode, label, cx, cy,
                dr.x, dr.y, dr.w, dr.h, br.x, br.y, br.w, br.h);
    std::fflush(stdout);
    m_ui->PushMouseButton(1, cx, cy, true);
    m_ui->PushMouseButton(1, cx, cy, false);
}

bool App::autoProbePrepareProject(const std::string& projectName, const std::string& marker) {
    if (!m_canvas || !m_ui) {
        autoProbeExpect(false, "prepare-env", "canvas/ui null");
        return false;
    }
    const std::string parent = "Temp/stage2_exit_probe";
    const std::string projectDir = parent + "/" + projectName;
    std::error_code ec;
    std::filesystem::remove_all(appFsPath(projectDir), ec);
    if (ec) {
        autoProbeExpect(false, "prepare-clean-project", ec.message());
        return false;
    }
    std::filesystem::create_directories(appFsPath(parent), ec);
    if (ec) {
        autoProbeExpect(false, "prepare-parent", ec.message());
        return false;
    }
    bool allOk = true;
    std::string err;
    const bool created = m_canvas->CreateProject(parent, projectName, "c", err);
    if (!autoProbeExpect(created, "prepare-create-project", err)) allOk = false;
    if (!created) return false;
    m_dirty = false;   // 隔离 CreateProject/OpenProject 内部 SetCanvasSize 的 dirtyFn 影响
    updateWindowTitle();
    const bool opened = m_canvas->OpenCodeEditor("src/events.c", "");
    if (!autoProbeExpect(opened, "prepare-open-editor", "OpenCodeEditor failed")) allOk = false;
    if (!opened) return false;
    CodeEditor& ed = m_canvas->CodeEditorWindow();
    std::string cur = ed.TextOf("src/events.c");
    if (!cur.empty() && cur.back() != '\n') cur.push_back('\n');
    cur += marker + "\n";
    if (!autoProbeExpect(ed.SetText("src/events.c", cur), "prepare-append-marker", "SetText failed")) allOk = false;
    if (!autoProbeExpect(m_canvas->HasUnsavedSourceChanges() && ed.IsDirty("src/events.c"),
                         "prepare-dirty", "buffer not dirty")) allOk = false;
    std::string disk;
    const bool readOk = appReadFileBytes(projectDir + "/src/events.c", disk);
    if (!autoProbeExpect(readOk && disk.find(marker) == std::string::npos,
                         "prepare-disk-clean",
                         readOk ? std::string("marker unexpectedly on disk") : std::string("read events.c failed")))
        allOk = false;
    m_autoProbeMarker = marker;
    m_autoProbeProjectDir = projectDir;
    return allOk && m_autoProbeFail == 0;
}

bool App::autoProbePrepareCleanProject(const std::string& projectName) {
    if (!m_canvas || !m_ui) {
        autoProbeExpect(false, "prepare-clean-env", "canvas/ui null");
        return false;
    }
    const std::string parent = "Temp/stage2_exit_probe";
    const std::string projectDir = parent + "/" + projectName;
    std::error_code ec;
    std::filesystem::remove_all(appFsPath(projectDir), ec);
    if (ec) {
        autoProbeExpect(false, "prepare-clean-remove", ec.message());
        return false;
    }
    std::filesystem::create_directories(appFsPath(parent), ec);
    if (ec) {
        autoProbeExpect(false, "prepare-clean-parent", ec.message());
        return false;
    }
    bool allOk = true;
    m_canvas->NewProject();
    m_dirty = false;
    std::string err;
    const bool created = m_canvas->CreateProject(parent, projectName, "c", err);
    if (!autoProbeExpect(created, "prepare-clean-project", err))
        allOk = false;
    if (created) {
        m_dirty = false;
        updateWindowTitle();
    }
    if (!autoProbeExpect(m_canvas->IsProjectMode() && !m_dirty &&
                         !m_canvas->HasUnsavedSourceChanges(),
                         "prepare-clean-state", "project not clean after create"))
        allOk = false;
    return allOk && m_autoProbeFail == 0;
}

void App::autoProbeAbort(const std::string& why) {
    if (m_autoProbeAborting) return;
    if (!why.empty()) std::printf("[AUTO%d] abort : %s\n", m_autoProbeMode, why.c_str());
    std::fflush(stdout);
    m_autoProbeAborting = true;
    m_autoProbeAbortWait = kAutoProbeAbortCleanupFrames;
    m_sdl.clearSyntheticKeys();
    m_sdl.useSyntheticKeyboard = false;
    closePreviewWindow();
    hideExitConfirmDialog();
    m_exitConfirmSuspended = false;
    if (m_canvas) {
        CodeEditor& ed = m_canvas->CodeEditorWindow();
        if (ed.IsSaveConflictPromptOpen()) ed.CancelSaveConflict();
        if (ed.IsExternalChangePromptOpen()) ed.ResolveExternalKeepAll();
    }
    if (m_ui) {
        // 清理可能残留的原始 JSON 对话框（ESC 取消）
        m_ui->PushKey(kProbeKeyEscape, 0, true);
        m_ui->PushKey(kProbeKeyEscape, 0, false);
    }
}

void App::autoProbeFinish(bool ok) {
    if (m_autoProbeDone) return;
    m_autoProbeDone = true;
    m_sdl.clearSyntheticKeys();
    m_sdl.useSyntheticKeyboard = false;
    const bool pass = ok && m_autoProbeFail == 0;
    std::printf("[AUTO%d] summary pass=%d fail=%d -> %s\n",
                m_autoProbeMode, m_autoProbePass, m_autoProbeFail,
                pass ? "OK" : "FAIL");
    std::fflush(stdout);
    m_exitRequested = true;
}

void App::autoProbeTick(int frame, bool deadlineReached) {
    (void)frame;
    if (m_autoProbeMode == 0 || m_autoProbeDone) return;
    if (m_autoProbeAborting) {
        if (deadlineReached || --m_autoProbeAbortWait <= 0) {
            autoProbeFinish(false);
            m_autoProbeState = AP_DONE;
        }
        return;
    }
    if (deadlineReached) {
        autoProbeExpect(false, "probe-timeout", "deadline reached");
        autoProbeAbort("timeout");
        autoProbeFinish(false);
        m_autoProbeState = AP_DONE;
        return;
    }
    switch (m_autoProbeState) {
    case AP_INIT: {
        // auto=4：准备 exitproj_c、打开 events.c 追加标记置 dirty、建立撤销基线
        if (m_ui) {
            m_ui->SetWindowVisible(false);
            m_startupBringFrontPending = false;
        }
        // 转换旧 .csd 默认工程名 + 工程对话框字体/按钮三态探针（不落工程）
        {
            const std::string probeDir = "Temp/stage2_convert_probe";
            std::error_code ec;
            std::filesystem::create_directories(appFsPath(probeDir), ec);
            const std::string legacyPath = probeDir + "/old_proj.csd";
            const bool saved = m_canvas && m_canvas->SaveProject(legacyPath);
            if (autoProbeExpect(saved, "convert-probe-save-legacy", "SaveProject failed")) {
                openProjectDialog(ProjectDialogMode::Convert);
                const std::string defName = m_projName.IsValid()
                    ? m_projName.GetString(PropertyNames::kTextContent) : std::string();
                autoProbeExpect(defName == "old_proj", "convert-default-name-old-project",
                                "default name='" + defName + "'");
                autoProbeExpect(m_projName.IsValid() &&
                                m_projName.GetString(PropertyNames::kFont) == DialogStyle::kFontName &&
                                m_projName.GetInt(PropertyNames::kFontSize) == 16 &&
                                m_projHint.IsValid() &&
                                m_projHint.GetString(PropertyNames::kFont) == DialogStyle::kFontName &&
                                m_projHint.GetInt(PropertyNames::kFontSize) == 16,
                                "project-dialog-font-16", "project dialog font mismatch");
                Control confirmBtn = m_ui
                    ? m_ui->FromHandle(m_projDlg.GetPtr(PropertyNames::kConfirmButton)) : Control();
                Control cancelBtn = m_ui
                    ? m_ui->FromHandle(m_projDlg.GetPtr(PropertyNames::kCancelButton)) : Control();
                autoProbeExpect(probeButtonHasThemeStates(confirmBtn) &&
                                probeButtonHasThemeStates(cancelBtn),
                                "project-dialog-buttons-hover-pressed", "button state colors missing");
                const UIColor dbg = m_projDlg.GetColor(PropertyNames::kBackground);
                autoProbeExpect(dbg.r == 0x25 && dbg.g == 0x2B && dbg.b == 0x35,
                                "project-dialog-panel-style", "dialog background mismatch");
                if (m_projDlg.IsValid()) m_projDlg.SetBool(PropertyNames::kVisible, false);
            }
            if (m_canvas) m_canvas->NewProject();
        }
        if (!autoProbePrepareProject("exitproj_c", "/* stage2_auto4_exit_marker */")) {
            autoProbeAbort("prepare failed");
            return;
        }
        if (m_canvas) m_canvas->SetCanvasSize(kAutoLayoutProbeW, kAutoLayoutProbeH);
        if (!autoProbeExpect(m_canvas && m_dirty &&
                             m_canvas->GetCanvasW() == kAutoLayoutProbeW &&
                             m_canvas->GetCanvasH() == kAutoLayoutProbeH,
                             "probe-layout-dirty", "canvas dirty/size not set")) {
            autoProbeAbort("layout dirty");
            return;
        }
        if (!autoProbeExpect(m_canvas && m_canvas->CanUndo() && !m_canvas->CanRedo(),
                             "hotkey-baseline-undo", "canvas undo baseline not ready")) {
            autoProbeAbort("undo baseline");
            return;
        }
        m_sdl.clearSyntheticKeys();
        m_sdl.useSyntheticKeyboard = true;
        m_autoProbeState = AP_A4_HOTKEY_OPEN_PRESS;
        return;
    }
    case AP_A4_HOTKEY_OPEN_PRESS: {
        m_sdl.clearSyntheticKeys();
        m_sdl.setSyntheticKey(kProbeKeyF5, true);
        m_sdl.setSyntheticKey(kProbeKeyLCtrl, true);
        m_sdl.setSyntheticKey(kProbeKeyZ, true);
        m_sdl.setSyntheticKey(kProbeKeyY, true);
        m_sdl.setSyntheticKey(kProbeKeyJ, true);
        m_autoProbeState = AP_A4_HOTKEY_OPEN_VERIFY;
        return;
    }
    case AP_A4_HOTKEY_OPEN_VERIFY: {
        bool ok = true;
        if (!autoProbeExpect(m_previewUi == nullptr, "hotkey-open-f5-no-preview",
                             "preview opened while editor visible")) ok = false;
        if (!autoProbeExpect(m_canvas && m_canvas->CanUndo() && !m_canvas->CanRedo(),
                             "hotkey-open-undo-redo-unchanged",
                             "canvas undo/redo changed while editor visible")) ok = false;
        if (!autoProbeExpect(m_canvas && m_canvas->HasUnsavedSourceChanges() &&
                             m_canvas->CodeEditorWindow().IsDirty("src/events.c"),
                             "hotkey-open-buffer-intact", "editor dirty buffer lost")) ok = false;
        m_sdl.clearSyntheticKeys();
        if (m_canvas) m_canvas->CodeEditorWindow().Hide();
        if (!autoProbeExpect(m_canvas && !m_canvas->IsCodeEditorOpen(),
                             "hotkey-open-editor-hidden", "editor still open after Hide")) ok = false;
        float cx = 0.0f, cy = 0.0f;
        probePopupCenter(*this, cx, cy, m_ui.get());
        if (!autoProbeExpect(m_ui && !m_ui->IsPointInVisiblePopup(cx, cy),
                             "hotkey-open-json-not-opened",
                             "popup remains at center after hiding editor (Ctrl+J leaked)")) ok = false;
        m_autoProbeHotkeyOpenOk = ok;
        if (!ok) {
            std::printf("[AUTO4] hotkey-gating editor-open=0 route-recovery=0 -> FAIL\n");
            std::fflush(stdout);
            autoProbeAbort("hotkey open-stage failed");
            return;
        }
        m_autoProbeState = AP_A4_HOTKEY_ROUTE_F5_PRESS;
        return;
    }
    case AP_A4_HOTKEY_ROUTE_F5_PRESS: {
        m_sdl.clearSyntheticKeys();
        m_sdl.setSyntheticKey(kProbeKeyF5, true);
        m_autoProbeState = AP_A4_HOTKEY_ROUTE_F5_VERIFY;
        return;
    }
    case AP_A4_HOTKEY_ROUTE_F5_VERIFY: {
        bool ok = true;
        if (!autoProbeExpect(m_previewUi != nullptr, "hotkey-route-f5-preview-opened",
                             "F5 did not open preview after editor hidden")) ok = false;
        m_sdl.clearSyntheticKeys();
        closePreviewWindow();
        if (!autoProbeExpect(m_previewUi == nullptr, "hotkey-route-f5-preview-closed",
                             "preview not closed")) ok = false;
        m_autoProbeHotkeyRouteOk = ok;
        if (!ok) {
            std::printf("[AUTO4] hotkey-gating editor-open=%d route-recovery=0 -> FAIL\n",
                        m_autoProbeHotkeyOpenOk ? 1 : 0);
            std::fflush(stdout);
            autoProbeAbort("hotkey route F5 failed");
            return;
        }
        m_autoProbeState = AP_A4_HOTKEY_ROUTE_UNDO_PRESS;
        return;
    }
    case AP_A4_HOTKEY_ROUTE_UNDO_PRESS: {
        m_sdl.clearSyntheticKeys();
        m_sdl.setSyntheticKey(kProbeKeyLCtrl, true);
        m_sdl.setSyntheticKey(kProbeKeyZ, true);
        m_autoProbeState = AP_A4_HOTKEY_ROUTE_UNDO_VERIFY;
        return;
    }
    case AP_A4_HOTKEY_ROUTE_UNDO_VERIFY: {
        bool ok = true;
        if (!autoProbeExpect(m_canvas && !m_canvas->CanUndo() && m_canvas->CanRedo(),
                             "hotkey-route-ctrlz-undo",
                             "Ctrl+Z did not trigger canvas Undo after editor hidden")) ok = false;
        m_sdl.clearSyntheticKeys();
        m_autoProbeHotkeyRouteOk = m_autoProbeHotkeyRouteOk && ok;
        if (!ok) {
            std::printf("[AUTO4] hotkey-gating editor-open=%d route-recovery=0 -> FAIL\n",
                        m_autoProbeHotkeyOpenOk ? 1 : 0);
            std::fflush(stdout);
            autoProbeAbort("hotkey route Ctrl+Z failed");
            return;
        }
        m_autoProbeState = AP_A4_HOTKEY_ROUTE_REDO_PRESS;
        return;
    }
    case AP_A4_HOTKEY_ROUTE_REDO_PRESS: {
        m_sdl.clearSyntheticKeys();
        m_sdl.setSyntheticKey(kProbeKeyLCtrl, true);
        m_sdl.setSyntheticKey(kProbeKeyY, true);
        m_autoProbeState = AP_A4_HOTKEY_ROUTE_REDO_VERIFY;
        return;
    }
    case AP_A4_HOTKEY_ROUTE_REDO_VERIFY: {
        bool ok = true;
        if (!autoProbeExpect(m_canvas && m_canvas->CanUndo() && !m_canvas->CanRedo(),
                             "hotkey-route-ctrly-redo",
                             "Ctrl+Y did not trigger canvas Redo after editor hidden")) ok = false;
        m_sdl.clearSyntheticKeys();
        m_autoProbeHotkeyRouteOk = m_autoProbeHotkeyRouteOk && ok;
        if (!ok) {
            std::printf("[AUTO4] hotkey-gating editor-open=%d route-recovery=0 -> FAIL\n",
                        m_autoProbeHotkeyOpenOk ? 1 : 0);
            std::fflush(stdout);
            autoProbeAbort("hotkey route Ctrl+Y failed");
            return;
        }
        m_autoProbeState = AP_A4_HOTKEY_ROUTE_JSON_PRESS;
        return;
    }
    case AP_A4_HOTKEY_ROUTE_JSON_PRESS: {
        m_sdl.clearSyntheticKeys();
        m_sdl.setSyntheticKey(kProbeKeyLCtrl, true);
        m_sdl.setSyntheticKey(kProbeKeyJ, true);
        m_autoProbeState = AP_A4_HOTKEY_ROUTE_JSON_VERIFY;
        return;
    }
    case AP_A4_HOTKEY_ROUTE_JSON_VERIFY: {
        // 2026-12-25：原始 JSON 改为工作区代码编辑器虚拟文档（不再弹独立编辑窗）
        const std::string rawKey = "virtual://raw-json/layout";
        const bool rawOpen = m_canvas && m_canvas->IsCodeEditorOpen() &&
                             m_canvas->CodeEditorWindow().HasTab(rawKey);
        const bool ok = autoProbeExpect(rawOpen, "hotkey-route-ctrlj-raw-json-opened",
                                        "Ctrl+J did not open raw JSON virtual doc after editor hidden");
        m_sdl.clearSyntheticKeys();
        m_autoProbeHotkeyRouteOk = m_autoProbeHotkeyRouteOk && ok;
        if (!ok) {
            std::printf("[AUTO4] hotkey-gating editor-open=%d route-recovery=0 -> FAIL\n",
                        m_autoProbeHotkeyOpenOk ? 1 : 0);
            std::fflush(stdout);
            autoProbeAbort("hotkey route Ctrl+J failed");
            return;
        }
        std::string jerr;
        if (m_canvas) m_canvas->CodeEditorWindow().CloseTab(rawKey, true, jerr);
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A4_HOTKEY_ROUTE_JSON_CLOSE_WAIT;
        return;
    }
    case AP_A4_HOTKEY_ROUTE_JSON_CLOSE_WAIT: {
        const std::string rawKey = "virtual://raw-json/layout";
        if (m_canvas && m_canvas->CodeEditorWindow().HasTab(rawKey)) {
            // 虚拟文档标签关闭随事件更新，按帧等待关闭
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "hotkey-route-ctrlj-raw-json-closed",
                                "raw JSON virtual tab did not close");
                std::printf("[AUTO4] hotkey-gating editor-open=%d route-recovery=0 -> FAIL\n",
                            m_autoProbeHotkeyOpenOk ? 1 : 0);
                std::fflush(stdout);
                autoProbeAbort("raw JSON virtual tab did not close");
            }
            return;
        }
        bool ok = true;
        autoProbeExpect(true, "hotkey-route-ctrlj-raw-json-closed", std::string());
        if (!autoProbeExpect(m_canvas && m_canvas->OpenCodeEditor("", ""),
                             "hotkey-route-editor-reopened", "OpenCodeEditor failed")) ok = false;
        if (!autoProbeExpect(m_canvas && m_canvas->IsCodeEditorOpen() &&
                             m_canvas->CodeEditorWindow().IsDirty("src/events.c"),
                             "hotkey-route-buffer-dirty-retained", "dirty buffer lost")) ok = false;
        m_autoProbeHotkeyRouteOk = m_autoProbeHotkeyRouteOk && ok;
        m_sdl.clearSyntheticKeys();
        m_sdl.useSyntheticKeyboard = false;
        const bool hkOk = m_autoProbeHotkeyOpenOk && m_autoProbeHotkeyRouteOk;
        std::printf("[AUTO4] hotkey-gating editor-open=%d route-recovery=%d -> %s\n",
                    m_autoProbeHotkeyOpenOk ? 1 : 0,
                    m_autoProbeHotkeyRouteOk ? 1 : 0,
                    hkOk ? "OK" : "FAIL");
        std::fflush(stdout);
        if (!hkOk) {
            autoProbeAbort("hotkey route recovery failed");
            return;
        }
        m_autoProbeState = AP_A4_FOCUS_DIALOG_OPEN;
        return;
    }
    case AP_A4_FOCUS_DIALOG_OPEN: {
        m_sdl.clearSyntheticKeys();
        m_sdl.useSyntheticKeyboard = true;
        if (m_canvas) m_canvas->CodeEditorWindow().Hide();
        openProjectDialog(ProjectDialogMode::New);
        m_autoProbeState = AP_A4_FOCUS_DIALOG_CLICK;
        return;
    }
    case AP_A4_FOCUS_DIALOG_CLICK: {
        const bool ready = m_ui && m_projDlg.IsValid() &&
                           m_projDlg.GetBool(PropertyNames::kPopupVisible) &&
                           m_projName.IsValid();
        if (!autoProbeExpect(ready, "focus-dialog-open",
                             "project dialog not visible for focus route probe")) {
            autoProbeAbort("focus dialog open");
            return;
        }
        const UIRect dr = m_projDlg.GetRect();
        const UIRect er = m_projName.GetRect();
        const float x = dr.x + er.x + er.w * 0.5f;
        const float y = dr.y + er.y + er.h * 0.5f;
        m_ui->PushMouseButton(1, x, y, true);
        m_ui->PushMouseButton(1, x, y, false);
        m_autoProbeState = AP_A4_FOCUS_DIALOG_FOCUS_VERIFY;
        return;
    }
    case AP_A4_FOCUS_DIALOG_FOCUS_VERIFY: {
        const UICornerstone::FocusedEditInfo info = m_ui->GetFocusedEditInfo();
        const bool focusOk = info.IsEditControl() &&
                             info.control.Handle() == m_projName.Handle();
        autoProbeExpect(focusOk, "focus-dialog-edit-focused",
                        "project name input not focused by click");
        if (!focusOk) {
            autoProbeAbort("focus dialog click");
            return;
        }
        m_autoProbeState = AP_A4_FOCUS_DIALOG_MENU_DISABLED_VERIFY;
        return;
    }
    case AP_A4_FOCUS_DIALOG_MENU_DISABLED_VERIFY: {
        Control miUndo = m_ui->FindControl("miUndo");
        const bool menuDisabledOk =
            m_canvas && m_canvas->CanUndo() && !m_canvas->CanRedo() &&
            miUndo.IsValid() && !miUndo.GetBool(PropertyNames::kEnabled);
        autoProbeExpect(menuDisabledOk, "focus-dialog-menu-undo-disabled",
                        "menu undo state ignored focused text control");
        if (!menuDisabledOk) {
            autoProbeAbort("focus dialog menu state");
            return;
        }
        const int nameLen = (int)m_projName.GetString(PropertyNames::kTextContent).size();
        m_ui->EditBoxSetSelection(m_projName, 0, nameLen);
        m_ui->PushTextInput("x");
        m_autoProbeState = AP_A4_FOCUS_DIALOG_TEXT_VERIFY;
        return;
    }
    case AP_A4_FOCUS_DIALOG_TEXT_VERIFY: {
        const bool textOk = m_projName.GetString(PropertyNames::kTextContent) == "x" &&
                            m_ui->EditBoxCanUndo(m_projName);
        autoProbeExpect(textOk, "focus-dialog-typed-history",
                        "typed text/history missing in project name input");
        if (!textOk) {
            autoProbeAbort("focus dialog text state");
            return;
        }
        m_sdl.clearSyntheticKeys();
        m_sdl.setSyntheticKey(kProbeKeyLCtrl, true);
        m_sdl.setSyntheticKey(kProbeKeyZ, true);
        m_autoProbeState = AP_A4_FOCUS_DIALOG_UNDO_KEY_VERIFY;
        return;
    }
    case AP_A4_FOCUS_DIALOG_UNDO_KEY_VERIFY: {
        Control miUndo = m_ui->FindControl("miUndo");
        const bool menuOk = miUndo.IsValid() && miUndo.GetBool(PropertyNames::kEnabled);
        autoProbeExpect(menuOk, "focus-dialog-menu-undo-enabled",
                        "menu undo state not enabled for editable text focus");
        const bool canvasKept =
            m_canvas && m_canvas->CanUndo() && !m_canvas->CanRedo() &&
            m_projName.GetString(PropertyNames::kTextContent) == "x";
        autoProbeExpect(canvasKept, "focus-dialog-synthetic-ctrlz-keeps-canvas",
                        "synthetic Ctrl+Z in text focus undid canvas");
        m_sdl.clearSyntheticKeys();
        if (!menuOk || !canvasKept) {
            autoProbeAbort("focus dialog ctrlz");
            return;
        }
        const bool menuAct = performUndoRedo(false, true);
        const bool menuRouted =
            menuAct && m_projName.GetString(PropertyNames::kTextContent) == "MyProject" &&
            m_canvas && m_canvas->CanUndo() && !m_canvas->CanRedo();
        autoProbeExpect(menuRouted, "focus-dialog-menu-undo-routes-text",
                        "menu undo did not route to focused text only");
        if (!menuRouted) {
            autoProbeAbort("focus dialog menu route");
            return;
        }
        m_ui->PushKey(kProbeKeyEscape, 0, true);
        m_ui->PushKey(kProbeKeyEscape, 0, false);
        m_autoProbeState = AP_A4_FOCUS_DIALOG_ESC_VERIFY;
        return;
    }
    case AP_A4_FOCUS_DIALOG_ESC_VERIFY: {
        const bool ok = m_projDlg.IsValid() &&
                        !m_projDlg.GetBool(PropertyNames::kPopupVisible);
        autoProbeExpect(ok, "focus-dialog-esc-closes-dialog",
                        "Escape did not close project dialog");
        if (!ok) {
            autoProbeAbort("focus dialog escape");
            return;
        }
        m_autoProbeState = AP_A4_FOCUS_DIALOG_MENU_RESTORE_VERIFY;
        return;
    }
    case AP_A4_FOCUS_DIALOG_MENU_RESTORE_VERIFY: {
        const UICornerstone::FocusedEditInfo info = m_ui->GetFocusedEditInfo();
        Control miUndo = m_ui->FindControl("miUndo");
        const bool ok = !info.IsEditControl() &&
                        miUndo.IsValid() && miUndo.GetBool(PropertyNames::kEnabled) &&
                        m_canvas && m_canvas->CanUndo() && !m_canvas->CanRedo();
        autoProbeExpect(ok, "focus-dialog-menu-canvas-state-restored",
                        "stale edit focus or menu undo state not restored after dialog close");
        if (!ok) {
            autoProbeAbort("focus dialog menu restore");
            return;
        }
        m_autoProbeState = AP_A4_FOCUS_CP_CREATE;
        return;
    }
    case AP_A4_FOCUS_CP_CREATE: {
        m_sdl.clearSyntheticKeys();
        m_autoFocusColorPicker = DialogFocus::createTrackedColorPicker(
            m_ui.get(), 20, 620, 80, 30, "#11223344");
        const bool created = m_autoFocusColorPicker.IsValid() && m_canvas &&
                             !m_canvas->IsCodeEditorOpen();
        autoProbeExpect(created, "focus-colorpicker-created",
                        "temporary tracked ColorPicker not created");
        if (!created) {
            autoProbeAbort("focus colorpicker create");
            return;
        }
        m_ui->PushMouseButton(1, 60, 635, true);
        m_ui->PushMouseButton(1, 60, 635, false);
        m_autoProbeState = AP_A4_FOCUS_CP_OPEN_VERIFY;
        return;
    }
    case AP_A4_FOCUS_CP_OPEN_VERIFY: {
        const UICornerstone::FocusedEditInfo info = m_ui->GetFocusedEditInfo();
        const bool open = m_autoFocusColorPicker.IsValid() &&
                          m_autoFocusColorPicker.GetBool(PropertyNames::kPopupVisible) &&
                          info.IsEditControl() && !DialogFocus::isStaleColorPickerFocus(m_ui.get(), info.control);
        autoProbeExpect(open, "focus-colorpicker-popup-open-hex-focus",
                        "ColorPicker popup did not focus internal hex edit");
        if (!open) {
            autoProbeAbort("focus colorpicker open");
            return;
        }
        m_ui->PushKey(kProbeKeyEscape, 0, true);
        m_ui->PushKey(kProbeKeyEscape, 0, false);
        m_autoProbeState = AP_A4_FOCUS_CP_CLOSED_VERIFY;
        return;
    }
    case AP_A4_FOCUS_CP_CLOSED_VERIFY: {
        const UICornerstone::FocusedEditInfo info = m_ui->GetFocusedEditInfo();
        const bool closed = m_autoFocusColorPicker.IsValid() &&
                            !m_autoFocusColorPicker.GetBool(PropertyNames::kPopupVisible);
        const bool ignored = !isFocusedTextControl(info);
        autoProbeExpect(closed && info.IsEditControl() && ignored,
                        "focus-colorpicker-hidden-hex-focus-ignored",
                        "hidden ColorPicker hex focus still treated as text control");
        if (!closed || !info.IsEditControl() || !ignored) {
            autoProbeAbort("focus colorpicker closed");
            return;
        }
        m_sdl.clearSyntheticKeys();
        m_sdl.setSyntheticKey(kProbeKeyLCtrl, true);
        m_sdl.setSyntheticKey(kProbeKeyZ, true);
        m_autoProbeState = AP_A4_FOCUS_CP_UNDO_VERIFY;
        return;
    }
    case AP_A4_FOCUS_CP_UNDO_VERIFY: {
        const bool ok = m_canvas && !m_canvas->IsCodeEditorOpen() &&
                        !m_canvas->CanUndo() && m_canvas->CanRedo();
        autoProbeExpect(ok, "focus-colorpicker-ctrlz-routes-canvas",
                        "Ctrl+Z blocked by hidden ColorPicker hex edit focus");
        m_sdl.clearSyntheticKeys();
        if (!ok) {
            autoProbeAbort("focus colorpicker undo");
            return;
        }
        m_sdl.setSyntheticKey(kProbeKeyLCtrl, true);
        m_sdl.setSyntheticKey(kProbeKeyY, true);
        m_autoProbeState = AP_A4_FOCUS_CP_REDO_VERIFY;
        return;
    }
    case AP_A4_FOCUS_CP_REDO_VERIFY: {
        Control miUndo = m_ui->FindControl("miUndo");
        const bool ok = m_canvas && m_canvas->CanUndo() && !m_canvas->CanRedo() &&
                        miUndo.IsValid() && miUndo.GetBool(PropertyNames::kEnabled);
        autoProbeExpect(ok, "focus-colorpicker-ctrly-restores-canvas-menu",
                        "Ctrl+Y did not restore canvas state/menu after ColorPicker close");
        m_sdl.clearSyntheticKeys();
        if (m_autoFocusColorPicker.IsValid()) {
            if (m_ui) {
                UIEvent fl{};
                fl.type = UI_EVENT_FOCUS_LOST;
                m_ui->PushEvent(fl);
            }
            DialogFocus::destroyControl(m_autoFocusColorPicker);
        }
        if (!ok) {
            autoProbeAbort("focus colorpicker redo");
            return;
        }
        m_autoProbeState = AP_A4_FOCUS_VPCP_CREATE;
        return;
    }
    case AP_A4_FOCUS_VPCP_CREATE: {
        m_sdl.clearSyntheticKeys();
        m_autoFocusViewportColorPicker = m_canvas
            ? m_canvas->CreateViewportColorPickerForTest(120, 140, 120, 32, "#11223344")
            : Control();
        const bool created = m_autoFocusViewportColorPicker.IsValid() && m_canvas &&
                             !m_canvas->IsCodeEditorOpen();
        autoProbeExpect(created, "focus-vpcp-created",
                        "temporary viewport ColorPicker not created");
        if (!created) {
            autoProbeAbort("focus viewport colorpicker create");
            return;
        }
        float sx = 0.0f, sy = 0.0f;
        const bool mapped = m_canvas->CanvasToScreen(180.0f, 156.0f, sx, sy);
        autoProbeExpect(mapped, "focus-vpcp-canvas-to-screen",
                        "CanvasToScreen failed for viewport ColorPicker probe");
        if (!mapped) {
            autoProbeAbort("focus viewport colorpicker map");
            return;
        }
        m_ui->PushMouseButton(1, sx, sy, true);
        m_ui->PushMouseButton(1, sx, sy, false);
        m_autoProbeState = AP_A4_FOCUS_VPCP_OPEN_WAIT;
        return;
    }
    case AP_A4_FOCUS_VPCP_OPEN_WAIT: {
        // 子视口控件事件经 owner 路由投递后，在视口 Update 才处理完成；等待一帧再断言。
        m_autoProbeState = AP_A4_FOCUS_VPCP_OPEN_VERIFY;
        return;
    }
    case AP_A4_FOCUS_VPCP_OPEN_VERIFY: {
        const UICornerstone::FocusedEditInfo info = m_ui->GetFocusedEditInfo();
        const bool open = m_autoFocusViewportColorPicker.IsValid() &&
                          m_autoFocusViewportColorPicker.GetBool(PropertyNames::kPopupVisible) &&
                          info.IsEditControl() &&
                          !DialogFocus::isStaleColorPickerFocus(m_ui.get(), info.control);
        autoProbeExpect(open, "focus-vpcp-popup-open-hex-focus",
                        "viewport ColorPicker popup did not focus internal hex edit");
        if (!open) {
            autoProbeAbort("focus viewport colorpicker open");
            return;
        }
        m_ui->PushKey(kProbeKeyEscape, 0, true);
        m_ui->PushKey(kProbeKeyEscape, 0, false);
        m_autoProbeState = AP_A4_FOCUS_VPCP_CLOSED_WAIT;
        return;
    }
    case AP_A4_FOCUS_VPCP_CLOSED_WAIT: {
        m_autoProbeState = AP_A4_FOCUS_VPCP_CLOSED_VERIFY;
        return;
    }
    case AP_A4_FOCUS_VPCP_CLOSED_VERIFY: {
        const UICornerstone::FocusedEditInfo info = m_ui->GetFocusedEditInfo();
        const bool closed = m_autoFocusViewportColorPicker.IsValid() &&
                            !m_autoFocusViewportColorPicker.GetBool(PropertyNames::kPopupVisible);
        const bool ignored = !isFocusedTextControl(info);
        autoProbeExpect(closed && info.IsEditControl() && ignored,
                        "focus-vpcp-hidden-hex-focus-ignored",
                        "hidden viewport ColorPicker hex focus still treated as text control");
        if (!closed || !info.IsEditControl() || !ignored) {
            autoProbeAbort("focus viewport colorpicker closed");
            return;
        }
        m_sdl.clearSyntheticKeys();
        m_sdl.setSyntheticKey(kProbeKeyLCtrl, true);
        m_sdl.setSyntheticKey(kProbeKeyZ, true);
        m_autoProbeState = AP_A4_FOCUS_VPCP_UNDO_VERIFY;
        return;
    }
    case AP_A4_FOCUS_VPCP_UNDO_VERIFY: {
        const bool ok = m_canvas && !m_canvas->IsCodeEditorOpen() &&
                        !m_canvas->CanUndo() && m_canvas->CanRedo();
        autoProbeExpect(ok, "focus-vpcp-ctrlz-routes-canvas",
                        "Ctrl+Z blocked by hidden viewport ColorPicker hex edit focus");
        m_sdl.clearSyntheticKeys();
        if (!ok) {
            autoProbeAbort("focus viewport colorpicker undo");
            return;
        }
        m_sdl.setSyntheticKey(kProbeKeyLCtrl, true);
        m_sdl.setSyntheticKey(kProbeKeyY, true);
        m_autoProbeState = AP_A4_FOCUS_VPCP_REDO_VERIFY;
        return;
    }
    case AP_A4_FOCUS_VPCP_REDO_VERIFY: {
        Control miUndo = m_ui->FindControl("miUndo");
        const bool ok = m_canvas && m_canvas->CanUndo() && !m_canvas->CanRedo() &&
                        miUndo.IsValid() && miUndo.GetBool(PropertyNames::kEnabled);
        autoProbeExpect(ok, "focus-vpcp-ctrly-restores-canvas-menu",
                        "Ctrl+Y did not restore canvas/menu after viewport ColorPicker close");
        m_sdl.clearSyntheticKeys();
        if (m_autoFocusViewportColorPicker.IsValid()) {
            UIEvent fl{};
            fl.type = UI_EVENT_FOCUS_LOST;
            m_ui->PushEvent(fl);
            DialogFocus::destroyControl(m_autoFocusViewportColorPicker);
        }
        if (!ok) {
            autoProbeAbort("focus viewport colorpicker redo");
            return;
        }
        m_autoProbeState = AP_A4_FOCUS_CP_CLEANUP;
        return;
    }
    case AP_A4_FOCUS_CP_CLEANUP: {
        if (m_canvas) m_canvas->OpenCodeEditor("", "");
        m_autoProbeState = AP_A4_FOCUS_EDITOR_CLICK;
        return;
    }
    case AP_A4_FOCUS_EDITOR_CLICK: {
        Control root = m_ui ? m_ui->FindControl("root") : Control();
        Control mid = m_ui ? m_ui->FindControl("middleArea") : Control();
        Control ca = m_ui ? m_ui->FindControl("canvasArea") : Control();
        Control ed = (m_canvas && m_canvas->IsCodeEditorOpen())
                         ? m_canvas->CodeEditorWindow().EditAreaHandle() : Control();
        const bool ready = root.IsValid() && mid.IsValid() && ca.IsValid() &&
                           ed.IsValid() && m_canvas && m_canvas->IsCodeEditorOpen();
        if (!autoProbeExpect(ready, "focus-editor-visible-for-click",
                             "code editor not open/laid out for focus probe")) {
            autoProbeAbort("focus editor visible");
            return;
        }
        const UIRect rr = root.GetRect();
        const UIRect mr = mid.GetRect();
        const UIRect cr = ca.GetRect();
        const UIRect er = ed.GetRect();
        const float x = rr.x + mr.x + cr.x + er.x + er.w * 0.5f;
        const float y = rr.y + mr.y + cr.y + er.y + er.h * 0.5f;
        m_ui->PushMouseButton(1, x, y, true);
        m_ui->PushMouseButton(1, x, y, false);
        m_autoProbeState = AP_A4_FOCUS_EDITOR_FOCUS_VERIFY;
        return;
    }
    case AP_A4_FOCUS_EDITOR_FOCUS_VERIFY: {
        Control ed = (m_canvas && m_canvas->IsCodeEditorOpen())
                         ? m_canvas->CodeEditorWindow().EditAreaHandle() : Control();
        const UICornerstone::FocusedEditInfo info = m_ui->GetFocusedEditInfo();
        const bool focusOk = ed.IsValid() && info.IsEditControl() &&
                             info.control.Handle() == ed.Handle();
        autoProbeExpect(focusOk, "focus-editor-edit-focused",
                        "code editor input not focused by click");
        if (!focusOk) {
            autoProbeAbort("focus editor click");
            return;
        }
        if (m_canvas) m_canvas->CodeEditorWindow().Hide();
        const UICornerstone::FocusedEditInfo hiddenInfo = m_ui->GetFocusedEditInfo();
        const bool staleHidden = m_canvas && !m_canvas->IsCodeEditorOpen() &&
                                 hiddenInfo.IsEditControl() &&
                                 hiddenInfo.control.Handle() == ed.Handle() &&
                                 !ed.GetBool(PropertyNames::kVisible);
        autoProbeExpect(staleHidden, "focus-editor-hidden-stale-focus",
                        "hidden editor focus precondition not established");
        if (!staleHidden) {
            autoProbeAbort("focus editor hidden");
            return;
        }
        m_autoProbeState = AP_A4_FOCUS_HIDDEN_UNDO_PRESS;
        return;
    }
    case AP_A4_FOCUS_HIDDEN_UNDO_PRESS: {
        m_sdl.clearSyntheticKeys();
        m_sdl.setSyntheticKey(kProbeKeyLCtrl, true);
        m_sdl.setSyntheticKey(kProbeKeyZ, true);
        m_autoProbeState = AP_A4_FOCUS_HIDDEN_UNDO_VERIFY;
        return;
    }
    case AP_A4_FOCUS_HIDDEN_UNDO_VERIFY: {
        const bool ok = m_canvas && !m_canvas->IsCodeEditorOpen() &&
                        !m_canvas->CanUndo() && m_canvas->CanRedo() &&
                        m_canvas->CodeEditorWindow().IsDirty("src/events.c");
        autoProbeExpect(ok, "focus-editor-hidden-ctrlz-routes-canvas",
                        "Ctrl+Z blocked by hidden editor edit focus");
        m_sdl.clearSyntheticKeys();
        if (!ok) {
            autoProbeAbort("focus hidden undo");
            return;
        }
        m_autoProbeState = AP_A4_FOCUS_REDO_SHIFT_Y_PRESS;
        return;
    }
    case AP_A4_FOCUS_REDO_SHIFT_Y_PRESS: {
        m_sdl.clearSyntheticKeys();
        m_sdl.setSyntheticKey(kProbeKeyLCtrl, true);
        m_sdl.setSyntheticKey(kProbeKeyLShift, true);
        m_sdl.setSyntheticKey(kProbeKeyY, true);
        m_autoProbeState = AP_A4_FOCUS_REDO_SHIFT_Y_VERIFY;
        return;
    }
    case AP_A4_FOCUS_REDO_SHIFT_Y_VERIFY: {
        const bool ok = m_canvas && !m_canvas->CanUndo() && m_canvas->CanRedo();
        autoProbeExpect(ok, "focus-editor-ctrlshift-y-ignored",
                        "Shift+Y must not trigger redo");
        m_sdl.clearSyntheticKeys();
        if (!ok) {
            autoProbeAbort("focus shift y");
            return;
        }
        m_autoProbeState = AP_A4_FOCUS_REDO_SHIFT_Z_PRESS;
        return;
    }
    case AP_A4_FOCUS_REDO_SHIFT_Z_PRESS: {
        m_sdl.clearSyntheticKeys();
        m_sdl.setSyntheticKey(kProbeKeyLCtrl, true);
        m_sdl.setSyntheticKey(kProbeKeyLShift, true);
        m_sdl.setSyntheticKey(kProbeKeyZ, true);
        m_autoProbeState = AP_A4_FOCUS_REDO_SHIFT_Z_VERIFY;
        return;
    }
    case AP_A4_FOCUS_REDO_SHIFT_Z_VERIFY: {
        const bool ok = m_canvas && m_canvas->CanUndo() && !m_canvas->CanRedo();
        autoProbeExpect(ok, "focus-editor-ctrlshiftz-redoes-canvas",
                        "Ctrl+Shift+Z did not trigger canvas redo");
        m_sdl.clearSyntheticKeys();
        if (!ok) {
            autoProbeAbort("focus shift z");
            return;
        }
        m_autoProbeState = AP_A4_FOCUS_EDITOR_REOPEN;
        return;
    }
    case AP_A4_FOCUS_EDITOR_REOPEN: {
        const bool reopened = m_canvas && m_canvas->OpenCodeEditor("", "") &&
                              m_canvas->IsCodeEditorOpen() &&
                              m_canvas->CodeEditorWindow().IsDirty("src/events.c");
        autoProbeExpect(reopened, "focus-editor-reopened-dirty-retained",
                        "reopen editor after hidden focus probe failed");
        m_sdl.clearSyntheticKeys();
        m_sdl.useSyntheticKeyboard = false;
        if (!reopened) {
            autoProbeAbort("focus editor reopen");
            return;
        }
        m_autoProbeState = AP_A4_ENGINE_QUIT_POST;
        return;
    }
    case AP_A4_ENGINE_QUIT_POST: {
        // 引擎 quit 锁存（非 WM_CLOSE 注入）：应进入同一退出确认；取消后只处理一次并继续运行
        bool ok = true;
        if (!autoProbeExpect(m_canvas && m_canvas->HasUnsavedSourceChanges() &&
                             m_canvas->CodeEditorWindow().IsDirty("src/events.c"),
                             "engine-quit-precondition-dirty", "dirty state missing")) ok = false;
        std::string disk;
        appReadFileBytes(m_autoProbeProjectDir + "/src/events.c", disk);
        if (!autoProbeExpect(disk.find(m_autoProbeMarker) == std::string::npos,
                             "engine-quit-precondition-disk", "marker unexpectedly on disk")) ok = false;
        if (!autoProbeExpect(m_ui && !m_ui->IsQuitRequested(),
                             "engine-quit-precondition-not-latched", "engine quit already set")) ok = false;
        if (!ok) {
            autoProbeAbort("engine quit precondition failed");
            return;
        }
        {
            UIEvent ue{};
            ue.type = UI_EVENT_WINDOW_CLOSE;
            m_ui->PushEvent(ue);
        }
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A4_ENGINE_QUIT_CONFIRM;
        return;
    }
    case AP_A4_ENGINE_QUIT_CONFIRM: {
        if (!autoProbeConfirmDialogVisible()) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "engine-quit-confirm-visible", "dialog did not appear");
                autoProbeAbort("engine quit confirm not visible");
            }
            return;
        }
        bool ok = true;
        if (!autoProbeExpect(m_ui && m_ui->IsQuitRequested(),
                             "engine-quit-latched-detected", "engine quit not latched")) ok = false;
        if (!autoProbeExpect(!m_exitRequested, "engine-quit-confirm-still-running",
                             "m_exitRequested set while confirmation visible")) ok = false;
        if (!autoProbeExpect(m_canvas && m_canvas->HasUnsavedSourceChanges() &&
                             m_canvas->CodeEditorWindow().IsDirty("src/events.c"),
                             "engine-quit-confirm-dirty-retained", "dirty state lost")) ok = false;
        if (!ok) {
            autoProbeAbort("engine quit confirm checks failed");
            return;
        }
        // ESC 取消（同时验证 ESC 可取消与引擎 quit 锁存取消后继续运行）
        if (m_ui) {
            m_ui->PushKey(kProbeKeyEscape, 0, true);
            m_ui->PushKey(kProbeKeyEscape, 0, false);
        }
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A4_ENGINE_QUIT_CANCEL_WAIT;
        return;
    }
    case AP_A4_ENGINE_QUIT_CANCEL_WAIT: {
        if (autoProbeConfirmDialogVisible() || m_exitRequested) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "engine-quit-esc-cancel", "dialog still visible after ESC");
                autoProbeAbort("ESC cancel no effect");
            }
            return;
        }
        bool ok = true;
        if (!autoProbeExpect(!m_exitRequested, "engine-quit-cancel-still-running",
                             "m_exitRequested true after ESC cancel")) ok = false;
        if (!autoProbeExpect(m_ui && m_ui->IsQuitRequested() && m_engineQuitHandled,
                             "engine-quit-latch-handled-once",
                             "engine quit latch not handled once")) ok = false;
        if (!autoProbeExpect(m_canvas && m_canvas->HasUnsavedSourceChanges() &&
                             m_canvas->CodeEditorWindow().IsDirty("src/events.c"),
                             "engine-quit-cancel-dirty-retained", "dirty state lost after cancel")) ok = false;
        std::string disk;
        appReadFileBytes(m_autoProbeProjectDir + "/src/events.c", disk);
        if (!autoProbeExpect(disk.find(m_autoProbeMarker) == std::string::npos,
                             "engine-quit-cancel-disk-unchanged", "disk changed after cancel")) ok = false;
        if (!ok) {
            autoProbeAbort("engine quit cancel checks failed");
            return;
        }
        m_autoProbeState = AP_A4_CLOSE1_POST;
        return;
    }
    case AP_A4_CLOSE1_POST:
    case AP_A4_CLOSE2_POST: {
        const bool first = (m_autoProbeState == AP_A4_CLOSE1_POST);
        const char* tag = first ? "close1" : "close2";
        bool ok = true;
        if (!autoProbeExpect(m_canvas && m_canvas->HasUnsavedSourceChanges() &&
                             m_canvas->CodeEditorWindow().IsDirty("src/events.c") &&
                             m_canvas->CodeEditorWindow().TextOf("src/events.c").find(m_autoProbeMarker) != std::string::npos,
                             first ? "exit-precondition-dirty" : "close2-precondition-dirty",
                             "dirty buffer/marker missing")) ok = false;
        std::string disk;
        appReadFileBytes(m_autoProbeProjectDir + "/src/events.c", disk);
        if (!autoProbeExpect(disk.find(m_autoProbeMarker) == std::string::npos,
                             first ? "exit-precondition-disk" : "close2-precondition-disk",
                             "marker unexpectedly on disk")) ok = false;
        if (!autoProbeExpect(m_mainWndProcHooked && m_mainHwnd != nullptr,
                             first ? "exit-hwnd-hook" : "close2-hwnd-hook",
                             "main window WndProc hook not installed")) ok = false;
        if (!ok) {
            autoProbeAbort(std::string(tag) + " precondition failed");
            return;
        }
#ifdef _WIN32
        const BOOL posted = PostMessageW(static_cast<HWND>(m_mainHwnd), WM_CLOSE, 0, 0);
        if (!autoProbeExpect(posted != 0, first ? "exit-post-wm-close" : "close2-post-wm-close",
                             "PostMessageW(WM_CLOSE) failed")) {
            autoProbeAbort("PostMessageW failed");
            return;
        }
#else
        autoProbeExpect(false, first ? "exit-post-wm-close" : "close2-post-wm-close", "non-Windows");
        autoProbeAbort("non-Windows");
        return;
#endif
        m_autoProbeWait = 0;
        m_autoProbeState = first ? AP_A4_CLOSE1_CONFIRM : AP_A4_CLOSE2_CONFIRM;
        return;
    }
    case AP_A4_CLOSE1_CONFIRM: {
        if (!autoProbeConfirmDialogVisible()) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "exit-confirm-visible", "dialog did not appear");
                autoProbeAbort("exit confirm not visible");
            }
            return;
        }
        bool ok = true;
        if (!autoProbeExpect(!m_exitRequested, "exit-confirm-still-running",
                             "m_exitRequested set while confirmation visible")) ok = false;
        if (!autoProbeExpect(m_ui && m_ui->IsQuitRequested() && m_engineQuitHandled,
                             "exit-confirm-engine-quit-handled-once",
                             "engine quit latch not marked handled (WM_CLOSE must still trigger)")) ok = false;
        if (!autoProbeExpect(m_canvas && m_canvas->HasUnsavedSourceChanges() &&
                             m_canvas->CodeEditorWindow().IsDirty("src/events.c"),
                             "exit-confirm-dirty-retained", "dirty state lost")) ok = false;
        const std::string cap = m_exitConfirmLabel.IsValid()
            ? m_exitConfirmLabel.GetString(PropertyNames::kCaption) : std::string();
        if (!autoProbeExpect(cap.find("src/events.c") != std::string::npos,
                             "exit-confirm-lists-dirty-file", "label missing src/events.c")) ok = false;
        if (!autoProbeExpect(cap.find(u8"[工程/布局]") != std::string::npos &&
                             cap.find("exitproj_c") != std::string::npos,
                             "exit-confirm-lists-layout", "label missing layout entry")) ok = false;
        if (!autoProbeExpect(m_exitConfirmSaveBtn.GetString(PropertyNames::kCaption) == u8"保存全部并退出",
                             "exit-confirm-save-button", "save button caption mismatch")) ok = false;
        if (!autoProbeExpect(m_exitConfirmDiscardBtn.GetString(PropertyNames::kCaption) == u8"放弃修改并退出",
                             "exit-confirm-discard-button", "discard button caption mismatch")) ok = false;
        if (!autoProbeExpect(m_exitConfirmCancelBtn.GetString(PropertyNames::kCaption) == u8"取消",
                             "exit-confirm-cancel-button", "cancel button caption mismatch")) ok = false;
        if (!autoProbeExpect(m_exitConfirmDlg.GetBool(PropertyNames::kCloseOnEsc),
                             "exit-confirm-esc-enabled", "ESC cancel disabled")) ok = false;
        if (!autoProbeExpect(!m_exitConfirmDlg.GetBool(PropertyNames::kCloseOnClickOutside),
                             "exit-confirm-outside-disabled", "close on outside enabled")) ok = false;
        if (!autoProbeExpect(!m_exitConfirmDlg.GetBool(PropertyNames::kConfirmVisible),
                             "exit-confirm-builtin-confirm-hidden", "builtin confirm visible")) ok = false;
        if (void* h = m_exitConfirmDlg.GetPtr(PropertyNames::kCancelButton)) {
            Control b = m_ui->FromHandle(h);
            if (!autoProbeExpect(!b.IsValid() || !b.GetBool(PropertyNames::kVisible),
                                 "exit-confirm-builtin-cancel-hidden", "builtin cancel visible")) ok = false;
        }
        if (!ok) {
            autoProbeAbort("exit confirm checks failed");
            return;
        }
        autoProbeClickButton(m_exitConfirmDlg, m_exitConfirmCancelBtn, "cancel");
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A4_CANCEL_WAIT;
        return;
    }
    case AP_A4_CANCEL_WAIT: {
        if (autoProbeConfirmDialogVisible() || m_exitRequested) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "cancel-hides-dialog", "dialog still visible after cancel click");
                autoProbeAbort("cancel click no effect");
            }
            return;
        }
        bool ok = true;
        if (!autoProbeExpect(!m_exitRequested, "cancel-still-running",
                             "m_exitRequested true after cancel")) ok = false;
        if (!autoProbeExpect(m_canvas && m_canvas->HasUnsavedSourceChanges(),
                             "cancel-dirty-retained", "dirty lost after cancel")) ok = false;
        if (!autoProbeExpect(m_canvas && m_dirty &&
                             m_canvas->GetCanvasW() == kAutoLayoutProbeW &&
                             m_canvas->GetCanvasH() == kAutoLayoutProbeH,
                             "cancel-layout-dirty-retained", "layout dirty/size lost after cancel")) ok = false;
        if (!autoProbeExpect(m_canvas && m_canvas->CodeEditorWindow().IsDirty("src/events.c"),
                             "cancel-file-dirty-retained", "file dirty lost after cancel")) ok = false;
        const std::string buf = m_canvas
            ? m_canvas->CodeEditorWindow().TextOf("src/events.c") : std::string();
        if (!autoProbeExpect(buf.find(m_autoProbeMarker) != std::string::npos,
                             "cancel-buffer-retained", "buffer marker lost after cancel")) ok = false;
        std::string disk;
        appReadFileBytes(m_autoProbeProjectDir + "/src/events.c", disk);
        if (!autoProbeExpect(disk.find(m_autoProbeMarker) == std::string::npos,
                             "cancel-disk-unchanged", "disk changed after cancel")) ok = false;
        if (!autoProbeExpect(m_ui && m_ui->IsQuitRequested() && m_engineQuitHandled,
                             "cancel-engine-quit-handled-once",
                             "engine quit latch state unexpected after cancel")) ok = false;
        if (!ok) {
            autoProbeAbort("cancel checks failed");
            return;
        }
        m_autoProbeState = AP_A4_CLOSE2_POST;
        return;
    }
    case AP_A4_CLOSE2_CONFIRM: {
        if (!autoProbeConfirmDialogVisible()) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "close2-confirm-visible", "dialog did not appear on second WM_CLOSE");
                autoProbeAbort("second exit confirm not visible");
            }
            return;
        }
        bool ok = true;
        if (!autoProbeExpect(!m_exitRequested, "close2-still-running",
                             "m_exitRequested set before save-all click")) ok = false;
        if (!autoProbeExpect(m_canvas && m_canvas->HasUnsavedSourceChanges() &&
                             m_canvas->CodeEditorWindow().IsDirty("src/events.c"),
                             "close2-dirty-retained", "dirty state lost")) ok = false;
        if (!autoProbeExpect(m_ui && m_ui->IsQuitRequested() && m_engineQuitHandled,
                             "close2-engine-quit-handled-once",
                             "engine quit latch state unexpected")) ok = false;
        if (!ok) {
            autoProbeAbort("second confirm checks failed");
            return;
        }
        autoProbeClickButton(m_exitConfirmDlg, m_exitConfirmSaveBtn, "save-all");
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A4_SAVE_EXIT_WAIT;
        return;
    }
    case AP_A4_SAVE_EXIT_WAIT: {
        if (!m_exitRequested) {
            if (!m_exitConfirmError.empty()) {
                autoProbeExpect(false, "save-all-exit", "save failed: " + m_exitConfirmError);
                autoProbeAbort("save-all failed");
                return;
            }
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "save-all-exit", "save-all click did not exit");
                autoProbeAbort("save-all click no effect");
            }
            return;
        }
        bool ok = true;
        if (!autoProbeExpect(!autoProbeConfirmDialogVisible(), "save-all-exit-dialog-hidden",
                             "confirm dialog still visible after exit request")) ok = false;
        if (!autoProbeExpect(m_canvas && !m_canvas->HasUnsavedSourceChanges() &&
                             !m_canvas->CodeEditorWindow().IsDirty("src/events.c"),
                             "save-all-exit-buffer-clean", "dirty state remains after SaveAll")) ok = false;
        if (!autoProbeExpect(!m_dirty, "save-all-exit-layout-clean",
                             "layout dirty remains after SaveAll")) ok = false;
        float savedW = 0.0f, savedH = 0.0f;
        if (!autoProbeExpect(m_canvas &&
                             appReadSavedCanvasSize(m_canvas->ProjectPath(), savedW, savedH) &&
                             savedW == kAutoLayoutProbeW && savedH == kAutoLayoutProbeH,
                             "save-all-exit-layout-disk", "saved layout canvas size mismatch")) ok = false;
        std::string disk;
        appReadFileBytes(m_autoProbeProjectDir + "/src/events.c", disk);
        if (!autoProbeExpect(disk.find(m_autoProbeMarker) != std::string::npos,
                             "save-all-exit-disk-marker", "marker not found on disk after SaveAll")) ok = false;
        if (!autoProbeExpect(m_previewUi == nullptr, "save-all-exit-no-preview",
                             "preview window left open")) ok = false;
        if (!ok) {
            autoProbeAbort("save-all exit checks failed");
            return;
        }
        autoProbeFinish(true);
        m_autoProbeState = AP_DONE;
        return;
    }
    case AP_A5_INIT: {
        if (m_ui) {
            m_ui->SetWindowVisible(false);
            m_startupBringFrontPending = false;
        }
        if (!autoProbePrepareProject("exitproj_discard", "/* stage2_auto5_discard_marker */")) {
            autoProbeAbort("prepare failed");
            return;
        }
        if (m_canvas) m_canvas->SetCanvasSize(kAutoLayoutProbeW, kAutoLayoutProbeH);
        if (!autoProbeExpect(m_canvas && m_dirty &&
                             m_canvas->GetCanvasW() == kAutoLayoutProbeW &&
                             m_canvas->GetCanvasH() == kAutoLayoutProbeH,
                             "discard-layout-dirty", "discard layout dirty/size not set")) {
            autoProbeAbort("discard layout dirty failed");
            return;
        }
        m_autoProbeState = AP_A5_CLOSE_POST;
        return;
    }
    case AP_A5_CLOSE_POST: {
        bool ok = true;
        if (!autoProbeExpect(m_canvas && m_canvas->HasUnsavedSourceChanges() &&
                             m_canvas->CodeEditorWindow().IsDirty("src/events.c") &&
                             m_canvas->CodeEditorWindow().TextOf("src/events.c").find(m_autoProbeMarker) != std::string::npos,
                             "discard-precondition-dirty", "dirty buffer/marker missing")) ok = false;
        std::string disk;
        appReadFileBytes(m_autoProbeProjectDir + "/src/events.c", disk);
        if (!autoProbeExpect(disk.find(m_autoProbeMarker) == std::string::npos,
                             "discard-precondition-disk", "marker unexpectedly on disk")) ok = false;
        if (!autoProbeExpect(m_mainWndProcHooked && m_mainHwnd != nullptr,
                             "discard-hwnd-hook", "main window WndProc hook not installed")) ok = false;
        if (!ok) {
            autoProbeAbort("discard precondition failed");
            return;
        }
#ifdef _WIN32
        const BOOL posted = PostMessageW(static_cast<HWND>(m_mainHwnd), WM_CLOSE, 0, 0);
        if (!autoProbeExpect(posted != 0, "discard-post-wm-close", "PostMessageW(WM_CLOSE) failed")) {
            autoProbeAbort("PostMessageW failed");
            return;
        }
#else
        autoProbeExpect(false, "discard-post-wm-close", "non-Windows");
        autoProbeAbort("non-Windows");
        return;
#endif
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A5_CONFIRM;
        return;
    }
    case AP_A5_CONFIRM: {
        if (!autoProbeConfirmDialogVisible()) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "discard-confirm-visible", "dialog did not appear");
                autoProbeAbort("discard confirm not visible");
            }
            return;
        }
        bool ok = true;
        if (!autoProbeExpect(!m_exitRequested, "discard-still-running",
                             "m_exitRequested set while confirmation visible")) ok = false;
        if (!autoProbeExpect(m_canvas && m_canvas->HasUnsavedSourceChanges() &&
                             m_canvas->CodeEditorWindow().IsDirty("src/events.c"),
                             "discard-confirm-dirty-retained", "dirty state lost")) ok = false;
        if (!autoProbeExpect(m_ui && !m_ui->IsQuitRequested(),
                             "discard-engine-quit-clear", "engine quit latched")) ok = false;
        const std::string cap = m_exitConfirmLabel.IsValid()
            ? m_exitConfirmLabel.GetString(PropertyNames::kCaption) : std::string();
        if (!autoProbeExpect(cap.find("src/events.c") != std::string::npos,
                             "discard-confirm-lists-dirty-file", "label missing src/events.c")) ok = false;
        if (!autoProbeExpect(cap.find(u8"[工程/布局]") != std::string::npos,
                             "discard-confirm-lists-layout", "label missing layout entry")) ok = false;
        if (!autoProbeExpect(m_exitConfirmLabel.IsValid() &&
                             m_exitConfirmLabel.GetString(PropertyNames::kFont) == DialogStyle::kFontName &&
                             m_exitConfirmLabel.GetInt(PropertyNames::kFontSize) == 16,
                             "discard-confirm-label-font-16", "exit confirm label font mismatch")) ok = false;
        if (!autoProbeExpect(probeButtonHasThemeStates(m_exitConfirmSaveBtn) &&
                             probeButtonHasThemeStates(m_exitConfirmDiscardBtn) &&
                             probeButtonHasThemeStates(m_exitConfirmCancelBtn),
                             "discard-confirm-buttons-hover-pressed",
                             "exit confirm button state colors missing")) ok = false;
        if (!ok) {
            autoProbeAbort("discard confirm checks failed");
            return;
        }
        autoProbeClickButton(m_exitConfirmDlg, m_exitConfirmDiscardBtn, "discard");
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A5_DISCARD_WAIT;
        return;
    }
    case AP_A5_DISCARD_WAIT: {
        if (!m_exitRequested) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "discard-exit", "discard click did not exit");
                autoProbeAbort("discard click no effect");
            }
            return;
        }
        bool ok = true;
        if (!autoProbeExpect(!autoProbeConfirmDialogVisible(), "discard-exit-dialog-hidden",
                             "confirm dialog still visible after discard")) ok = false;
        std::string disk;
        appReadFileBytes(m_autoProbeProjectDir + "/src/events.c", disk);
        if (!autoProbeExpect(disk.find(m_autoProbeMarker) == std::string::npos,
                             "discard-exit-disk-unchanged", "marker found on disk after discard (must not save)")) ok = false;
        if (!autoProbeExpect(m_canvas && m_canvas->HasUnsavedSourceChanges(),
                             "discard-exit-buffer-dropped-unsaved", "buffer unexpectedly saved/cleaned")) ok = false;
        if (!autoProbeExpect(m_dirty && m_canvas &&
                             m_canvas->GetCanvasW() == kAutoLayoutProbeW &&
                             m_canvas->GetCanvasH() == kAutoLayoutProbeH,
                             "discard-exit-layout-unsaved", "layout unexpectedly saved/cleaned")) ok = false;
        float diskW = 0.0f, diskH = 0.0f;
        if (!autoProbeExpect(m_canvas &&
                             appReadSavedCanvasSize(m_canvas->ProjectPath(), diskW, diskH) &&
                             diskW != kAutoLayoutProbeW && diskH != kAutoLayoutProbeH,
                             "discard-exit-layout-disk-unchanged",
                             "layout disk changed after discard")) ok = false;
        if (!autoProbeExpect(m_previewUi == nullptr, "discard-exit-no-preview",
                             "preview window left open")) ok = false;
        if (!ok) {
            autoProbeAbort("discard exit checks failed");
            return;
        }
        autoProbeFinish(true);
        m_autoProbeState = AP_DONE;
        return;
    }
    case AP_A6_INIT: {
        if (m_ui) {
            m_ui->SetWindowVisible(false);
            m_startupBringFrontPending = false;
        }
        if (!autoProbePrepareProject("exitproj_conflict", kAuto6EventsLocal)) {
            autoProbeAbort("prepare failed");
            return;
        }
        CodeEditor& ed = m_canvas->CodeEditorWindow();
        bool ok = true;
        std::string err;
        if (!autoProbeExpect(ed.OpenFile("src/main.c", "", err), "a6-open-main", err)) ok = false;
        if (ok) {
            std::string mainText = ed.TextOf("src/main.c");
            if (!mainText.empty() && mainText.back() != '\n') mainText.push_back('\n');
            mainText += std::string(kAuto6MainLocal) + "\n";
            if (!autoProbeExpect(ed.SetText("src/main.c", mainText) && ed.IsDirty("src/main.c") &&
                                 m_canvas->HasUnsavedSourceChanges(),
                                 "a6-main-dirty", "main.c buffer not dirty")) ok = false;
        }
        const std::string eventsPath = m_autoProbeProjectDir + "/src/events.c";
        const std::string mainPath = m_autoProbeProjectDir + "/src/main.c";
        std::string diskEvents, diskMain;
        appReadFileBytes(eventsPath, diskEvents);
        appReadFileBytes(mainPath, diskMain);
        if (!autoProbeExpect(diskEvents.find(kAuto6EventsLocal) == std::string::npos &&
                             diskEvents.find(kAuto6EventsExternal) == std::string::npos &&
                             diskMain.find(kAuto6MainLocal) == std::string::npos &&
                             diskMain.find(kAuto6MainExternal) == std::string::npos,
                             "a6-initial-disk-clean", "unexpected marker on disk")) ok = false;
        diskEvents += std::string(kAuto6EventsExternal) + "\n";
        if (!autoProbeExpect(appWriteFileBytes(eventsPath, diskEvents),
                             "a6-external-write-events", "write events.c failed")) ok = false;
        std::string checkEvents;
        appReadFileBytes(eventsPath, checkEvents);
        if (!autoProbeExpect(checkEvents.find(kAuto6EventsExternal) != std::string::npos &&
                             checkEvents.find(kAuto6EventsLocal) == std::string::npos &&
                             ed.TextOf("src/events.c").find(kAuto6EventsLocal) != std::string::npos &&
                             ed.TextOf("src/events.c").find(kAuto6EventsExternal) == std::string::npos &&
                             ed.IsDirty("src/events.c"),
                             "a6-external-vs-buffer", "external modification/buffer mismatch")) ok = false;
        if (!ok) {
            autoProbeAbort("a6 init checks failed");
            return;
        }
        if (!autoProbeExpect(m_mainWndProcHooked && m_mainHwnd != nullptr, "a6-hwnd-hook",
                             "main window WndProc hook not installed")) {
            autoProbeAbort("a6 hook missing");
            return;
        }
#ifdef _WIN32
        const BOOL posted = PostMessageW(static_cast<HWND>(m_mainHwnd), WM_CLOSE, 0, 0);
        if (!autoProbeExpect(posted != 0, "a6-post-wm-close", "PostMessageW(WM_CLOSE) failed")) {
            autoProbeAbort("a6 post wm_close failed");
            return;
        }
#else
        autoProbeExpect(false, "a6-post-wm-close", "non-Windows");
        autoProbeAbort("a6 non-Windows");
        return;
#endif
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A6_CLOSE_POST;
        return;
    }
    case AP_A6_CLOSE_POST: {
        if (!autoProbeConfirmDialogVisible()) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "a6-exit-confirm-visible", "exit confirm did not appear");
                autoProbeAbort("a6 exit confirm not visible");
            }
            return;
        }
        CodeEditor& ed = m_canvas->CodeEditorWindow();
        bool ok = true;
        if (!autoProbeExpect(!m_exitRequested, "a6-exit-confirm-running",
                             "m_exitRequested set while exit confirm visible")) ok = false;
        if (!autoProbeExpect(ed.IsDirty("src/events.c") && ed.IsDirty("src/main.c") &&
                             ed.TextOf("src/events.c").find(kAuto6EventsLocal) != std::string::npos &&
                             ed.TextOf("src/main.c").find(kAuto6MainLocal) != std::string::npos,
                             "a6-exit-confirm-dirty-buffers", "dirty buffers lost")) ok = false;
        const std::string cap = m_exitConfirmLabel.IsValid()
            ? m_exitConfirmLabel.GetString(PropertyNames::kCaption) : std::string();
        if (!autoProbeExpect(cap.find("src/events.c") != std::string::npos &&
                             cap.find("src/main.c") != std::string::npos,
                             "a6-exit-confirm-lists-both", "label missing dirty files")) ok = false;
        if (!ok) {
            autoProbeAbort("a6 exit confirm checks failed");
            return;
        }
        autoProbeClickButton(m_exitConfirmDlg, m_exitConfirmSaveBtn, "a6-save-all-conflict1");
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A6_CONFIRM1;
        return;
    }
    case AP_A6_CONFIRM1: {
        CodeEditor& ed = m_canvas->CodeEditorWindow();
        if (!ed.IsSaveConflictPromptOpen()) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "a6-conflict1-visible", "save conflict dialog did not appear");
                autoProbeAbort("a6 conflict1 not visible");
            }
            return;
        }
        bool ok = true;
        const std::string eventsPath = m_autoProbeProjectDir + "/src/events.c";
        std::string diskEvents;
        appReadFileBytes(eventsPath, diskEvents);
        if (!autoProbeExpect(ed.SaveConflictFile() == "src/events.c", "a6-conflict1-file",
                             "conflict file=" + ed.SaveConflictFile())) ok = false;
        if (!autoProbeExpect(ed.SaveConflictDialogHandle().IsValid() &&
                             ed.SaveConflictDialogHandle().GetBool(PropertyNames::kPopupVisible),
                             "a6-conflict1-dialog-visible", "save conflict dialog not visible")) ok = false;
        if (!autoProbeExpect(!autoProbeConfirmDialogVisible() && m_exitConfirmSuspended,
                             "a6-conflict1-no-stack-exit-suspended",
                             "exit confirm visible or not suspended")) ok = false;
        if (!autoProbeExpect(!m_exitRequested, "a6-conflict1-still-running",
                             "exit requested during conflict")) ok = false;
        if (!autoProbeExpect(ed.IsDirty("src/events.c") && ed.IsDirty("src/main.c"),
                             "a6-conflict1-dirty-retained", "dirty buffers changed")) ok = false;
        if (!autoProbeExpect(diskEvents.find(kAuto6EventsExternal) != std::string::npos &&
                             diskEvents.find(kAuto6EventsLocal) == std::string::npos,
                             "a6-conflict1-disk-not-overwritten",
                             "disk overwritten before explicit choice")) ok = false;
        if (!ok) {
            autoProbeAbort("a6 conflict1 checks failed");
            return;
        }
        if (m_ui) {
            m_ui->PushKey(kProbeKeyEscape, 0, true);
            m_ui->PushKey(kProbeKeyEscape, 0, false);
        }
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A6_CONFLICT1_ESC_WAIT;
        return;
    }
    case AP_A6_CONFLICT1_ESC_WAIT: {
        if (++m_autoProbeWait < kAuto6EscSettleFrames) return;
        CodeEditor& ed = m_canvas->CodeEditorWindow();
        const std::string eventsPath = m_autoProbeProjectDir + "/src/events.c";
        std::string diskEvents;
        appReadFileBytes(eventsPath, diskEvents);
        bool ok = true;
        if (!autoProbeExpect(ed.IsSaveConflictPromptOpen(), "a6-conflict1-esc-keeps-conflict",
                             "ESC closed no-ESC save conflict dialog")) ok = false;
        if (!autoProbeExpect(!autoProbeConfirmDialogVisible() && m_exitConfirmSuspended &&
                             !m_exitRequested,
                             "a6-conflict1-esc-no-exit-cancel", "ESC affected hidden exit confirm")) ok = false;
        if (!autoProbeExpect(ed.IsDirty("src/events.c") && ed.IsDirty("src/main.c"),
                             "a6-conflict1-esc-dirty-retained", "dirty lost after ESC")) ok = false;
        if (!autoProbeExpect(diskEvents.find(kAuto6EventsExternal) != std::string::npos &&
                             diskEvents.find(kAuto6EventsLocal) == std::string::npos,
                             "a6-conflict1-esc-disk-unchanged", "disk changed after ESC")) ok = false;
        if (!ok) {
            autoProbeAbort("a6 conflict1 esc checks failed");
            return;
        }
        autoProbeClickButton(ed.SaveConflictDialogHandle(), ed.SaveConflictReloadButtonHandle(),
                             "a6-conflict1-reload");
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A6_RESUME1_WAIT;
        return;
    }
    case AP_A6_RESUME1_WAIT: {
        CodeEditor& ed = m_canvas->CodeEditorWindow();
        if (!autoProbeConfirmDialogVisible()) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "a6-resume1-exit-confirm", "exit confirm not restored after reload");
                autoProbeAbort("a6 resume1 exit confirm missing");
            }
            return;
        }
        bool ok = true;
        const std::string eventsPath = m_autoProbeProjectDir + "/src/events.c";
        std::string diskEvents;
        appReadFileBytes(eventsPath, diskEvents);
        const std::string cap = m_exitConfirmLabel.IsValid()
            ? m_exitConfirmLabel.GetString(PropertyNames::kCaption) : std::string();
        if (!autoProbeExpect(!ed.IsSaveConflictPromptOpen(), "a6-resume1-conflict-closed",
                             "save conflict still open")) ok = false;
        if (!autoProbeExpect(!ed.IsDirty("src/events.c") && ed.IsDirty("src/main.c"),
                             "a6-resume1-reload-outcomes", "reload/dirty state unexpected")) ok = false;
        if (!autoProbeExpect(ed.TextOf("src/events.c").find(kAuto6EventsExternal) != std::string::npos &&
                             ed.TextOf("src/events.c").find(kAuto6EventsLocal) == std::string::npos &&
                             !ed.IsExternallyChanged("src/events.c"),
                             "a6-resume1-events-buffer-reloaded", "events.c buffer not reloaded")) ok = false;
        if (!autoProbeExpect(diskEvents.find(kAuto6EventsExternal) != std::string::npos &&
                             diskEvents.find(kAuto6EventsLocal) == std::string::npos,
                             "a6-resume1-events-disk-kept", "events.c disk overwritten")) ok = false;
        if (!autoProbeExpect(!m_exitRequested, "a6-resume1-still-running",
                             "exit requested while main.c dirty")) ok = false;
        if (!autoProbeExpect(cap.find("src/main.c") != std::string::npos &&
                             cap.find("src/events.c") == std::string::npos,
                             "a6-resume1-lists-main-only", "refreshed dirty list mismatch")) ok = false;
        if (!ok) {
            autoProbeAbort("a6 resume1 checks failed");
            return;
        }
        const std::string mainPath = m_autoProbeProjectDir + "/src/main.c";
        std::string diskMain;
        appReadFileBytes(mainPath, diskMain);
        diskMain += std::string(kAuto6MainExternal) + "\n";
        if (!autoProbeExpect(appWriteFileBytes(mainPath, diskMain), "a6-external-write-main",
                             "write main.c failed")) {
            autoProbeAbort("a6 write main external failed");
            return;
        }
        autoProbeClickButton(m_exitConfirmDlg, m_exitConfirmSaveBtn, "a6-save-all-conflict2");
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A6_CONFLICT2_WAIT;
        return;
    }
    case AP_A6_CONFLICT2_WAIT: {
        CodeEditor& ed = m_canvas->CodeEditorWindow();
        if (!ed.IsSaveConflictPromptOpen()) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "a6-conflict2-visible", "save conflict dialog did not appear");
                autoProbeAbort("a6 conflict2 not visible");
            }
            return;
        }
        const std::string mainPath = m_autoProbeProjectDir + "/src/main.c";
        std::string diskMain;
        appReadFileBytes(mainPath, diskMain);
        bool ok = true;
        if (!autoProbeExpect(ed.SaveConflictFile() == "src/main.c", "a6-conflict2-file",
                             "conflict file=" + ed.SaveConflictFile())) ok = false;
        if (!autoProbeExpect(!autoProbeConfirmDialogVisible() && m_exitConfirmSuspended &&
                             !m_exitRequested,
                             "a6-conflict2-no-stack-suspended", "exit confirm state unexpected")) ok = false;
        if (!autoProbeExpect(ed.IsDirty("src/main.c") && diskMain.find(kAuto6MainExternal) != std::string::npos &&
                             diskMain.find(kAuto6MainLocal) == std::string::npos,
                             "a6-conflict2-disk-kept", "main.c disk unexpectedly overwritten")) ok = false;
        if (!ok) {
            autoProbeAbort("a6 conflict2 checks failed");
            return;
        }
        autoProbeClickButton(ed.SaveConflictDialogHandle(), ed.SaveConflictCancelButtonHandle(),
                             "a6-conflict2-cancel");
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A6_RESUME2_WAIT;
        return;
    }
    case AP_A6_RESUME2_WAIT: {
        CodeEditor& ed = m_canvas->CodeEditorWindow();
        if (!autoProbeConfirmDialogVisible()) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "a6-resume2-exit-confirm", "exit confirm not restored after cancel");
                autoProbeAbort("a6 resume2 exit confirm missing");
            }
            return;
        }
        const std::string mainPath = m_autoProbeProjectDir + "/src/main.c";
        std::string diskMain;
        appReadFileBytes(mainPath, diskMain);
        const std::string cap = m_exitConfirmLabel.IsValid()
            ? m_exitConfirmLabel.GetString(PropertyNames::kCaption) : std::string();
        bool ok = true;
        if (!autoProbeExpect(!ed.IsSaveConflictPromptOpen(), "a6-resume2-conflict-closed",
                             "conflict still open after cancel")) ok = false;
        if (!autoProbeExpect(!m_exitRequested && m_canvas->HasUnsavedSourceChanges() &&
                             ed.IsDirty("src/main.c") &&
                             ed.TextOf("src/main.c").find(kAuto6MainLocal) != std::string::npos,
                             "a6-resume2-buffer-dirty-retained", "buffer/dirty lost after cancel")) ok = false;
        if (!autoProbeExpect(diskMain.find(kAuto6MainExternal) != std::string::npos &&
                             diskMain.find(kAuto6MainLocal) == std::string::npos,
                             "a6-resume2-disk-unchanged", "main.c disk changed after cancel")) ok = false;
        if (!autoProbeExpect(cap.find("src/main.c") != std::string::npos &&
                             cap.find(u8"上次保存未完成") != std::string::npos,
                             "a6-resume2-refreshed-error-list", "exit confirm text not refreshed")) ok = false;
        if (!ok) {
            autoProbeAbort("a6 resume2 checks failed");
            return;
        }
        autoProbeClickButton(m_exitConfirmDlg, m_exitConfirmSaveBtn, "a6-save-all-conflict3");
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A6_CONFLICT3_WAIT;
        return;
    }
    case AP_A6_CONFLICT3_WAIT: {
        CodeEditor& ed = m_canvas->CodeEditorWindow();
        if (!ed.IsSaveConflictPromptOpen()) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "a6-conflict3-visible", "save conflict dialog did not appear");
                autoProbeAbort("a6 conflict3 not visible");
            }
            return;
        }
        const std::string mainPath = m_autoProbeProjectDir + "/src/main.c";
        std::string diskMain;
        appReadFileBytes(mainPath, diskMain);
        bool ok = true;
        if (!autoProbeExpect(ed.SaveConflictFile() == "src/main.c" &&
                             !autoProbeConfirmDialogVisible() && m_exitConfirmSuspended &&
                             !m_exitRequested,
                             "a6-conflict3-state", "conflict/exit state unexpected")) ok = false;
        if (!autoProbeExpect(diskMain.find(kAuto6MainExternal) != std::string::npos &&
                             diskMain.find(kAuto6MainLocal) == std::string::npos,
                             "a6-conflict3-disk-kept", "main.c disk overwritten before overwrite choice")) ok = false;
        if (!ok) {
            autoProbeAbort("a6 conflict3 checks failed");
            return;
        }
        autoProbeClickButton(ed.SaveConflictDialogHandle(), ed.SaveConflictOverwriteButtonHandle(),
                             "a6-conflict3-overwrite");
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A6_OVERWRITE_EXIT_WAIT;
        return;
    }
    case AP_A6_OVERWRITE_EXIT_WAIT: {
        if (!m_exitRequested) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "a6-overwrite-auto-exit",
                                "overwrite resolution did not auto exit when clean");
                autoProbeAbort("a6 overwrite exit timeout");
            }
            return;
        }
        CodeEditor& ed = m_canvas->CodeEditorWindow();
        const std::string mainPath = m_autoProbeProjectDir + "/src/main.c";
        const std::string eventsPath = m_autoProbeProjectDir + "/src/events.c";
        std::string diskMain, diskEvents;
        appReadFileBytes(mainPath, diskMain);
        appReadFileBytes(eventsPath, diskEvents);
        bool ok = true;
        if (!autoProbeExpect(!ed.IsSaveConflictPromptOpen() && !autoProbeConfirmDialogVisible(),
                             "a6-overwrite-dialogs-closed", "dialog still visible after overwrite exit")) ok = false;
        if (!autoProbeExpect(!m_canvas->HasUnsavedSourceChanges() && !ed.IsDirty("src/main.c") &&
                             !ed.IsDirty("src/events.c"),
                             "a6-overwrite-buffers-clean", "dirty buffers remain")) ok = false;
        if (!autoProbeExpect(!ed.IsExternalChangePromptOpen(), "a6-overwrite-no-external-prompt",
                             "external prompt left open")) ok = false;
        if (!autoProbeExpect(diskMain.find(kAuto6MainLocal) != std::string::npos &&
                             diskMain.find(kAuto6MainExternal) == std::string::npos,
                             "a6-overwrite-main-disk-local",
                             "main.c disk lacks local marker or still external")) ok = false;
        if (!autoProbeExpect(diskEvents.find(kAuto6EventsExternal) != std::string::npos &&
                             diskEvents.find(kAuto6EventsLocal) == std::string::npos,
                             "a6-overwrite-events-disk-external",
                             "events.c disk unexpected after reload")) ok = false;
        if (!autoProbeExpect(m_previewUi == nullptr, "a6-overwrite-no-preview",
                             "preview window left open")) ok = false;
        if (!ok) {
            autoProbeAbort("a6 overwrite exit checks failed");
            return;
        }
        autoProbeFinish(true);
        m_autoProbeState = AP_DONE;
        return;
    }
    case AP_A7_INIT: {
        // auto=7：仅画布/工程脏（编辑器无脏）、确认框取消保留、二次保存全部并退出
        if (m_ui) {
            m_ui->SetWindowVisible(false);
            m_startupBringFrontPending = false;
        }
        if (!autoProbePrepareCleanProject("exitproj_layout")) {
            autoProbeAbort("prepare clean project failed");
            return;
        }
        bool ok = true;
        if (!autoProbeExpect(m_canvas && m_canvas->IsProjectMode() && !m_dirty &&
                             !m_canvas->HasUnsavedSourceChanges(),
                             "layout-precondition-clean", "project/editor not clean")) ok = false;
        if (m_canvas) m_canvas->SetCanvasSize(kAutoLayoutProbeW, kAutoLayoutProbeH);
        float diskW = 0.0f, diskH = 0.0f;
        const bool diskReadOk = m_canvas &&
            appReadSavedCanvasSize(m_canvas->ProjectPath(), diskW, diskH);
        if (!autoProbeExpect(m_canvas && m_dirty && !m_canvas->HasUnsavedSourceChanges() &&
                             m_canvas->GetCanvasW() == kAutoLayoutProbeW &&
                             m_canvas->GetCanvasH() == kAutoLayoutProbeH,
                             "layout-precondition-dirty",
                             "layout dirty state/size mismatch")) ok = false;
        if (!autoProbeExpect(diskReadOk && diskW != kAutoLayoutProbeW &&
                             diskH != kAutoLayoutProbeH,
                             "layout-precondition-disk-old", "disk already has probe size")) ok = false;
        if (!autoProbeExpect(m_mainWndProcHooked && m_mainHwnd != nullptr,
                             "layout-hwnd-hook", "main window WndProc hook not installed")) ok = false;
        if (!ok) {
            autoProbeAbort("layout init checks failed");
            return;
        }
#ifdef _WIN32
        const BOOL posted = PostMessageW(static_cast<HWND>(m_mainHwnd), WM_CLOSE, 0, 0);
        if (!autoProbeExpect(posted != 0, "layout-post-wm-close", "PostMessageW(WM_CLOSE) failed")) {
            autoProbeAbort("layout PostMessageW failed");
            return;
        }
#else
        autoProbeExpect(false, "layout-post-wm-close", "non-Windows");
        autoProbeAbort("non-Windows");
        return;
#endif
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A7_CONFIRM_CANCEL;
        return;
    }
    case AP_A7_CONFIRM_CANCEL: {
        if (!autoProbeConfirmDialogVisible()) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "layout-confirm-visible", "dialog did not appear");
                autoProbeAbort("layout confirm not visible");
            }
            return;
        }
        bool ok = true;
        if (!autoProbeExpect(!m_exitRequested, "layout-confirm-still-running",
                             "m_exitRequested set while confirmation visible")) ok = false;
        if (!autoProbeExpect(m_canvas && m_dirty &&
                             !m_canvas->HasUnsavedSourceChanges() &&
                             m_canvas->GetCanvasW() == kAutoLayoutProbeW &&
                             m_canvas->GetCanvasH() == kAutoLayoutProbeH,
                             "layout-confirm-dirty-only", "layout dirty/size lost")) ok = false;
        const std::string cap = m_exitConfirmLabel.IsValid()
            ? m_exitConfirmLabel.GetString(PropertyNames::kCaption) : std::string();
        if (!autoProbeExpect(cap.find(u8"[工程/布局]") != std::string::npos &&
                             cap.find("exitproj_layout") != std::string::npos &&
                             cap.find("src/events.c") == std::string::npos,
                             "layout-confirm-lists-layout-only", "caption layout entry mismatch")) ok = false;
        if (!ok) {
            autoProbeAbort("layout confirm checks failed");
            return;
        }
        autoProbeClickButton(m_exitConfirmDlg, m_exitConfirmCancelBtn, "layout-cancel");
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A7_CANCEL_WAIT;
        return;
    }
    case AP_A7_CANCEL_WAIT: {
        if (autoProbeConfirmDialogVisible() || m_exitRequested) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "layout-cancel-hides-dialog",
                                "dialog still visible after cancel click");
                autoProbeAbort("layout cancel click no effect");
            }
            return;
        }
        bool ok = true;
        if (!autoProbeExpect(!m_exitRequested && m_canvas && m_dirty &&
                             !m_canvas->HasUnsavedSourceChanges() &&
                             m_canvas->GetCanvasW() == kAutoLayoutProbeW &&
                             m_canvas->GetCanvasH() == kAutoLayoutProbeH,
                             "layout-cancel-retained", "layout dirty/size lost after cancel")) ok = false;
        float diskW = 0.0f, diskH = 0.0f;
        if (!autoProbeExpect(m_canvas &&
                             appReadSavedCanvasSize(m_canvas->ProjectPath(), diskW, diskH) &&
                             diskW != kAutoLayoutProbeW && diskH != kAutoLayoutProbeH,
                             "layout-cancel-disk-unchanged",
                             "layout disk changed after cancel")) ok = false;
        if (!ok) {
            autoProbeAbort("layout cancel checks failed");
            return;
        }
#ifdef _WIN32
        const BOOL posted = PostMessageW(static_cast<HWND>(m_mainHwnd), WM_CLOSE, 0, 0);
        if (!autoProbeExpect(posted != 0, "layout-close2-post", "PostMessageW(WM_CLOSE) failed")) {
            autoProbeAbort("layout close2 post failed");
            return;
        }
#else
        autoProbeExpect(false, "layout-close2-post", "non-Windows");
        autoProbeAbort("non-Windows");
        return;
#endif
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A7_CLOSE2_POST;
        return;
    }
    case AP_A7_CLOSE2_POST: {
        if (!autoProbeConfirmDialogVisible()) {
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "layout-close2-confirm-visible",
                                "dialog did not appear on second WM_CLOSE");
                autoProbeAbort("layout close2 confirm not visible");
            }
            return;
        }
        bool ok = true;
        if (!autoProbeExpect(!m_exitRequested && m_canvas && m_dirty &&
                             m_canvas->GetCanvasW() == kAutoLayoutProbeW &&
                             m_canvas->GetCanvasH() == kAutoLayoutProbeH,
                             "layout-close2-confirm-running", "state mismatch before save-all")) ok = false;
        if (!ok) {
            autoProbeAbort("layout close2 confirm checks failed");
            return;
        }
        autoProbeClickButton(m_exitConfirmDlg, m_exitConfirmSaveBtn, "layout-save-all");
        m_autoProbeWait = 0;
        m_autoProbeState = AP_A7_SAVE_WAIT;
        return;
    }
    case AP_A7_SAVE_WAIT: {
        if (!m_exitRequested) {
            if (!m_exitConfirmError.empty()) {
                autoProbeExpect(false, "layout-save-all-exit",
                                "save failed: " + m_exitConfirmError);
                autoProbeAbort("layout save-all failed");
                return;
            }
            if (++m_autoProbeWait > kAutoProbeDialogWaitFrames) {
                autoProbeExpect(false, "layout-save-all-exit",
                                "save-all click did not exit");
                autoProbeAbort("layout save-all click no effect");
            }
            return;
        }
        bool ok = true;
        if (!autoProbeExpect(!autoProbeConfirmDialogVisible() && !m_dirty && m_canvas &&
                             !m_canvas->HasUnsavedSourceChanges(),
                             "layout-save-all-exit-clean",
                             "state not clean after layout save-all")) ok = false;
        float savedW = 0.0f, savedH = 0.0f;
        if (!autoProbeExpect(m_canvas &&
                             appReadSavedCanvasSize(m_canvas->ProjectPath(), savedW, savedH) &&
                             savedW == kAutoLayoutProbeW && savedH == kAutoLayoutProbeH,
                             "layout-save-all-disk-saved",
                             "saved layout canvas size mismatch")) ok = false;
        if (!autoProbeExpect(m_previewUi == nullptr, "layout-save-all-no-preview",
                             "preview window left open")) ok = false;
        if (!ok) {
            autoProbeAbort("layout save-all exit checks failed");
            return;
        }
        autoProbeFinish(true);
        m_autoProbeState = AP_DONE;
        return;
    }
    default:
        return;
    }
}

int App::run(int autoSeconds) {
    // 构建标识（用户排障：核对运行实例与构建时间——旧进程常致"修复未生效"误判）
#ifdef _WIN32
    SetUnhandledExceptionFilter(&unhandledExceptionLog);   // P0-105：挂死/退出定位
#endif
    std::printf("[App] CornerstoneDesigner build %s\n", CORNERSTONE_BUILD_TIMESTAMP);
    const bool autoMode = autoSeconds > 0;
    const std::string originalDesignerTheme = m_designerTheme;
    std::chrono::steady_clock::time_point deadline;
    struct AutoSettingsRestore {
        bool active = false;
        bool existed = false;
        std::string path;
        std::string bytes;
        ~AutoSettingsRestore() {
            if (!active) return;
            if (existed) {
                if (!appWriteFileBytes(path, bytes))
                    std::printf("[App] failed to restore designer_settings.json\n");
            } else {
                std::error_code ec;
                std::filesystem::remove(appFsPath(path), ec);
            }
        }
    } autoSettingsRestore;
    if (autoMode) {
        // 快照必须先于任何落盘（含命令行路径打开的最近文件写入），退出还原原始字节
        m_autoSettingsGuard = true;
        m_autoOriginalDesignerTheme = originalDesignerTheme;
        autoSettingsRestore.path = exeRelative(kSettingsFileName);
        std::error_code existsEc;
        const bool existed = std::filesystem::exists(appFsPath(autoSettingsRestore.path), existsEc);
        if (existsEc) {
            m_autoSettingsWriteBlocked = true;
            std::printf("[App] auto mode cannot inspect designer_settings.json (%s); persistence disabled\n",
                        existsEc.message().c_str());
        } else if (existed) {
            if (appReadFileBytes(autoSettingsRestore.path, autoSettingsRestore.bytes)) {
                autoSettingsRestore.existed = true;
                autoSettingsRestore.active = true;
            } else {
                m_autoSettingsWriteBlocked = true;
                std::printf("[App] auto mode cannot read existing designer_settings.json; leaving it untouched\n");
            }
        } else {
            autoSettingsRestore.active = true;   // 原本不存在：退出时删除自动模式新建的文件
        }
    }
    // 命令行路径参数：启动即打开（超长路径不经文件对话框——不依赖系统长路径注册表）
    if (!m_openPathArg.empty() && m_canvas) {
        std::string ext;
        const size_t dot = m_openPathArg.find_last_of('.');
        if (dot != std::string::npos) ext = m_openPathArg.substr(dot);
        for (auto& ch : ext) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        std::string err;
        const bool ok = ext == ".cdproj" ? m_canvas->OpenProjectDocument(m_openPathArg, err)
                                         : m_canvas->OpenProject(m_openPathArg);
        std::printf("[App] open argv path: %s -> %s%s%s\n", m_openPathArg.c_str(), ok ? "OK" : "FAIL",
                    (!ok && !err.empty()) ? " : " : "", (!ok && !err.empty()) ? err.c_str() : "");
        if (ok) {
            recordRecentFile(m_openPathArg, true);
            m_dirty = false;
            updateWindowTitle();
        }
    }
    if (autoMode && m_designerTheme != "dark") {
        // 自动化回归以暗色设计器主题为确定性基线（仅运行期覆盖；退出恢复设置文件与原主题）
        m_designerTheme = "dark";
        if (!applyDesignerTheme()) {
            std::printf("[Theme] auto dark base apply failed; restoring previous designer theme\n");
            m_designerTheme = originalDesignerTheme;
            applyDesignerTheme();
        }
    }
    if (autoMode) {
        // auto=3（预览冒烟）需更多帧完成像素校验（Present 前捕获额外一帧）
        // auto=2/3 需容纳新引擎 Debug 启动 + 自测/预览；仍由帧末 deadline 收尾
        // auto=4/5（阶段 2 UI/退出探针）独立状态机，deadline 15s，由探针自身收尾打印 FAIL
        const bool probeMode = autoSeconds >= 4 && autoSeconds <= 7;
        const int secs = (autoSeconds == 2) ? 8
                       : (autoSeconds == 6 ? kAuto6DeadlineSeconds
                       : ((autoSeconds == 3 || probeMode) ? kAutoProbeDeadlineSeconds
                                                          : autoSeconds));
        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(secs);
        if (probeMode) {
            m_autoProbeMode = autoSeconds;
            m_autoProbeState = (autoSeconds == 4) ? AP_INIT
                             : (autoSeconds == 5) ? AP_A5_INIT
                             : (autoSeconds == 6) ? AP_A6_INIT : AP_A7_INIT;
            m_autoProbeWait = 0;
            m_autoProbePass = 0;
            m_autoProbeFail = 0;
            m_autoProbeAborting = false;
            m_autoProbeAbortWait = 0;
            m_autoProbeDone = false;
            m_autoProbeHotkeyOpenOk = false;
            m_autoProbeHotkeyRouteOk = false;
            const int probeSecs = (autoSeconds == 6) ? kAuto6DeadlineSeconds
                                                     : kAutoProbeDeadlineSeconds;
            std::printf("[App] auto=%d probe (%ds deadline)\n", autoSeconds, probeSecs);
        } else {
            std::printf("[App] auto=%d seconds\n", autoSeconds);
        }
    }

    using Clock = std::chrono::steady_clock;
    auto last = Clock::now();
    auto lastLogRotateCheck = Clock::now();
    int frame = 0;

    while (!m_exitRequested) {
        // P0-105/P0-107：控件树右键菜单（右键命中 tvTree → GetNodeAt 行命中 →
        // 先同步选中光标行，再弹菜单；滚动条/空白/树外不弹 ✗）
        {
            float rx = 0, ry = 0;
            if (m_sdl.pollRight(rx, ry)) {
                auto tree = m_ui->FindControl("tvTree");
                if (tree.IsValid()) {
                    const auto r = tree.GetRect();
                    if (rx >= r.x && rx < r.x + r.w && ry >= r.y && ry < r.y + r.h &&
                        m_treeMenu.IsValid()) {
                        const std::string rowId = m_ui->TreeViewGetNodeAt(tree, rx, ry);
                        if (!rowId.empty()) {
                            if (m_canvas) m_canvas->selectTreeRow(rowId);   // 模型+树同步 ✓
                            m_ui->ContextMenuShow(m_treeMenu, rx, ry);
                        }
                    }
                }
                // C3：工具箱组件右键（编辑/删除定义 ✗）
                auto tbox = m_ui->FindControl("tvToolbox");
                if (tbox.IsValid() && m_toolboxMenu.IsValid() && m_canvas) {
                    const auto r = tbox.GetRect();
                    if (rx >= r.x && rx < r.x + r.w && ry >= r.y && ry < r.y + r.h) {
                        const std::string node = m_ui->TreeViewGetNodeAt(tbox, rx, ry);
                        if (!node.empty() && m_canvas->IsComponentName(node)) {
                            m_toolboxMenuTarget = node;
                            m_ui->ContextMenuShow(m_toolboxMenu, rx, ry);
                        }
                    }
                }
            }
        }
        // P0-103：菜单开启态帧起始快照——菜单浮层上的点击不穿透到画布 SDL 轮询。
        // 引擎已统一延迟菜单回调（下一帧 flush），故穿透抑制须在"点击帧"（本帧）标记：
        // 帧起始若菜单开启（active-index ≠ -1）→ 本帧画布交互整体跳过（含点击/框选）。
        if (m_canvas) {
            auto mb = m_ui->FindControl("menuBar");
            const int ai = mb.IsValid() ? mb.GetInt(PropertyNames::kActiveIndex) : -2;
            if (ai != -1)
                m_canvas->SuppressCanvasClickThisFrame();
        }
        // 帧首记录文本焦点（菜单点击/分发可能改变焦点，供菜单撤销/重做缓存目标）
        m_menuFocusEditControl = Control();
        m_menuFocusEditEditable = false;
        if (m_ui) {
            const UICornerstone::FocusedEditInfo focus = m_ui->GetFocusedEditInfo();
            if (isFocusedTextControl(focus)) {
                m_menuFocusEditControl = focus.control;
                m_menuFocusEditEditable = focus.editable;
            }
        }
        m_ui->ProcessEvents();
        // 设计 21 阶段 2：WM_CLOSE（WndProc 宿主标志）/ 引擎 quit 统一进入退出确认入口；
        // 无未保存源码直接退出，非探针模式立即结束主循环（避免退出帧再渲染/交互）。
        handleExitRequestFlags();
        if (m_exitRequested && m_autoProbeMode == 0) break;
        // P0-100：OS 拖入处理（泵后——避免泵内重入；.csd 打开 / .json 导入 / 其余忽略）
        if (!m_pendingDropPath.empty() && m_canvas) {
            const std::string dp = m_pendingDropPath;
            m_pendingDropPath.clear();
            std::string ext;
            const size_t dot = dp.find_last_of('.');
            if (dot != std::string::npos) {
                ext = dp.substr(dot);
                for (auto& ch : ext)
                    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            }
            if ((ext == ".csd" || ext == ".cdproj") &&
                !confirmDiscardSourceChanges("拖入打开工程", true)) {
                m_canvas->SetStatusHint(u8"已取消拖入打开（仍有未保存修改）");
            } else if (ext == ".csd") {
                const bool ok = m_canvas->OpenProject(dp);
                std::printf("[Drop] open %s -> %s\n", dp.c_str(), ok ? "OK" : "FAIL");
                if (ok) {
                    recordRecentFile(dp, true);
                    m_dirty = false;
                    updateWindowTitle();
                }
            } else if (ext == ".cdproj") {
                std::string derr;
                const bool ok = m_canvas->OpenProjectDocument(dp, derr);
                std::printf("[Drop] open project %s -> %s%s%s\n", dp.c_str(), ok ? "OK" : "FAIL",
                            (!ok && !derr.empty()) ? " : " : "", (!ok && !derr.empty()) ? derr.c_str() : "");
                if (ok) {
                    recordRecentFile(dp, true);
                    m_dirty = false;
                    updateWindowTitle();
                } else if (!derr.empty()) {
                    m_canvas->SetStatusHint(u8"拖入打开失败：" + derr);
                }
            } else if (ext == ".json") {
                std::printf("[Drop] import %s\n", dp.c_str());
                m_canvas->ImportLayout(dp);
            }
        }
        // 最近文件延迟一帧：等 ProcessEvents 完成菜单关闭和本帧清屏，避免 Recent 面板残留闪动。
        if (m_pendingRecentOpen >= 0) {
            if (m_pendingRecentWait > 0) {
                --m_pendingRecentWait;
            } else {
                const size_t idx = (size_t)m_pendingRecentOpen;
                m_pendingRecentOpen = -1;
                presentCleanFrame();
                openRecentFile(idx);
            }
        }
        if (m_pendingRecentRefresh) {
            if (m_pendingRecentRefreshWait > 0) --m_pendingRecentRefreshWait;
            else {
                m_pendingRecentRefresh = false;
                refreshRecentMenu();
            }
        }
        // 快捷键边沿每帧都轮询：F5/Ctrl+J 在代码编辑器可见时不路由到画布；
        // Ctrl+Z/Y（及 Ctrl+Shift+Z）按焦点文本控件 → 活动代码编辑页 → 画布路由：
        // 焦点为任意 EditBox 系（含只读/禁用/隐藏）时宿主不重复处理；否则文本撤销/重做
        // 作用于活动文档，画布页无文本焦点时作用于画布。
        const bool codeEditorOpen = m_canvas && m_canvas->IsCodeEditorOpen();
        const bool f5Edge = m_sdl.pollF5Key();
        const bool undoEdge = m_sdl.pollUndoKey();
        const bool redoEdge = m_sdl.pollRedoKey();
        const bool jsonEdge = m_sdl.pollJsonKey();
        if (!codeEditorOpen) {
            if (f5Edge) togglePreview();   // 预览模式切换（菜单快捷键 F5）
            if (jsonEdge && m_canvas)
                m_canvas->ShowRawJsonDialog();   // F3.5：Ctrl+J 原始 JSON（菜单同动作 ✗）
        }
        if ((undoEdge || redoEdge) && !m_previewUi && m_canvas && m_ui) {
            const UICornerstone::FocusedEditInfo focus = m_ui->GetFocusedEditInfo();
            if (!isFocusedTextControl(focus)) performUndoRedo(!undoEdge && redoEdge, false);
        }
        refreshMenuStates();   // 菜单"撤销/重做"可用态（按焦点文本控件/编辑页/画布路由）
        if (autoMode && autoSeconds == 1 && frame == 30) {
            // 工具条宽度跟随校验（canvasToolbar top-stretch）＋菜单项 id 可达性探针
            auto tb = m_ui->FindControl("canvasToolbar");
            auto ca = m_ui->FindControl("canvasArea");
            if (tb.IsValid() && ca.IsValid()) {
                const float bw = tb.GetRect().w, aw = ca.GetRect().w;
                std::printf("[AUTO1] toolbar w=%.0f canvasArea w=%.0f -> %s\n",
                            bw, aw, (std::fabs(bw - aw) < 1.0f) ? "STRETCH-OK" : "STRETCH-FAIL");
            }
            // P0-87 + F2.5 端到端：菜单项可达 + 空撤销栈应已置灰（refreshMenuStates 首帧写入）
            auto mi = m_ui->FindControl("miUndo");
            const bool miOk = mi.IsValid();
            const bool miDisabled = miOk && !mi.GetBool(PropertyNames::kEnabled);
            auto mr = m_ui->FindControl("miRedo");
            const bool mrDisabled = mr.IsValid() && !mr.GetBool(PropertyNames::kEnabled);
            std::printf("[AUTO1] miUndo valid=%d disabled=%d miRedo disabled=%d -> %s\n",
                        miOk ? 1 : 0, miDisabled ? 1 : 0, mrDisabled ? 1 : 0,
                        (miOk && miDisabled && mrDisabled) ? "MENU-STATE-OK" : "MENU-STATE-PENDING");
            // P0-88：MenuBar 激活索引只读回钩子活性（常规态应为 -1；点击项后复位由引擎测试覆盖）
            auto mb = m_ui->FindControl("menuBar");
            const int activeIdx = mb.IsValid() ? mb.GetInt(PropertyNames::kActiveIndex) : -2;
            std::printf("[AUTO1] menuBar active-index=%d -> %s\n", activeIdx,
                        (activeIdx == -1) ? "MENU-IDLE-OK" : "MENU-IDLE-FAIL");
            std::printf("[AUTO1] settings lastFileDir='%s' lastFolderDir='%s'\n",
                        m_lastFileDir.c_str(), m_lastFolderDir.c_str());
            // F5.4：最近文件内存逻辑（去重提升/上限 10/动态菜单装载/空列表置灰——persist=false 免写盘）
            {
                const std::vector<std::string> saved = m_recentFiles;
                recordRecentFile("Temp/st_recent_a.csd", false);
                recordRecentFile("Temp/st_recent_b.csd", false);
                recordRecentFile("Temp/st_recent_a.csd", false);   // 提升到顶（统一规范为 '\'）
                const bool orderOk = !m_recentFiles.empty() &&
                                     m_recentFiles[0] == "Temp\\st_recent_a.csd";
                const size_t sepCount = m_recentFiles.size();
                recordRecentFile("Temp\\st_recent_a.csd", false);   // '/' 与 '\' 视为同一记录
                const bool sepOk =
                    m_recentFiles.size() == sepCount &&
                    m_recentFiles[0] == "Temp\\st_recent_a.csd" &&
                    std::count(m_recentFiles.begin(), m_recentFiles.end(),
                               "Temp\\st_recent_a.csd") == 1;
                for (int i = 0; i < 12; ++i)
                    recordRecentFile("Temp/st_recent_" + std::to_string(i) + ".csd", false);
                const bool capOk = m_recentFiles.size() == 10;
                auto rm = m_ui->FindControl("recentMenu");
                // P0-98 动态端到端：自持面板项数与列表一致（Remove/Add 复用重建 ✓）
                const bool menuOk = rm.IsValid() && rm.GetBool(PropertyNames::kEnabled) &&
                                    m_recentItems.size() == m_recentFiles.size();
                auto sameRgb = [](const UIColor& a, const UIColor& b) {
                    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
                };
                const UIColor rpBg = m_recentPanel.IsValid()
                    ? m_recentPanel.GetColor(PropertyNames::kBackground) : UIColor{};
                const UIColor rpText = m_recentPanel.IsValid()
                    ? m_recentPanel.GetColor(PropertyNames::kText) : UIColor{};
                const UIColor rpHover = m_recentPanel.IsValid()
                    ? m_recentPanel.GetColor(PropertyNames::kStateHover) : UIColor{};
                const bool recentPanelStyleOk = m_recentPanel.IsValid() &&
                    sameRgb(rpBg, Palette::PanelBg()) && sameRgb(rpText, Palette::Text()) &&
                    sameRgb(rpHover, Palette::MenuHoverBg()) &&
                    m_recentPanel.GetBool(PropertyNames::kBorderVisible);
                std::printf("[AUTO1] recent order=%d sep=%d cap=%d menu=%d dyn=%zu panelTheme=%d -> %s\n",
                            orderOk ? 1 : 0, sepOk ? 1 : 0,
                            (int)m_recentFiles.size(), menuOk ? 1 : 0,
                            m_recentItems.size(), recentPanelStyleOk ? 1 : 0,
                            (orderOk && sepOk && capOk && menuOk && recentPanelStyleOk)
                                ? "RECENT-OK" : "RECENT-FAIL");
                m_recentFiles.clear();
                refreshRecentMenu();
                const bool emptyOk = rm.IsValid() && !rm.GetBool(PropertyNames::kEnabled) &&
                                     m_recentItems.empty();
                std::printf("[AUTO1] recent empty-disable=%d -> %s\n",
                            emptyOk ? 1 : 0, emptyOk ? "RECENT-EMPTY-OK" : "RECENT-EMPTY-FAIL");
                // 标题压缩（用户提问：超长路径出屏）——预算内原样；超长保留"…\尾段\文件名"
                {
                    const std::string shortP = "C:\\proj\\a.csd";
                    const std::string longP =
                        "C:\\very\\long\\directory\\structure\\deep\\nested\\sub\\folder\\"
                        "another\\level\\project_files\\documents\\final\\selftest_recent_"
                        "extremely_long_file_name_for_menu_width_test.csd";
                    const std::string cs = compactPathForMenu(shortP);
                    const std::string cl = compactPathForMenu(longP);
                    const bool compactOk = cs == shortP &&
                        cl.rfind("\xE2\x80\xA6", 0) == 0 &&
                        cl.size() < longP.size() &&
                        cl.find("width_test.csd") != std::string::npos;
                    std::printf("[AUTO1] recent compact=%d (%.20s...) -> %s\n",
                                compactOk ? 1 : 0, cl.c_str(),
                                compactOk ? "COMPACT-OK" : "COMPACT-FAIL");
                }
                m_recentFiles = saved;   // 还原（不持久化）
                refreshRecentMenu();
                // P0-100/P0-101：拖入链路端到端——保存探针项目 + 合成拖放推送（注册回调 → thunk →
                // 泵后消费；帧 40 校验）。指针式载荷：push 时引擎深拷贝，源字符串调用后即可失效 ✓
                if (m_canvas) {
                    m_canvas->SaveProject("Temp/drop_probe.csd");
                    const std::string dp = "Temp/drop_probe.csd";
                    UIEventDropFile df{};
                    df.path = dp.c_str();
                    df.x = df.y = 0.0f;
                    df.isText = 0;
                    UIEvent ue{};
                    ue.type = UI_EVENT_DROP_FILE;
                    std::memcpy(ue.data, &df, sizeof(df));
                    m_ui->PushEvent(ue);
                }
                // 代码编辑显示选项：codeEditor 设置读写往返（恢复原设置文件）
                if (m_autoSettingsWriteBlocked) {
                    std::printf("[AUTO1] code-editor options probe skipped (settings persistence blocked)\n");
                } else {
                    const std::string sp = exeRelative(kSettingsFileName);
                    std::string orig;
                    const bool hadOrig = appReadFileBytes(sp, orig);
                    const CodeEditorOptions before = m_codeEditorOptions;
                    const std::string savedLastFile = m_lastFileDir;
                    const std::string savedLastFolder = m_lastFolderDir;
                    const std::vector<std::string> savedRecent = m_recentFiles;
                    CodeEditorOptions probe;
                    probe.fontName = "harmonyos-sans-sc-regular";
                    probe.fontSize = 18;
                    probe.lineHeight = 24;
                    probe.showLineNumbers = false;
                    probe.currentLineHighlight = false;
                    probe.tabWidth = 8;
                    m_codeEditorOptions = probe;
                    saveSettings();
                    m_codeEditorOptions = CodeEditorOptions{};
                    loadSettings();
                    const bool roundOk =
                        m_codeEditorOptions.fontName == probe.fontName &&
                        m_codeEditorOptions.fontSize == probe.fontSize &&
                        m_codeEditorOptions.lineHeight == probe.lineHeight &&
                        m_codeEditorOptions.showLineNumbers == probe.showLineNumbers &&
                        m_codeEditorOptions.currentLineHighlight == probe.currentLineHighlight &&
                        m_codeEditorOptions.tabWidth == probe.tabWidth;
                    nlohmann::json bad;
                    bad["codeEditor"] = {
                        { "font", "maplemono-nf-cn-regular" },
                        { "fontSize", 16 },
                        { "lineHeight", 22 },
                        { "showLineNumbers", true },
                        { "currentLineHighlight", true },
                        { "tabWidth", 0 }
                    };
                    auto badTabOk = [&](const nlohmann::json& value) {
                        bad["codeEditor"]["tabWidth"] = value;
                        appWriteFileBytes(sp, bad.dump(2));
                        m_codeEditorOptions = CodeEditorOptions{};
                        loadSettings();
                        return m_codeEditorOptions.tabWidth == CodeEditorOptions::kDefaultTabWidth;
                    };
                    const bool invalidOk =
                        badTabOk(0) && badTabOk(17) && badTabOk(nlohmann::json("4"));
                    m_codeEditorOptions = before;
                    m_lastFileDir = savedLastFile;
                    m_lastFolderDir = savedLastFolder;
                    m_recentFiles = savedRecent;
                    if (hadOrig) appWriteFileBytes(sp, orig);
                    else {
                        std::error_code rec;
                        std::filesystem::remove(appFsPath(sp), rec);
                    }
                    const bool optOk = roundOk && invalidOk;
                    std::printf("[AUTO1] code-editor options roundtrip=%d invalid=%d -> %s\n",
                                roundOk ? 1 : 0, invalidOk ? 1 : 0,
                                optOk ? "OPTIONS-OK" : "OPTIONS-FAIL");
                }
            }
        }
        if (autoMode && autoSeconds == 1 && frame == 40 && m_canvas) {
            // P0-100：拖入处理链路（泵后延迟消费）——待打开路径已被消费且项目已切换
            const bool dropOk = m_pendingDropPath.empty() &&
                                m_canvas->ProjectPath() == "Temp/drop_probe.csd";
            std::printf("[AUTO1] drop pipeline project='%s' -> %s\n",
                        m_canvas->ProjectPath().c_str(),
                        dropOk ? "DROP-OK" : "DROP-FAIL");
        }
        if (m_canvas) m_canvas->ProcessViewportEvents();   // 子视口事件循环（未消费事件回退 owner）
        syncRootToWindow();

        // auto=2：项目 IO 自测（放置→保存→打开→导出→导入往返；一次性）
        if (autoMode && autoSeconds == 2 && frame == 30 && m_canvas) {
            m_canvas->SelfTestIo("Temp");
            // 自测为长阻塞调用（秒级）——延长截止留 1s 帧窗口
            deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        }
        // auto=3：预览独立窗体冒烟（放置样例 → 多实例开→泵→退出）；校验延迟到
        // 泵内 Present 前（readback 须在缓冲交换前执行）
        if (autoMode && autoSeconds == 3 && frame == 30) {
            if (m_canvas) m_canvas->SelfTestPlaceSample();
            togglePreview();
            m_previewCheckPending = (bool)m_previewUi;
            if (m_previewCheckPending) pumpPreviewWindow(0.016);   // 立即泵一帧（Present 前跑校验）
        }
        if (autoMode && autoSeconds == 3 && frame == 50 && m_canvas) {
            // F7.3：报告导出端到端——report.md + screenshot.png（预览 1:1；dims=画布尺寸）
            const std::string rdir = "Temp/preview_report";
            std::ifstream rf(appFsPath(rdir + "/report.md"), std::ios::binary);
            const std::string rt((std::istreambuf_iterator<char>(rf)),
                                 std::istreambuf_iterator<char>());
            bool dimsOk = false;
            {
                std::ifstream pf(appFsPath(rdir + "/screenshot.png"), std::ios::binary);
                unsigned char hd[24] = {0};
                pf.read(reinterpret_cast<char*>(hd), 24);
                if (pf.good() && hd[0] == 0x89 && hd[1] == 'P' && hd[2] == 'N' && hd[3] == 'G') {
                    const int pw = (hd[16] << 24) | (hd[17] << 16) | (hd[18] << 8) | hd[19];
                    const int ph = (hd[20] << 24) | (hd[21] << 16) | (hd[22] << 8) | hd[23];
                    dimsOk = (pw == (int)m_canvas->GetCanvasW() && ph == (int)m_canvas->GetCanvasH());
                }
            }
            const bool mdOk = rt.find("预览实例 1:1 纯净截图") != std::string::npos;
            std::printf("[AUTO3] report preview-shot dims=%d md=%d -> %s\n",
                        dimsOk ? 1 : 0, mdOk ? 1 : 0,
                        (dimsOk && mdOk) ? "REPORT-OK" : "REPORT-FAIL");
        }

        auto now = Clock::now();
        double delta = std::chrono::duration<double>(now - last).count();
        last = now;
        if (!m_logFilePath.empty() &&
            now - lastLogRotateCheck >= std::chrono::seconds(1)) {
            lastLogRotateCheck = now;
            LogFile::rotateOpenLog(m_logFilePath, LogFile::kDesignerMaxBytes);
        }

        if (autoMode && autoSeconds != 4 && autoSeconds != 5 && autoSeconds != 6 &&
            autoSeconds != 7 && Clock::now() >= deadline) {
            std::printf("[AUTO] done, %d frames\n", frame);
            break;
        }

        m_ui->Update(delta);
        // Update 回调（按钮点击等）后先按单模态优先级推进退出确认挂起/恢复，
        // 再让探针断言观察最终状态；watcher/CodeEditor 每帧 Tick 后再次同步。
        if (m_canvas) resumeExitConfirmIfSuspended();
        if (m_autoProbeMode != 0) {
            autoProbeTick(frame, Clock::now() >= deadline);
            if (m_exitRequested) break;
        }
        if (m_canvas) {
            m_canvas->SetExternalOverlay(
                (m_canvasSizeDlg.IsValid() &&
                 m_canvasSizeDlg.GetBool(PropertyNames::kPopupVisible)) ||
                (m_resDlg.IsValid() &&
                 m_resDlg.GetBool(PropertyNames::kPopupVisible)) ||
                m_canvas->IsCodeEditorOpen() ||
                (m_exitConfirmDlg.IsValid() &&
                 m_exitConfirmDlg.GetBool(PropertyNames::kPopupVisible)) ||
                (m_projDlg.IsValid() && m_projDlg.GetBool(PropertyNames::kPopupVisible)) ||
                (m_optionsDlg.IsValid() &&
                 m_optionsDlg.GetBool(PropertyNames::kPopupVisible)));
            m_canvas->TickCodeEditor(delta);
            resumeExitConfirmIfSuspended();
            m_canvas->TickInput();                    // 画布交互（放置/选中/拖动）
            if (m_sdl.getMouseState) {
                float mx = 0, my = 0;
                const unsigned btn = m_sdl.getMouseState(&mx, &my);
                m_canvas->DragCodeEditor(mx, my, (btn & 1u) != 0);
                m_canvas->DragSlotDialog(mx, my, (btn & 1u) != 0);
            }
            m_canvas->UpdateViewport((float)delta);
        }
        // 布局引擎在 Update 中重排，须在其后读取 canvasArea 矩形做稳定检测
        if (m_canvas) m_canvas->TickLayout((float)delta);
        m_ui->Clear();
        m_ui->Render();
        if (m_canvas) m_canvas->RenderViewport();
        m_ui->RenderOverlays();
        m_ui->Present();
        pumpPreviewWindow(delta);   // 预览独立窗体（多实例泵；含关闭回收）

        if (frame == 0) {
            std::printf("[App] skeleton running (1920x1080)\n");
        }
        if (m_startupBringFrontPending && frame >= 30) {
            // Launcher 在 ready 后退出；延迟约半秒再抢前台，避免焦点退回旧应用。
            // Launcher 退出后只抢一次前台；不能永久置顶（会盖住其他应用）。
            m_ui->SetWindowAlwaysOnTop(false);
            if (!m_ui->SetWindowForeground())
                std::printf("[App] startup foreground failed\n");
            m_startupBringFrontPending = false;
        }
        frame++;
    }

    if (!autoMode) {
        captureWindowGeometry();
        saveSettings();
    }
    if (autoMode) {
        m_designerTheme = originalDesignerTheme;
        m_autoSettingsGuard = false;
        m_autoOriginalDesignerTheme.clear();
        m_autoSettingsWriteBlocked = false;
    }
    std::printf("[App] exit cleanly, %d frames\n", frame);
    return 0;
}

void App::shutdown() {
    // 设计 21 阶段 2：先恢复主窗口原 WndProc 并清属性（不得在引擎 Shutdown 后触碰窗口）
    AppMainWindowHook::uninstall(*this);
    // B2 退出顺序：先释放/解绑所有持有 UI 句柄的对象（含 CanvasPane 的 CodeEditor 析构），
    // 确保 ~CodeEditor 访问引擎时实例仍存活，再调用 m_ui->Shutdown()。
    if (m_canvas) {
        m_canvas->CloseCodeEditorProject();
        m_canvas->Destroy();
        m_canvas.reset();
    }
    m_previewUi.reset();
    // App 持有的其余 Control 包装对象在引擎销毁前失效
    m_projDlg = Control();
    m_projName = Control();
    m_projParent = Control();
    m_projLang = Control();
    m_projHint = Control();
    m_canvasSizeDlg = Control();
    m_dlgCanvasW = Control();
    m_dlgCanvasH = Control();
    m_resDlg = Control();
    m_dlgResName = Control();
    m_dlgResPathEdit = Control();
    m_treeMenu = Control();
    m_toolboxMenu = Control();
    m_recentPanel = Control();
    m_recentItems.clear();
    m_exitConfirmDlg = Control();
    m_exitConfirmLabel = Control();
    m_exitConfirmSaveBtn = Control();
    m_exitConfirmDiscardBtn = Control();
    m_exitConfirmCancelBtn = Control();
    m_optionsDlg = Control();
    m_optFontCombo = Control();
    m_optSizeCombo = Control();
    m_optLineHeightCombo = Control();
    m_optTabWidthCombo = Control();
    m_optShowLineNumbers = Control();
    m_optCurrentLineHighlight = Control();
    m_menuFocusEditControl = Control();
    if (m_ui) m_ui->Shutdown();
}

}  // namespace Designer
