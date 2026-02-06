// Blend GUI - Dear ImGui + DirectX 11
// Modern immediate-mode GUI for frame blending tool.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <d3d11.h>

#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx11.h>

#include <string>
#include <vector>
#include <mutex>
#include <atomic>
#include <algorithm>
#include <cstdio>
#include <cmath>
#include <unordered_map>

#include "blend_core.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dwmapi.lib")

// ============================================================
//  Forward declarations
// ============================================================
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ============================================================
//  DX11 globals
// ============================================================
static ID3D11Device*            g_pd3dDevice         = nullptr;
static ID3D11DeviceContext*     g_pd3dDeviceContext   = nullptr;
static IDXGISwapChain*          g_pSwapChain         = nullptr;
static ID3D11RenderTargetView*  g_mainRenderTargetView = nullptr;
static UINT g_ResizeWidth = 0, g_ResizeHeight = 0;

// ============================================================
//  DX11 helpers
// ============================================================
static void CreateRenderTarget() {
    ID3D11Texture2D* pBuf = nullptr;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBuf));
    g_pd3dDevice->CreateRenderTargetView(pBuf, nullptr, &g_mainRenderTargetView);
    pBuf->Release();
}
static void CleanupRenderTarget() {
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
}
static bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate = {60, 1};
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL fl;
    const D3D_FEATURE_LEVEL levels[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        levels, 2, D3D11_SDK_VERSION,
        &sd, &g_pSwapChain, &g_pd3dDevice, &fl, &g_pd3dDeviceContext);
    if (hr == DXGI_ERROR_UNSUPPORTED)
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
            levels, 2, D3D11_SDK_VERSION,
            &sd, &g_pSwapChain, &g_pd3dDevice, &fl, &g_pd3dDeviceContext);
    if (FAILED(hr)) return false;
    CreateRenderTarget();
    return true;
}
static void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain)         { g_pSwapChain->Release();         g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext)  { g_pd3dDeviceContext->Release();  g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice)         { g_pd3dDevice->Release();         g_pd3dDevice = nullptr; }
}

// ============================================================
//  DWM dark title bar
// ============================================================
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
static void set_dark_title_bar(HWND hwnd, bool dark) {
    BOOL v = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &v, sizeof(v));
    DwmSetWindowAttribute(hwnd, 19, &v, sizeof(v)); // fallback
}
static bool is_system_dark_mode() {
    HKEY hk;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0, KEY_READ, &hk) == ERROR_SUCCESS) {
        DWORD val = 0, sz = sizeof(val);
        if (RegQueryValueExW(hk, L"AppsUseLightTheme", nullptr, nullptr,
                             (LPBYTE)&val, &sz) == ERROR_SUCCESS) {
            RegCloseKey(hk);
            return val == 0;
        }
        RegCloseKey(hk);
    }
    return false;
}

