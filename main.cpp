// PARTICLE FIGHTERS - single-exe Windows wrapper (WebView2 host, SVG embedded)
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl.h>
#include <string>
#include "WebView2.h"
#include "svg_data.h"
#pragma comment(lib, "gdi32.lib")

using namespace Microsoft::WRL;

static HWND g_hwnd;
static ComPtr<ICoreWebView2Environment> g_env;
static ComPtr<ICoreWebView2Controller> g_ctrl;
static ComPtr<ICoreWebView2> g_view;
static bool g_full = false;
static WINDOWPLACEMENT g_prev = { sizeof(g_prev) };

static void ToggleFullscreen() {
    DWORD style = GetWindowLong(g_hwnd, GWL_STYLE);
    if (!g_full) {
        MONITORINFO mi = { sizeof(mi) };
        if (GetWindowPlacement(g_hwnd, &g_prev) &&
            GetMonitorInfo(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLong(g_hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(g_hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            g_full = true;
        }
    } else {
        SetWindowLong(g_hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(g_hwnd, &g_prev);
        SetWindowPos(g_hwnd, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g_full = false;
    }
}

static void Resize() {
    if (g_ctrl) { RECT r; GetClientRect(g_hwnd, &r); g_ctrl->put_Bounds(r); }
}

static void InitWebView() {
    wchar_t base[MAX_PATH] = {};
    SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, base);
    std::wstring dataDir = std::wstring(base) + L"\\ParticleFighters";

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, dataDir.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
        [](HRESULT res, ICoreWebView2Environment* env) -> HRESULT {
            if (FAILED(res) || !env) {
                MessageBoxW(g_hwnd, L"Could not start the Microsoft Edge WebView2 Runtime.\n"
                    L"Install it from https://go.microsoft.com/fwlink/p/?LinkId=2124703",
                    L"Particle Fighters", MB_ICONERROR);
                PostQuitMessage(1); return S_OK;
            }
            g_env = env;
            env->CreateCoreWebView2Controller(g_hwnd,
                Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                [](HRESULT r2, ICoreWebView2Controller* c) -> HRESULT {
                    if (FAILED(r2) || !c) { PostQuitMessage(1); return S_OK; }
                    g_ctrl = c; c->get_CoreWebView2(&g_view);

                    ComPtr<ICoreWebView2Settings> s; g_view->get_Settings(&s);
                    s->put_AreDefaultContextMenusEnabled(FALSE);
                    s->put_AreDevToolsEnabled(FALSE);
                    s->put_IsStatusBarEnabled(FALSE);
                    s->put_IsZoomControlEnabled(FALSE);
                    ComPtr<ICoreWebView2Settings3> s3;
                    if (SUCCEEDED(s.As(&s3))) s3->put_AreBrowserAcceleratorKeysEnabled(FALSE);

                    // Serve the embedded SVG from memory
                    g_view->AddWebResourceRequestedFilter(L"https://particlefighters.local/*",
                        COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
                    EventRegistrationToken t;
                    g_view->add_WebResourceRequested(
                        Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                        [](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* a) -> HRESULT {
                            IStream* st = SHCreateMemStream(svg_data, svg_len);
                            ComPtr<ICoreWebView2WebResourceResponse> resp;
                            g_env->CreateWebResourceResponse(st, 200, L"OK",
                                L"Content-Type: image/svg+xml\r\nCache-Control: no-store", &resp);
                            if (st) st->Release();
                            a->put_Response(resp.Get());
                            return S_OK;
                        }).Get(), &t);

                    // F11 = fullscreen
                    c->add_AcceleratorKeyPressed(
                        Callback<ICoreWebView2AcceleratorKeyPressedEventHandler>(
                        [](ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs* a) -> HRESULT {
                            COREWEBVIEW2_KEY_EVENT_KIND k; UINT vk;
                            a->get_KeyEventKind(&k); a->get_VirtualKey(&vk);
                            if (vk == VK_F11 && (k == COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN ||
                                k == COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN)) {
                                ToggleFullscreen(); a->put_Handled(TRUE);
                            }
                            return S_OK;
                        }).Get(), &t);

                    Resize();
                    g_view->add_NavigationCompleted(
                        Callback<ICoreWebView2NavigationCompletedEventHandler>(
                        [](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                            if (g_ctrl) g_ctrl->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
                            return S_OK;
                        }).Get(), &t);
                    g_view->Navigate(L"https://particlefighters.local/index.svg");
                    return S_OK;
                }).Get());
            return S_OK;
        }).Get());
    if (FAILED(hr)) {
        MessageBoxW(g_hwnd, L"Microsoft Edge WebView2 Runtime not found.\n"
            L"Install it from https://go.microsoft.com/fwlink/p/?LinkId=2124703",
            L"Particle Fighters", MB_ICONERROR);
        PostQuitMessage(1);
    }
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_SIZE: Resize(); return 0;
    case WM_ACTIVATE: if (LOWORD(w) != WA_INACTIVE && g_ctrl) g_ctrl->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC); return 0;
    case WM_SETFOCUS: if (g_ctrl) g_ctrl->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProc(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int show) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc; wc.hInstance = hi; wc.lpszClassName = L"PFWrap";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(3, 6, 10));
    wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    RegisterClassW(&wc);
    g_hwnd = CreateWindowExW(0, L"PFWrap", L"PARTICLE FIGHTERS", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1280, 800, nullptr, nullptr, hi, nullptr);
    ShowWindow(g_hwnd, show); UpdateWindow(g_hwnd);
    InitWebView();
    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0)) { TranslateMessage(&msg); DispatchMessage(&msg); }
    return (int)msg.wParam;
}
