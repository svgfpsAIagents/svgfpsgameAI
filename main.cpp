// PARTICLE FIGHTERS - single-exe Windows wrapper (WebView2 host, SVG embedded)
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <xinput.h>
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


// ---------- Native XInput -> page bridge (bypasses Chromium's gamepad stack) ----------
typedef DWORD (WINAPI *PFN_XInputGetState)(DWORD, XINPUT_STATE*);
static PFN_XInputGetState g_XGet = nullptr;
static std::wstring g_lastPadMsg;
static unsigned g_padTick = 0;
static bool g_padPresent[4] = {};

static const wchar_t* kPadShim = LR"JS(
(function(){
 if(window.__xshim)return; window.__xshim=1;
 const pads=[null,null,null,null];
 const orig=navigator.getGamepads?navigator.getGamepads.bind(navigator):function(){return [];};
 Object.defineProperty(navigator,'getGamepads',{configurable:true,writable:true,value:function(){
   for(let i=0;i<4;i++) if(pads[i]) return pads.slice();
   return orig();
 }});
 function mk(i){return {id:'Xbox 360 Controller (XInput STANDARD GAMEPAD Vendor: 045e Product: 028e)',index:i,
   connected:true,mapping:'standard',timestamp:performance.now(),axes:[0,0,0,0],
   buttons:Array.from({length:17},function(){return {pressed:false,touched:false,value:0};})};}
 function fire(type,p){try{const ev=new Event(type);ev.gamepad=p;window.dispatchEvent(ev);}catch(e){}}
 function hook(){
  if(!(window.chrome&&window.chrome.webview)){setTimeout(hook,20);return;}
  window.chrome.webview.addEventListener('message',function(e){
   const parts=String(e.data).split(';');
   for(let i=0;i<4;i++){
    const s=parts[i];
    if(!s||s==='-'){ if(pads[i]){const o=pads[i];o.connected=false;pads[i]=null;fire('gamepaddisconnected',o);} continue; }
    const v=s.split(',').map(Number);
    let p=pads[i]; const isNew=!p; if(!p){p=pads[i]=mk(i);}
    p.axes=[v[0],v[1],v[2],v[3]]; p.timestamp=performance.now();
    const mask=v[6]|0;
    for(let b=0;b<16;b++){ if(b===6||b===7)continue; const on=((mask>>b)&1)===1; const B=p.buttons[b]; B.pressed=on;B.touched=on;B.value=on?1:0; }
    p.buttons[6].value=v[4]; p.buttons[6].pressed=v[4]>0.5; p.buttons[6].touched=v[4]>0;
    p.buttons[7].value=v[5]; p.buttons[7].pressed=v[5]>0.5; p.buttons[7].touched=v[5]>0;
    if(isNew)fire('gamepadconnected',p);
   }
  });
 }
 hook();
})();
)JS";

static void PollPads() {
    if (!g_XGet || !g_view) return;
    g_padTick++;
    std::wstring msg;
    for (DWORD i = 0; i < 4; i++) {
        if (i) msg += L';';
        // disconnected slots are slow to query on some drivers: only re-check about once a second
        if (!g_padPresent[i] && (g_padTick % 60) != 0) { msg += L'-'; continue; }
        XINPUT_STATE st = {};
        if (g_XGet(i, &st) != ERROR_SUCCESS) { g_padPresent[i] = false; msg += L'-'; continue; }
        g_padPresent[i] = true;
        const XINPUT_GAMEPAD& g = st.Gamepad;
        auto nz = [](double v) { return v < -1 ? -1.0 : (v > 1 ? 1.0 : v); };
        int mask = 0;
        struct { WORD x; int b; } mp[] = {
            {XINPUT_GAMEPAD_A,0},{XINPUT_GAMEPAD_B,1},{XINPUT_GAMEPAD_X,2},{XINPUT_GAMEPAD_Y,3},
            {XINPUT_GAMEPAD_LEFT_SHOULDER,4},{XINPUT_GAMEPAD_RIGHT_SHOULDER,5},
            {XINPUT_GAMEPAD_BACK,8},{XINPUT_GAMEPAD_START,9},
            {XINPUT_GAMEPAD_LEFT_THUMB,10},{XINPUT_GAMEPAD_RIGHT_THUMB,11},
            {XINPUT_GAMEPAD_DPAD_UP,12},{XINPUT_GAMEPAD_DPAD_DOWN,13},
            {XINPUT_GAMEPAD_DPAD_LEFT,14},{XINPUT_GAMEPAD_DPAD_RIGHT,15} };
        for (auto& m : mp) if (g.wButtons & m.x) mask |= (1 << m.b);
        wchar_t buf[160];
        swprintf_s(buf, L"%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d",
            nz(g.sThumbLX / 32768.0), nz(-g.sThumbLY / 32768.0),
            nz(g.sThumbRX / 32768.0), nz(-g.sThumbRY / 32768.0),
            g.bLeftTrigger / 255.0, g.bRightTrigger / 255.0, mask);
        msg += buf;
    }
    if (msg != g_lastPadMsg) {            // only send when something changed
        g_lastPadMsg = msg;
        g_view->PostWebMessageAsString(msg.c_str());
    }
}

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
                    HMODULE xi = LoadLibraryW(L"xinput1_4.dll");
                    if (!xi) xi = LoadLibraryW(L"xinput1_3.dll");
                    if (!xi) xi = LoadLibraryW(L"xinput9_1_0.dll");
                    if (xi) g_XGet = (PFN_XInputGetState)GetProcAddress(xi, "XInputGetState");
                    g_view->AddScriptToExecuteOnDocumentCreated(kPadShim,
                        Callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
                        [](HRESULT, LPCWSTR) -> HRESULT {
                            g_view->Navigate(L"https://particlefighters.local/index.svg");
                            SetTimer(g_hwnd, 1, 8, nullptr);
                            return S_OK;
                        }).Get());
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
    case WM_TIMER: if (w == 1) PollPads(); return 0;
    case WM_SIZE: Resize(); return 0;
    case WM_ACTIVATE: if (LOWORD(w) != WA_INACTIVE && g_ctrl) g_ctrl->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC); return 0;
    case WM_SETFOCUS: if (g_ctrl) g_ctrl->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProc(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int show) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = WndProc; wc.hInstance = hi; wc.lpszClassName = L"PFWrap";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(3, 6, 10));
    // "ZIZ" icon is embedded as resource #1 (see app.rc / icon.ico built in the workflow)
    wc.hIcon = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
    wc.hIconSm = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    if (!wc.hIcon) wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);
    g_hwnd = CreateWindowExW(0, L"PFWrap", L"PARTICLE FIGHTERS", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1280, 800, nullptr, nullptr, hi, nullptr);
    ShowWindow(g_hwnd, show); UpdateWindow(g_hwnd);
    InitWebView();
    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0)) { TranslateMessage(&msg); DispatchMessage(&msg); }
    return (int)msg.wParam;
}