// ============================================================
//  String / file helpers
// ============================================================
static std::string to_utf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    s.pop_back();
    return s;
}
static std::wstring to_wide(const std::string& u) {
    if (u.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, u.c_str(), -1, nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, u.c_str(), -1, &w[0], n);
    w.pop_back();
    return w;
}
static bool is_video_ext(const std::wstring& path) {
    size_t dot = path.rfind(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = path.substr(dot);
    for (auto& c : ext) c = towlower(c);
    return ext==L".mp4"||ext==L".mkv"||ext==L".avi"||ext==L".mov"
        ||ext==L".wmv"||ext==L".flv"||ext==L".webm"||ext==L".ts";
}
static std::string filename_from_path(const std::string& p) {
    size_t a = p.rfind('\\'), b = p.rfind('/');
    size_t s = std::string::npos;
    if (a != std::string::npos && b != std::string::npos) s = (std::max)(a, b);
    else if (a != std::string::npos) s = a;
    else s = b;
    return (s != std::string::npos) ? p.substr(s + 1) : p;
}
static std::string folder_from_path(const std::string& p) {
    size_t a = p.rfind('\\'), b = p.rfind('/');
    size_t s = std::string::npos;
    if (a != std::string::npos && b != std::string::npos) s = (std::max)(a, b);
    else if (a != std::string::npos) s = a;
    else s = b;
    return (s != std::string::npos) ? p.substr(0, s) : "";
}
static std::string make_output_path(const std::string& input) {
    size_t dot = input.rfind('.');
    if (dot == std::string::npos) dot = input.size();
    return input.substr(0, dot) + "_blend.mp4";
}

// ============================================================
//  Combo data
// ============================================================
static const char* fps_labels[]        = {"24", "30", "48", "60"};
static const int   fps_values[]        = {24, 30, 48, 60};
static const char* encoder_labels[]    = {"Auto", "H.264", "x264", "NVENC"};
static const char* encoder_ids[]       = {"auto", "h264", "x264", "nvenc"};
static const char* resolution_labels[] = {"Original","2160p (4K)","1440p (2K)","1080p","720p","480p"};
static const int   resolution_heights[]= {0, 2160, 1440, 1080, 720, 480};
static const char* audio_labels[]      = {"Copy (lossless)", "None (mute)"};
static const char* audio_ids[]         = {"copy", "none"};

// ============================================================
//  App state
// ============================================================
struct FileEntry {
    std::wstring wpath;
    std::string  u8path;
    std::string  display;
};

struct Preset {
    char name[64];
    int target_fps;     // direct FPS value (was fps_index)
    int encoder_index, crf, resolution_index, audio_index;
    int rc_mode;        // 0 = CRF, 1 = Bitrate
    int bitrate_kbps;   // target bitrate in kbps
};

struct AppState {
    HWND hwnd = nullptr;

    // Files
    std::vector<FileEntry> files;
    int  selected_file = -1;
    std::string video_info;

    // Settings
    int  target_fps       = 30;  // direct FPS value (slider range 1-240)
    int  encoder_index    = 0;   // Auto
    int  rc_mode          = 0;   // 0 = CRF, 1 = Bitrate
    int  crf              = 14;
    int  bitrate_kbps     = 10000; // target bitrate in kbps (slider 500-80000)
    int  resolution_index = 0;   // Original
    int  audio_index      = 0;   // Copy
    bool test_mode        = false;

    // Probed video info (for size estimation)
    double probe_duration = 0;
    double probe_fps      = 0;
    int    probe_width    = 0;
    int    probe_height   = 0;
    int64_t probe_bitrate = 0;   // bits per second
    bool   has_probe      = false;

    // After processing
    bool after_open     = false;
    bool after_play     = false;
    bool after_shutdown = false;

    // Presets
    std::vector<Preset> presets;
    int  preset_index = 0;          // 0 = (None)
    char preset_name[64] = {};

    // Theme
    bool dark_mode = true;

    // Processing (thread-safe)
    std::atomic<bool> running{false};
    std::atomic<int>  progress{0};
    std::atomic<bool> blend_done{false};
    HANDLE hThread = nullptr;

    // Results (protected by result_mtx)
    std::mutex  result_mtx;
    int         done_total = 0;
    int         done_ok    = 0;
    std::string last_output;
    std::string last_folder;
    std::string done_status;

    // Log (protected by log_mtx)
    std::mutex              log_mtx;
    std::vector<std::string> pending_logs;
    std::vector<std::string> log_lines;
    bool show_log        = false;
    bool log_auto_scroll = true;

    // UI helpers
    std::string status     = "Ready.";
    int  batch_file  = 0;
    int  batch_total = 0;
    bool show_help   = false;

    // Animation
    bool no_animations = false;
};

static AppState* g_app = nullptr;

// ============================================================
//  Power-saving globals
// ============================================================
static bool  g_app_focused     = true;
static DWORD g_last_input_tick = 0;     // last user interaction (GetTickCount)

// ============================================================
//  Preset I/O
// ============================================================
static std::wstring get_presets_path() {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    size_t sl = p.rfind(L'\\');
    if (sl != std::wstring::npos) p = p.substr(0, sl);
    return p + L"\\presets.ini";
}
static void load_presets(AppState& app) {
    app.presets.clear();
    FILE* f = _wfopen(get_presets_path().c_str(), L"r, ccs=UTF-8");
    if (!f) return;
    wchar_t line[512];
    Preset cur = {};
    bool in_p = false;
    while (fgetws(line, 512, f)) {
        size_t len = wcslen(line);
        while (len > 0 && (line[len-1]==L'\n' || line[len-1]==L'\r')) line[--len] = 0;
        if (len == 0) continue;
        if (line[0]==L'[' && line[len-1]==L']') {
            if (in_p) app.presets.push_back(cur);
            cur = {};
            std::string name = to_utf8(std::wstring(line+1, len-2));
            strncpy_s(cur.name, name.c_str(), sizeof(cur.name)-1);
            cur.target_fps = 30;
            cur.crf = 14;
            in_p = true;
        } else if (in_p) {
            if      (wcsncmp(line, L"fps=",4)==0)        cur.target_fps       = _wtoi(line+4);
            else if (wcsncmp(line, L"encoder=",8)==0)    cur.encoder_index    = _wtoi(line+8);
            else if (wcsncmp(line, L"crf=",4)==0)        cur.crf              = _wtoi(line+4);
            else if (wcsncmp(line, L"rc_mode=",8)==0)    cur.rc_mode          = _wtoi(line+8);
            else if (wcsncmp(line, L"bitrate=",8)==0)    cur.bitrate_kbps     = _wtoi(line+8);
            else if (wcsncmp(line, L"resolution=",11)==0) cur.resolution_index = _wtoi(line+11);
            else if (wcsncmp(line, L"audio=",6)==0)      cur.audio_index      = _wtoi(line+6);
        }
    }
    if (in_p) app.presets.push_back(cur);
    fclose(f);
}
static void save_presets(AppState& app) {
    FILE* f = _wfopen(get_presets_path().c_str(), L"w, ccs=UTF-8");
    if (!f) return;
    for (auto& p : app.presets) {
        std::wstring wn = to_wide(std::string(p.name));
        fwprintf(f, L"[%s]\n", wn.c_str());
        fwprintf(f, L"fps=%d\nencoder=%d\ncrf=%d\nrc_mode=%d\nbitrate=%d\nresolution=%d\naudio=%d\n\n",
                 p.target_fps, p.encoder_index, p.crf, p.rc_mode, p.bitrate_kbps,
                 p.resolution_index, p.audio_index);
    }
    fclose(f);
}

// ============================================================
//  File management
// ============================================================
static void add_file(AppState& app, const std::wstring& wp) {
    for (auto& f : app.files) if (f.wpath == wp) return;
    FileEntry e;
    e.wpath   = wp;
    e.u8path  = to_utf8(wp);
    e.display = filename_from_path(e.u8path);
    app.files.push_back(std::move(e));
}
static void scan_folder(AppState& app, const std::wstring& folder) {
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW((folder + L"\\*").c_str(), &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring full = folder + L"\\" + fd.cFileName;
        if (is_video_ext(full)) add_file(app, full);
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}
static void probe_file(AppState& app, int idx) {
    if (idx < 0 || idx >= (int)app.files.size()) {
        app.video_info.clear();
        app.has_probe = false;
        return;
    }
    BlendVideoInfo info = {};
    if (blend_probe(app.files[idx].u8path.c_str(), &info) == 0) {
        char buf[256];
        snprintf(buf, sizeof(buf), "%dx%d | %.1f fps | %.1fs | %d kbps | %s",
                 info.width, info.height, info.fps, info.duration_secs,
                 (int)(info.bitrate/1000), info.has_audio ? "Audio" : "No Audio");
        app.video_info = buf;
        // Store for size estimation
        app.probe_duration = info.duration_secs;
        app.probe_fps      = info.fps;
        app.probe_width    = info.width;
        app.probe_height   = info.height;
        app.probe_bitrate  = info.bitrate;
        app.has_probe      = true;
    } else {
        app.video_info = "(could not read)";
        app.has_probe  = false;
    }
}
static void add_files_dialog(AppState& app) {
    const int BZ = 32768;
    wchar_t* buf = new wchar_t[BZ]();
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = app.hwnd;
    ofn.lpstrFilter = L"Video\0*.mp4;*.mkv;*.avi;*.mov;*.wmv;*.flv;*.webm;*.ts\0All\0*.*\0";
    ofn.lpstrFile   = buf;
    ofn.nMaxFile    = BZ;
    ofn.Flags       = OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_ALLOWMULTISELECT|OFN_EXPLORER;
    if (GetOpenFileNameW(&ofn)) {
        wchar_t* p = buf;
        std::wstring dir = p; p += dir.size()+1;
        if (*p == L'\0') add_file(app, dir);
        else while (*p) { add_file(app, dir+L"\\"+p); p += wcslen(p)+1; }
    }
    delete[] buf;
    if (!app.files.empty() && app.selected_file < 0) {
        app.selected_file = 0;
        probe_file(app, 0);
    }
}
static void add_folder_dialog(AppState& app) {
    BROWSEINFOW bi = {};
    bi.hwndOwner = app.hwnd;
    bi.lpszTitle = L"Select folder";
    bi.ulFlags   = BIF_RETURNONLYFSDIRS|BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (pidl) {
        wchar_t p[MAX_PATH] = {};
        if (SHGetPathFromIDListW(pidl, p)) scan_folder(app, p);
        CoTaskMemFree(pidl);
    }
    if (!app.files.empty() && app.selected_file < 0) {
        app.selected_file = 0;
        probe_file(app, 0);
    }
}

// ============================================================
//  Blend thread
// ============================================================
struct BlendJob {
    std::vector<std::string> files;
    int fps;
    std::string encoder;
    int rc_mode;        // 0 = CRF, 1 = Bitrate
    int crf;
    int bitrate_kbps;
    int out_height;
    std::string audio_mode;
    int max_seconds;
    AppState* app;
};
struct BatchCtx { AppState* app; int file_index; int total_files; };

static void blend_progress_cb(int percent, void* ud) {
    BatchCtx* c = (BatchCtx*)ud;
    if (!c) return;
    int overall = (c->file_index * 100 + percent) / c->total_files;
    c->app->progress.store(overall);
    c->app->batch_file = c->file_index;
}
static void blend_log_cb(const char* msg, void* ud) {
    AppState* app = (AppState*)ud;
    if (!app || !msg) return;
    std::lock_guard<std::mutex> lk(app->log_mtx);
    app->pending_logs.push_back(msg);
}

static DWORD WINAPI blend_thread_fn(LPVOID param) {
    BlendJob* job = (BlendJob*)param;
    AppState* app = job->app;

    BlendVideoSettings vs = {};
    vs.profile = "high"; vs.preset = "slow";
    if (job->rc_mode == 0) {
        vs.rc_mode = "crf"; vs.crf = job->crf;
    } else {
        vs.rc_mode = "bitrate";
        vs.avg_bitrate = job->bitrate_kbps * 1000;  // kbps -> bps
        vs.max_bitrate = job->bitrate_kbps * 1500;   // 1.5x headroom
    }

    int total = (int)job->files.size(), ok = 0;
    {
        std::lock_guard<std::mutex> lk(app->log_mtx);
        app->pending_logs.push_back("=== Batch: " + std::to_string(total) + " file(s) ===");
    }
    std::string last_out, last_dir;
    DWORD t0_all = GetTickCount();

    for (int i = 0; i < total; i++) {
        std::string outp  = make_output_path(job->files[i]);
        std::string fname = filename_from_path(job->files[i]);
        {
            std::lock_guard<std::mutex> lk(app->log_mtx);
            app->pending_logs.push_back("[" + std::to_string(i+1) + "/" + std::to_string(total) + "] " + fname);
        }
        BatchCtx ctx = {app, i, total};
        blend_progress_cb(0, &ctx);

        DWORD t0 = GetTickCount();
        int ret = blend_run(
            job->files[i].c_str(), outp.c_str(),
            job->fps, job->encoder.c_str(),
            0, job->out_height, &vs,
            blend_progress_cb, &ctx,
            blend_log_cb, app,
            job->max_seconds, job->audio_mode.c_str());
        double secs = (GetTickCount() - t0) / 1000.0;

        std::lock_guard<std::mutex> lk(app->log_mtx);
        if (ret == 0) {
            char b[64]; snprintf(b, sizeof(b), "  OK (%.1fs)", secs);
            app->pending_logs.push_back(b);
            ok++; last_out = outp; last_dir = folder_from_path(outp);
        } else {
            app->pending_logs.push_back(std::string("  FAILED: ") + blend_get_last_error());
        }
    }

    double tsec = (GetTickCount() - t0_all) / 1000.0;
    {
        std::lock_guard<std::mutex> lk(app->log_mtx);
        char b[128]; snprintf(b, sizeof(b), "=== Done: %d/%d OK (%.1fs) ===", ok, total, tsec);
        app->pending_logs.push_back(b);
    }
    {
        std::lock_guard<std::mutex> lk(app->result_mtx);
        app->done_total  = total;
        app->done_ok     = ok;
        app->last_output = last_out;
        app->last_folder = last_dir;
        char b[128]; snprintf(b, sizeof(b), "Done: %d/%d OK (%.1fs)", ok, total, tsec);
        app->done_status = b;
    }
    app->progress.store(100);
    app->blend_done.store(true);
    delete job;
    return 0;
}

static void start_blend(AppState& app) {
    if (app.running.load() || app.files.empty()) return;
    BlendJob* job = new BlendJob();
    for (auto& f : app.files) job->files.push_back(f.u8path);
    job->fps          = app.target_fps;
    job->encoder      = encoder_ids[app.encoder_index];
    job->rc_mode      = app.rc_mode;
    job->crf          = app.crf;
    job->bitrate_kbps = app.bitrate_kbps;
    job->out_height   = resolution_heights[app.resolution_index];
    job->audio_mode  = audio_ids[app.audio_index];
    job->max_seconds = app.test_mode ? 5 : 0;
    job->app         = &app;

    app.running.store(true);
    app.blend_done.store(false);
    app.progress.store(0);
    app.batch_total = (int)app.files.size();
    app.batch_file  = 0;
    app.status = "Processing...";
    app.hThread = CreateThread(nullptr, 0, blend_thread_fn, job, 0, nullptr);
}

// ============================================================
//  Output size estimation
// ============================================================
struct SizeEstimate {
    double bytes;       // estimated output in bytes
    double orig_bytes;  // original file in bytes (approx)
    double ratio;       // output / original
    double video_kbps;  // estimated video bitrate
    bool   valid;
};

static SizeEstimate estimate_output(const AppState& app) {
    SizeEstimate e = {};
    if (!app.has_probe || app.probe_duration <= 0 || app.probe_bitrate <= 0)
        return e;

    double in_bps  = (double)app.probe_bitrate;  // input total bitrate (bps)
    double dur     = app.probe_duration;
    int    tfps    = app.target_fps > 0 ? app.target_fps : 30;
    int    out_h   = resolution_heights[app.resolution_index];
    double orig_bytes = in_bps * dur / 8.0;

    double est_video_bps;
    if (app.rc_mode == 1) {
        // --- Bitrate mode: straightforward ---
        est_video_bps = (double)app.bitrate_kbps * 1000.0;
    } else {
        // --- CRF mode: estimate from input ---
        int crf = app.crf;
        // Assume input was encoded at roughly CRF 18 equivalent quality.
        // Each +6 CRF ≈ halves the bitrate.
        double crf_factor = pow(2.0, (18.0 - (double)crf) / 6.0);

        // FPS factor
        double fps_factor = 1.0;
        if (app.probe_fps > 0)
            fps_factor = (double)tfps / app.probe_fps;
        if (fps_factor > 2.0) fps_factor = 2.0;
        if (fps_factor < 0.05) fps_factor = 0.05;

        // Resolution factor
        double res_factor = 1.0;
        if (out_h > 0 && app.probe_height > 0 && out_h != app.probe_height) {
            double in_pixels  = (double)app.probe_width * app.probe_height;
            double out_w = (double)out_h * app.probe_width / app.probe_height;
            double out_pixels = out_w * out_h;
            res_factor = out_pixels / in_pixels;
        }

        est_video_bps = in_bps * crf_factor * res_factor * fps_factor;
    }

    double est_bytes = est_video_bps * dur / 8.0;

    e.bytes      = est_bytes;
    e.orig_bytes = orig_bytes;
    e.ratio      = (orig_bytes > 0) ? est_bytes / orig_bytes : 1.0;
    e.video_kbps = est_video_bps / 1000.0;
    e.valid      = true;
    return e;
}

static void format_size(double bytes, char* buf, int buf_sz) {
    if (bytes >= 1024.0*1024*1024)
        snprintf(buf, buf_sz, "%.1f GB", bytes / (1024.0*1024*1024));
    else if (bytes >= 1024.0*1024)
        snprintf(buf, buf_sz, "%.1f MB", bytes / (1024.0*1024));
    else
        snprintf(buf, buf_sz, "%.0f KB", bytes / 1024.0);
}

// ============================================================
//  Animation system
// ============================================================
static std::unordered_map<ImGuiID, float> g_hover_anim;  // per-button hover fade
static float g_smooth_progress = 0.0f;                   // eased progress bar
static float g_anim_dt    = 0.016f;                       // frame delta (updated each frame)
static bool  g_anim_off   = false;                        // skip all animation

static ImVec4 lerp4(const ImVec4& a, const ImVec4& b, float t) {
    return {a.x+(b.x-a.x)*t, a.y+(b.y-a.y)*t, a.z+(b.z-a.z)*t, a.w+(b.w-a.w)*t};
}

// Exponential ease: current moves toward target at the given rate.
static float ease_exp(float cur, float target, float rate) {
    if (g_anim_off) return target;
    float v = cur + (target - cur) * (1.0f - expf(-rate * g_anim_dt));
    if (fabsf(v - target) < 0.002f) v = target;   // snap when close
    return v;
}

// Animated button with smooth hover fade (uses current ImGui style colors).
static bool AnimButton(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    ImGuiID id = ImGui::GetID(label);
    float& t = g_hover_anim[id];
    const ImGuiStyle& st = ImGui::GetStyle();
    ImVec4 col = lerp4(st.Colors[ImGuiCol_Button],
                        st.Colors[ImGuiCol_ButtonHovered], t);
    ImGui::PushStyleColor(ImGuiCol_Button, col);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, col);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                          st.Colors[ImGuiCol_ButtonActive]);
    bool clicked = ImGui::Button(label, size);
    float goal = ImGui::IsItemHovered() ? 1.0f : 0.0f;
    t = ease_exp(t, goal, 12.0f);
    ImGui::PopStyleColor(3);
    return clicked;
}

// Animated accent-coloured button (custom colours + white text).
static bool AnimAccentButton(const char* label, const ImVec2& size,
                              const ImVec4& base, const ImVec4& hover,
                              const ImVec4& active, const ImVec4& text) {
    ImGuiID id = ImGui::GetID(label);
    float& t = g_hover_anim[id];
    ImVec4 col = lerp4(base, hover, t);
    ImGui::PushStyleColor(ImGuiCol_Button, col);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, col);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, active);
    ImGui::PushStyleColor(ImGuiCol_Text, text);
    bool clicked = ImGui::Button(label, size);
    float goal = ImGui::IsItemHovered() ? 1.0f : 0.0f;
    t = ease_exp(t, goal, 12.0f);
    ImGui::PopStyleColor(4);
    return clicked;
}

// Smooth progress bar value (ease-out toward actual progress).
static float smooth_progress(float target) {
    if (g_anim_off) { g_smooth_progress = target; return target; }
    // Snap to 0 when reset (new batch start)
    if (target < 0.01f && g_smooth_progress > 0.5f) {
        g_smooth_progress = 0.0f;
        return 0.0f;
    }
    g_smooth_progress = ease_exp(g_smooth_progress, target, 8.0f);
    return g_smooth_progress;
}

// ============================================================
//  ImGui style
// ============================================================
static void setup_style(bool dark) {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowPadding    = ImVec2(14, 14);
    s.FramePadding     = ImVec2(8, 5);
    s.CellPadding      = ImVec2(6, 3);
    s.ItemSpacing      = ImVec2(8, 6);
    s.ItemInnerSpacing = ImVec2(6, 4);
    s.ScrollbarSize    = 14.0f;
    s.GrabMinSize      = 12.0f;
    s.WindowBorderSize = 0.0f;
    s.ChildBorderSize  = 1.0f;
    s.PopupBorderSize  = 1.0f;
    s.FrameBorderSize  = 1.0f;
    s.WindowRounding   = 0.0f;
    s.ChildRounding    = 6.0f;
    s.FrameRounding    = 4.0f;
    s.PopupRounding    = 6.0f;
    s.ScrollbarRounding= 6.0f;
    s.GrabRounding     = 3.0f;
    s.TabRounding      = 4.0f;

    ImVec4* c = s.Colors;
    if (dark) {
        c[ImGuiCol_WindowBg]             = {0.11f, 0.11f, 0.11f, 1.0f};
        c[ImGuiCol_ChildBg]              = {0.13f, 0.13f, 0.13f, 1.0f};
        c[ImGuiCol_PopupBg]              = {0.15f, 0.15f, 0.15f, 1.0f};
        c[ImGuiCol_Border]               = {0.25f, 0.25f, 0.25f, 1.0f};
        c[ImGuiCol_FrameBg]              = {0.19f, 0.19f, 0.19f, 1.0f};
        c[ImGuiCol_FrameBgHovered]       = {0.24f, 0.24f, 0.24f, 1.0f};
        c[ImGuiCol_FrameBgActive]        = {0.28f, 0.28f, 0.28f, 1.0f};
        c[ImGuiCol_TitleBg]              = {0.10f, 0.10f, 0.10f, 1.0f};
        c[ImGuiCol_TitleBgActive]        = {0.14f, 0.14f, 0.14f, 1.0f};
        c[ImGuiCol_ScrollbarBg]          = {0.12f, 0.12f, 0.12f, 1.0f};
        c[ImGuiCol_ScrollbarGrab]        = {0.32f, 0.32f, 0.32f, 1.0f};
        c[ImGuiCol_ScrollbarGrabHovered] = {0.42f, 0.42f, 0.42f, 1.0f};
        c[ImGuiCol_ScrollbarGrabActive]  = {0.52f, 0.52f, 0.52f, 1.0f};
        c[ImGuiCol_CheckMark]            = {0.30f, 0.76f, 1.00f, 1.0f};
        c[ImGuiCol_SliderGrab]           = {0.30f, 0.76f, 1.00f, 1.0f};
        c[ImGuiCol_SliderGrabActive]     = {0.40f, 0.82f, 1.00f, 1.0f};
        c[ImGuiCol_Button]               = {0.22f, 0.22f, 0.22f, 1.0f};
        c[ImGuiCol_ButtonHovered]        = {0.28f, 0.28f, 0.28f, 1.0f};
        c[ImGuiCol_ButtonActive]         = {0.18f, 0.18f, 0.18f, 1.0f};
        c[ImGuiCol_Header]               = {0.20f, 0.20f, 0.20f, 1.0f};
        c[ImGuiCol_HeaderHovered]        = {0.26f, 0.26f, 0.26f, 1.0f};
        c[ImGuiCol_HeaderActive]         = {0.30f, 0.30f, 0.30f, 1.0f};
        c[ImGuiCol_Separator]            = {0.24f, 0.24f, 0.24f, 1.0f};
        c[ImGuiCol_Tab]                  = {0.16f, 0.16f, 0.16f, 1.0f};
        c[ImGuiCol_TabHovered]           = {0.30f, 0.76f, 1.00f, 0.6f};
        c[ImGuiCol_PlotHistogram]        = {0.30f, 0.76f, 1.00f, 1.0f};
        c[ImGuiCol_Text]                 = {0.95f, 0.95f, 0.95f, 1.0f};
        c[ImGuiCol_TextDisabled]         = {0.45f, 0.45f, 0.45f, 1.0f};
    } else {
        ImGui::StyleColorsLight();
        c = ImGui::GetStyle().Colors;   // re-fetch after StyleColorsLight
        c[ImGuiCol_WindowBg]      = {0.96f, 0.96f, 0.96f, 1.0f};
        c[ImGuiCol_ChildBg]       = {1.00f, 1.00f, 1.00f, 1.0f};
        c[ImGuiCol_CheckMark]     = {0.00f, 0.47f, 0.83f, 1.0f};
        c[ImGuiCol_SliderGrab]    = {0.00f, 0.47f, 0.83f, 1.0f};
        c[ImGuiCol_PlotHistogram] = {0.00f, 0.47f, 0.83f, 1.0f};
        c[ImGuiCol_Button]        = {0.90f, 0.90f, 0.90f, 1.0f};
        c[ImGuiCol_ButtonHovered] = {0.85f, 0.85f, 0.85f, 1.0f};
        c[ImGuiCol_ButtonActive]  = {0.80f, 0.80f, 0.80f, 1.0f};
    }
}

// ============================================================
//  UI rendering  (called every frame)
// ============================================================
static void render_ui(AppState& app) {
    // --- Per-frame animation state ---
    g_anim_dt  = ImGui::GetIO().DeltaTime;
    g_anim_off = app.no_animations;

    // --- Drain pending log lines ---
    {
        std::lock_guard<std::mutex> lk(app.log_mtx);
        for (auto& l : app.pending_logs) app.log_lines.push_back(std::move(l));
        app.pending_logs.clear();
    }

    // --- Check blend completion ---
    if (app.blend_done.exchange(false)) {
        app.running.store(false);
        {
            std::lock_guard<std::mutex> lk(app.result_mtx);
            app.status = app.done_status;
        }
        if (app.after_open) {
            std::lock_guard<std::mutex> lk(app.result_mtx);
            if (!app.last_folder.empty())
                ShellExecuteW(nullptr, L"open", to_wide(app.last_folder).c_str(),
                              nullptr, nullptr, SW_SHOW);
        }
        if (app.after_play) {
            std::lock_guard<std::mutex> lk(app.result_mtx);
            if (!app.last_output.empty())
                ShellExecuteW(nullptr, L"open", to_wide(app.last_output).c_str(),
                              nullptr, nullptr, SW_SHOW);
        }
        if (app.after_shutdown) {
            if (MessageBoxW(app.hwnd,
                    L"Shutdown in 60s.\nCancel: shutdown /a",
                    L"Blend", MB_OKCANCEL|MB_ICONWARNING) == IDOK)
                system("shutdown /s /t 60 /c \"Blend: done.\"");
        }
    }

    // --- Update status while running ---
    if (app.running.load()) {
        int prog = app.progress.load();
        char buf[128];
        snprintf(buf, sizeof(buf), "Processing %d/%d  (%d%%)",
                 app.batch_file + 1, app.batch_total, prog);
        app.status = buf;
    }

    // =============== MAIN WINDOW ===============
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##Main", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove     | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoBringToFrontOnFocus);

    // ---- Top bar ----
    if (AnimButton(" ? ", ImVec2(30, 28))) app.show_help = true;
    ImGui::SameLine();
    if (AnimButton("Log", ImVec2(56, 28))) app.show_log = !app.show_log;
    ImGui::SameLine(ImGui::GetWindowWidth() - 310);
    ImGui::Checkbox("No Anim", &app.no_animations);
    ImGui::SameLine(ImGui::GetWindowWidth() - 130);
    if (ImGui::Checkbox("Dark Mode", &app.dark_mode)) {
        setup_style(app.dark_mode);
        set_dark_title_bar(app.hwnd, app.dark_mode);
    }
    ImGui::Separator();
    ImGui::Spacing();

    // ---- FILES ----
    ImGui::TextUnformatted("Files  (drag & drop)");
    const float list_h = 115.0f;
    ImGui::BeginChild("##filelist", ImVec2(-1, list_h), ImGuiChildFlags_Border);
    if (app.files.empty()) {
        ImVec2 avail = ImGui::GetContentRegionAvail();
        ImVec2 ts    = ImGui::CalcTextSize("Drop files here");
        ImGui::SetCursorPos({(avail.x - ts.x) * 0.5f, (avail.y - ts.y) * 0.5f});
        ImGui::TextDisabled("Drop files here");
    } else {
        for (int i = 0; i < (int)app.files.size(); i++) {
            bool sel = (app.selected_file == i);
            if (ImGui::Selectable(app.files[i].display.c_str(), sel)) {
                app.selected_file = i;
                probe_file(app, i);
            }
        }
    }
    ImGui::EndChild();

    if (!app.video_info.empty())
        ImGui::TextColored({0.55f, 0.55f, 0.55f, 1.0f}, "%s", app.video_info.c_str());

    {
        bool dis = app.running.load();
        if (dis) ImGui::BeginDisabled();
        if (AnimButton("Add Files",  ImVec2(110, 28))) add_files_dialog(app);
        ImGui::SameLine();
        if (AnimButton("Add Folder", ImVec2(110, 28))) add_folder_dialog(app);
        ImGui::SameLine();
        if (AnimButton("Clear",      ImVec2(80, 28))) {
            app.files.clear();
            app.selected_file = -1;
            app.video_info.clear();
        }
        if (dis) ImGui::EndDisabled();
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // ---- SETTINGS ----
    ImGui::TextUnformatted("Settings");
    ImGui::Spacing();

    const float col2 = 248.0f;

    // Preset row
    ImGui::TextUnformatted("Preset:"); ImGui::SameLine(80);
    ImGui::SetNextItemWidth(160);
    const char* p_preview = (app.preset_index > 0 && app.preset_index <= (int)app.presets.size())
                            ? app.presets[app.preset_index - 1].name : "(None)";
    if (ImGui::BeginCombo("##preset", p_preview)) {
        if (ImGui::Selectable("(None)", app.preset_index == 0)) app.preset_index = 0;
        for (int i = 0; i < (int)app.presets.size(); i++) {
            if (ImGui::Selectable(app.presets[i].name, app.preset_index == i+1)) {
                app.preset_index = i + 1;
                auto& pr = app.presets[i];
                app.target_fps       = pr.target_fps;
                app.encoder_index    = pr.encoder_index;
                app.rc_mode          = pr.rc_mode;
                app.crf              = pr.crf;
                app.bitrate_kbps     = pr.bitrate_kbps > 0 ? pr.bitrate_kbps : 10000;
                app.resolution_index = pr.resolution_index;
                app.audio_index      = pr.audio_index;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (AnimButton("Save##p")) {
        if (app.preset_index > 0 && app.preset_index <= (int)app.presets.size())
            strncpy_s(app.preset_name, app.presets[app.preset_index-1].name, sizeof(app.preset_name)-1);
        else
            strncpy_s(app.preset_name, "My Preset", sizeof(app.preset_name)-1);
        ImGui::OpenPopup("Save Preset");
    }
    ImGui::SameLine();
    if (AnimButton("Del##p")) {
        if (app.preset_index > 0 && app.preset_index <= (int)app.presets.size()) {
            app.presets.erase(app.presets.begin() + (app.preset_index - 1));
            app.preset_index = 0;
            save_presets(app);
        }
    }

    // ---- Save Preset popup ----
    if (ImGui::BeginPopupModal("Save Preset", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Preset Name:");
        ImGui::SetNextItemWidth(220);
        ImGui::InputText("##pname", app.preset_name, sizeof(app.preset_name));
        ImGui::Spacing();
        if (AnimButton("Save", ImVec2(80, 0))) {
            if (strlen(app.preset_name) > 0) {
                Preset np = {};
                strncpy_s(np.name, app.preset_name, sizeof(np.name)-1);
                np.target_fps       = app.target_fps;
                np.encoder_index    = app.encoder_index;
                np.rc_mode          = app.rc_mode;
                np.crf              = app.crf;
                np.bitrate_kbps     = app.bitrate_kbps;
                np.resolution_index = app.resolution_index;
                np.audio_index      = app.audio_index;
                bool found = false;
                for (auto& e : app.presets)
                    if (strcmp(e.name, np.name)==0) { e = np; found = true; break; }
                if (!found) app.presets.push_back(np);
                save_presets(app);
                for (int i = 0; i < (int)app.presets.size(); i++)
                    if (strcmp(app.presets[i].name, np.name)==0) { app.preset_index = i+1; break; }
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (AnimButton("Cancel", ImVec2(80, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ---- FPS slider ----
    ImGui::TextUnformatted("FPS:"); ImGui::SameLine(80);
    ImGui::SetNextItemWidth(-1);
    ImGui::SliderInt("##fps_slider", &app.target_fps, 1, 240, "%d fps");
    if (app.target_fps < 1) app.target_fps = 1;

    // ---- Rate Control mode ----
    ImGui::TextUnformatted("Quality:"); ImGui::SameLine(80);
    ImGui::SetNextItemWidth(120);
    const char* rc_labels[] = {"CRF (Quality)", "Bitrate"};
    ImGui::Combo("##rc_mode", &app.rc_mode, rc_labels, IM_ARRAYSIZE(rc_labels));

    if (app.rc_mode == 0) {
        // ---- CRF slider ----
        ImGui::TextUnformatted("CRF:"); ImGui::SameLine(80);
        ImGui::SetNextItemWidth(-1);
        ImGui::SliderInt("##crf_slider", &app.crf, 0, 51, "%d");
        if (app.crf < 0) app.crf = 0;
        if (app.crf > 51) app.crf = 51;
        // CRF quality labels
        {
            ImGui::SameLine(80 - 68); ImGui::Dummy(ImVec2(68, 0)); ImGui::SameLine(80);
            const char* q;
            ImVec4 qc;
            if      (app.crf <= 10) { q = "Lossless-level"; qc = {0.3f, 0.9f, 0.4f, 1.0f}; }
            else if (app.crf <= 18) { q = "High quality";   qc = {0.3f, 0.8f, 1.0f, 1.0f}; }
            else if (app.crf <= 28) { q = "Good";           qc = {0.95f,0.85f,0.2f, 1.0f}; }
            else if (app.crf <= 38) { q = "Low";            qc = {1.0f, 0.6f, 0.2f, 1.0f}; }
            else                    { q = "Very low";       qc = {1.0f, 0.3f, 0.3f, 1.0f}; }
            ImGui::TextColored(qc, "%s", q);
        }
    } else {
        // ---- Bitrate slider ----
        ImGui::TextUnformatted("Bitrate:"); ImGui::SameLine(80);
        ImGui::SetNextItemWidth(-1);
        ImGui::SliderInt("##br_slider", &app.bitrate_kbps, 500, 80000, "%d kbps");
        if (app.bitrate_kbps < 500)   app.bitrate_kbps = 500;
        if (app.bitrate_kbps > 80000) app.bitrate_kbps = 80000;
        // Bitrate quality label
        {
            ImGui::SameLine(80 - 68); ImGui::Dummy(ImVec2(68, 0)); ImGui::SameLine(80);
            const char* q;
            ImVec4 qc;
            if      (app.bitrate_kbps >= 30000) { q = "Ultra high"; qc = {0.3f, 0.9f, 0.4f, 1.0f}; }
            else if (app.bitrate_kbps >= 15000) { q = "High";       qc = {0.3f, 0.8f, 1.0f, 1.0f}; }
            else if (app.bitrate_kbps >= 5000)  { q = "Good";       qc = {0.95f,0.85f,0.2f, 1.0f}; }
            else if (app.bitrate_kbps >= 2000)  { q = "Low";        qc = {1.0f, 0.6f, 0.2f, 1.0f}; }
            else                                 { q = "Very low";   qc = {1.0f, 0.3f, 0.3f, 1.0f}; }
            ImGui::TextColored(qc, "%s", q);
        }
    }

    // Encoder + Resolution
    ImGui::TextUnformatted("Encoder:"); ImGui::SameLine(80);
    ImGui::SetNextItemWidth(130);
    ImGui::Combo("##enc", &app.encoder_index, encoder_labels, IM_ARRAYSIZE(encoder_labels));
    ImGui::SameLine(col2);
    ImGui::TextUnformatted("Resolution:"); ImGui::SameLine(col2 + 80);
    ImGui::SetNextItemWidth(115);
    ImGui::Combo("##res", &app.resolution_index, resolution_labels, IM_ARRAYSIZE(resolution_labels));

    // Audio + Test
    ImGui::TextUnformatted("Audio:"); ImGui::SameLine(80);
    ImGui::SetNextItemWidth(140);
    ImGui::Combo("##aud", &app.audio_index, audio_labels, IM_ARRAYSIZE(audio_labels));
    ImGui::SameLine(col2);
    ImGui::Checkbox("Test (5s only)", &app.test_mode);

    // After
    ImGui::TextUnformatted("After:"); ImGui::SameLine(80);
    ImGui::Checkbox("Open folder", &app.after_open);
    ImGui::SameLine();
    ImGui::Checkbox("Play", &app.after_play);
    ImGui::SameLine();
    ImGui::Checkbox("Shutdown", &app.after_shutdown);

    // ---- Size estimation (real-time) ----
    {
        SizeEstimate est = estimate_output(app);
        if (est.valid) {
            ImGui::Spacing();
            char est_sz[32], orig_sz[32];
            format_size(est.bytes, est_sz, sizeof(est_sz));
            format_size(est.orig_bytes, orig_sz, sizeof(orig_sz));

            // Color: green if smaller, yellow if ~same, red if larger
            ImVec4 col;
            if      (est.ratio < 0.7)  col = {0.3f, 0.9f, 0.4f, 1.0f};  // green
            else if (est.ratio < 1.1)  col = {0.95f,0.85f,0.2f, 1.0f};  // yellow
            else                        col = {1.0f, 0.4f, 0.3f, 1.0f};  // red

            ImGui::TextDisabled("Est. output:");
            ImGui::SameLine();
            ImGui::TextColored(col, "~%s  (%.1fx)", est_sz, est.ratio);
            ImGui::SameLine();
            ImGui::TextDisabled("| ~%.0f kbps  | orig: %s", est.video_kbps, orig_sz);
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // ---- PROGRESS (eased) ----
    float prog_target = app.progress.load() / 100.0f;
    float prog_display = smooth_progress(prog_target);
    char prog_overlay[32];
    snprintf(prog_overlay, sizeof(prog_overlay), "%d%%", (int)(prog_display * 100.0f + 0.5f));
    ImGui::ProgressBar(prog_display, ImVec2(-120, 0), prog_overlay);
    ImGui::SameLine();
    ImGui::Text("%d file(s)", (int)app.files.size());

    // ---- STATUS + START ----
    ImGui::TextUnformatted(app.status.c_str());
    ImGui::SameLine(ImGui::GetWindowWidth() - 140);
    {
        bool dis = app.running.load();
        if (dis) ImGui::BeginDisabled();
        bool start_clicked = AnimAccentButton(
            "  Start  ", ImVec2(120, 36),
            {0.00f, 0.47f, 0.84f, 1.0f},   // base
            {0.10f, 0.55f, 0.90f, 1.0f},   // hover
            {0.00f, 0.37f, 0.72f, 1.0f},   // active
            {1.0f,  1.0f,  1.0f,  1.0f});  // text
        if (start_clicked) {
            if (app.files.empty())
                MessageBoxW(app.hwnd, L"Add files first.", L"Blend", MB_ICONWARNING);
            else
                start_blend(app);
        }
        if (dis) ImGui::EndDisabled();
    }

    // ---- HELP POPUP ----
    if (app.show_help) { ImGui::OpenPopup("Help"); app.show_help = false; }
    if (ImGui::BeginPopupModal("Help", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Blend - Frame Blending Tool");
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::TextWrapped(
            "Vegas Pro style frame blending for Minecraft PvP.\n"
            "High-FPS input is averaged down to the target FPS\n"
            "for smooth motion blur.");
        ImGui::Spacing();
        ImGui::TextUnformatted("Quick Start:");
        ImGui::BulletText("Drag & drop files, or click Add Files");
        ImGui::BulletText("Set FPS, Encoder, CRF, Resolution, Audio");
        ImGui::BulletText("Click Start");
        ImGui::Spacing();
        ImGui::TextUnformatted("Output:  clip.mp4 -> clip_blend.mp4 (same folder)");
        ImGui::Spacing();
        ImGui::TextUnformatted("Encoders:");
        ImGui::BulletText("Auto - best available");
        ImGui::BulletText("H.264 - system MF encoder");
        ImGui::BulletText("x264 - high quality software");
        ImGui::BulletText("NVENC - fast GPU (NVIDIA)");
        ImGui::Spacing();
        ImGui::TextUnformatted("CRF: 0 = lossless, 14 = recommended, 51 = worst");
        ImGui::Spacing();
        if (AnimButton("OK", ImVec2(100, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    ImGui::End(); // ##Main

    // =============== LOG WINDOW ===============
    if (app.show_log) {
        ImGui::SetNextWindowSize(ImVec2(520, 360), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Log##logwin", &app.show_log)) {
            if (AnimButton("Copy All")) {
                std::string all;
                for (auto& l : app.log_lines) { all += l; all += '\n'; }
                ImGui::SetClipboardText(all.c_str());
            }
            ImGui::SameLine();
            if (AnimButton("Clear##log")) app.log_lines.clear();
            ImGui::Separator();
            ImGui::BeginChild("##logscroll", ImVec2(0, 0),
                              ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
            for (auto& line : app.log_lines)
                ImGui::TextUnformatted(line.c_str());
            if (app.log_auto_scroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
                ImGui::SetScrollHereY(1.0f);
            ImGui::EndChild();
        }
        ImGui::End();
    }
}

// ============================================================
//  WndProc
// ============================================================
LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // Track user input for power-saving (before ImGui consumes the message)
    switch (msg) {
    case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP:
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MBUTTONDOWN:
    case WM_MBUTTONUP: case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
    case WM_KEYDOWN: case WM_KEYUP: case WM_CHAR: case WM_SYSKEYDOWN:
        g_last_input_tick = GetTickCount();
        break;
    case WM_ACTIVATEAPP:
        g_app_focused = (wParam != 0);
        g_last_input_tick = GetTickCount();
        return 0;
    }

    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;

    switch (msg) {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) return 0;
        g_ResizeWidth  = (UINT)LOWORD(lParam);
        g_ResizeHeight = (UINT)HIWORD(lParam);
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
        break;
    case WM_DROPFILES: {
        if (!g_app || g_app->running.load()) break;
        HDROP hd = (HDROP)wParam;
        UINT cnt = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < cnt; i++) {
            wchar_t p[MAX_PATH] = {};
            DragQueryFileW(hd, i, p, MAX_PATH);
            DWORD attr = GetFileAttributesW(p);
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
                scan_folder(*g_app, p);
            else if (is_video_ext(p))
                add_file(*g_app, p);
        }
        DragFinish(hd);
        if (!g_app->files.empty() && g_app->selected_file < 0) {
            g_app->selected_file = 0;
            probe_file(*g_app, 0);
        }
        break;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ============================================================
//  Entry point
// ============================================================
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR, int nCmdShow) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // Register window class
    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_CLASSDC;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance      = hInstance;
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"BlendGui";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"Blend",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 530, 680,
        nullptr, nullptr, wc.hInstance, nullptr);

    // Init DX11
    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    DragAcceptFiles(hwnd, TRUE);
    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    // --- ImGui setup ---
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    // Font: Segoe UI + Japanese glyphs
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    ImFont* font = io.Fonts->AddFontFromFileTTF(
        "C:\\Windows\\Fonts\\segoeui.ttf", 16.0f, &cfg);
    {
        ImFontConfig mcfg;
        mcfg.MergeMode = true;
        if (GetFileAttributesW(L"C:\\Windows\\Fonts\\YuGothR.ttc") != INVALID_FILE_ATTRIBUTES)
            io.Fonts->AddFontFromFileTTF(
                "C:\\Windows\\Fonts\\YuGothR.ttc", 16.0f, &mcfg,
                io.Fonts->GetGlyphRangesJapanese());
        else if (GetFileAttributesW(L"C:\\Windows\\Fonts\\meiryo.ttc") != INVALID_FILE_ATTRIBUTES)
            io.Fonts->AddFontFromFileTTF(
                "C:\\Windows\\Fonts\\meiryo.ttc", 16.0f, &mcfg,
                io.Fonts->GetGlyphRangesJapanese());
    }
    if (!font) io.Fonts->AddFontDefault();

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    // App state
    AppState app;
    app.hwnd = hwnd;
    app.dark_mode = is_system_dark_mode();
    setup_style(app.dark_mode);
    set_dark_title_bar(hwnd, app.dark_mode);
    load_presets(app);
    g_app = &app;

    // === Main loop (with power-saving) ===
    g_last_input_tick = GetTickCount();
    bool done = false;
    while (!done) {
        // ---- Power-saving: throttle when idle ----
        // Determine how long we can sleep before next frame.
        //   Active interaction : 0 ms  (VSync ~60 FPS)
        //   Foreground idle    : 50 ms (~20 FPS) after 0.5 s idle
        //   Background + busy  : 100 ms (~10 FPS) progress still visible
        //   Background idle    : 200 ms (~5 FPS)  nearly dormant
        {
            bool focused    = g_app_focused;
            bool processing = app.running.load();
            DWORD idle_ms   = GetTickCount() - g_last_input_tick;
            DWORD wait = 0;

            if      (!focused && !processing)            wait = 200;
            else if (!focused &&  processing)            wait = 100;
            else if ( focused && !processing && idle_ms > 500) wait = 50;
            // else: 0 → full speed (VSync caps at ~60 FPS)

            if (wait > 0) {
                // Sleep efficiently — wakes immediately on any user input
                MsgWaitForMultipleObjects(0, nullptr, FALSE, wait, QS_ALLINPUT);
            }
        }

        // ---- Process Windows messages ----
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        // Handle resize
        if (g_ResizeWidth != 0 && g_ResizeHeight != 0) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, g_ResizeWidth, g_ResizeHeight,
                                        DXGI_FORMAT_UNKNOWN, 0);
            g_ResizeWidth = g_ResizeHeight = 0;
            CreateRenderTarget();
        }

        // New frame
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        render_ui(app);

        // Present
        ImGui::Render();
        const float bg = app.dark_mode ? 0.11f : 0.96f;
        const float clear[4] = {bg, bg, bg, 1.0f};
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        // VSync: Present(1,0) blocks to ~60 FPS when active;
        // when throttled, the Sleep above already limits FPS.
        g_pSwapChain->Present(1, 0);
    }

    // === Cleanup ===
    if (app.hThread) { WaitForSingleObject(app.hThread, 5000); CloseHandle(app.hThread); }
    g_app = nullptr;

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    CoUninitialize();
    return 0;
}
