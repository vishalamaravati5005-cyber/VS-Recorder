
#ifndef UNICODE
#define UNICODE
#endif

#ifndef _UNICODE
#define _UNICODE
#endif

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#ifndef WINVER
#define WINVER 0x0601
#endif

#include <windows.h>
#include <gdiplus.h>
#include <vector>
#include <mutex>
#include <thread>
#include <atomic>
#include <string>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdint>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")

using namespace Gdiplus;

#define IDC_BTN_RECORD       101
#define IDC_BTN_PAUSE        102
#define IDC_BTN_DRAW         103
#define IDC_BTN_STOP         104
#define IDC_BTN_FULLSCREEN   105
#define IDC_BTN_REGION       106

#define HOT_RECORD           201
#define HOT_PAUSE            202
#define HOT_DRAW             203
#define HOT_STOP             204

#define WM_APP_FFMPEG_FAIL   (WM_APP + 1)

enum class CaptureMode
{
    FullScreen,
    Region
};

struct Stroke
{
    std::vector<POINT> pts;
};

struct AppState
{
    bool configured = false;
    bool recording = false;
    std::atomic<bool> pauseFlag{ false };
    std::atomic<bool> stopRequested{ false };
    bool drawMode = false;
    bool selecting = false;
    bool overlayExcluded = false;

    CaptureMode mode = CaptureMode::FullScreen;
    RECT captureRect{ 0, 0, 800, 600 };

    std::vector<Stroke> strokes;
    std::mutex strokeMutex;

    HANDLE ffmpegProcess = NULL;
    HANDLE ffmpegPipe = NULL;

    std::thread recordThread;
    int fps = 15;

    std::wstring outputPath;
};

static AppState g;
static HINSTANCE g_hInst = NULL;
static HWND g_hwndMain = NULL;
static HWND g_hwndOverlay = NULL;
static HFONT g_font = NULL;
static std::wstring g_status = L"Starting...";

static bool g_selDragging = false;
static POINT g_selStart{ 0, 0 };
static POINT g_selEnd{ 0, 0 };

// Forward declarations
void UpdateStatus();
void ShowDrawOverlay();
void SetFullScreen();
void StartSelectRegion();
void ClearStrokes();
void StopFFmpeg();
void StopRecording(bool showSave = true);
void RecordLoop(RECT src, int w, int h, int fps);
LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

// -----------------------------
// Helpers
// -----------------------------
bool FileExists(const std::wstring& path)
{
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring GetModuleDir()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(NULL, path, MAX_PATH);
    std::wstring s = path;
    size_t pos = s.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L".";
    return s.substr(0, pos);
}

std::wstring GetFfmpegPath()
{
    std::wstring p = GetModuleDir() + L"\\ffmpeg.exe";
    if (FileExists(p)) return p;
    return L"ffmpeg.exe";
}

std::wstring MakeOutputPath()
{
    SYSTEMTIME st = {};
    GetLocalTime(&st);

    wchar_t buf[128] = {};
    swprintf_s(
        buf,
        L"VSRecorder_%04d%02d%02d_%02d%02d%02d.mp4",
        st.wYear,
        st.wMonth,
        st.wDay,
        st.wHour,
        st.wMinute,
        st.wSecond
    );

    return GetModuleDir() + L"\\" + buf;
}

RECT NormalizeRect(const POINT& a, const POINT& b)
{
    RECT r;
    r.left = std::min(a.x, b.x);
    r.top = std::min(a.y, b.y);
    r.right = std::max(a.x, b.x);
    r.bottom = std::max(a.y, b.y);
    return r;
}

bool TryExcludeFromCapture(HWND hwnd)
{
    typedef BOOL(WINAPI* SetWindowDisplayAffinityProc)(HWND, DWORD);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return false;

    SetWindowDisplayAffinityProc fn =
        (SetWindowDisplayAffinityProc)GetProcAddress(user32, "SetWindowDisplayAffinity");

    if (!fn) return false;

    // WDA_EXCLUDEFROMCAPTURE = 17
    return fn(hwnd, 17) ? true : false;
}

// -----------------------------
// FFmpeg pipe
// -----------------------------
bool StartFFmpeg(int w, int h, int fps, const std::wstring& out)
{
    std::wstring ffmpeg = GetFfmpegPath();
    std::wstring dir = GetModuleDir();

    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE readPipe = NULL;
    HANDLE writePipe = NULL;

    if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
        return false;

    SetHandleInformation(writePipe, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul = CreateFileW(
        L"NUL",
        GENERIC_WRITE,
        FILE_SHARE_WRITE,
        &sa,
        OPEN_EXISTING,
        0,
        NULL
    );

    if (nul == INVALID_HANDLE_VALUE)
        nul = NULL;

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = readPipe;
    si.hStdOutput = nul ? nul : GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = nul ? nul : GetStdHandle(STD_ERROR_HANDLE);

    PROCESS_INFORMATION pi = {};

    std::wstring cmd =
        L"\"" + ffmpeg + L"\" "
        L"-hide_banner -loglevel error "
        L"-f rawvideo -pix_fmt bgr24 -s " +
        std::to_wstring(w) + L"x" + std::to_wstring(h) +
        L" -r " + std::to_wstring(fps) +
        L" -i pipe:0 "
        L"-c:v libx264 -preset veryfast -crf 23 -pix_fmt yuv420p "
        L"-movflags +faststart -y \"" + out + L"\"";

    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(0);

    BOOL ok = CreateProcessW(
        NULL,
        cmdBuf.data(),
        NULL,
        NULL,
        TRUE,
        0,
        NULL,
        dir.c_str(),
        &si,
        &pi
    );

    if (nul) CloseHandle(nul);
    CloseHandle(readPipe);

    if (!ok)
    {
        CloseHandle(writePipe);
        return false;
    }

    g.ffmpegPipe = writePipe;
    g.ffmpegProcess = pi.hProcess;
    CloseHandle(pi.hThread);

    Sleep(350);

    DWORD code = 0;
    if (GetExitCodeProcess(g.ffmpegProcess, &code) && code != STILL_ACTIVE)
    {
        StopFFmpeg();
        return false;
    }

    return true;
}

bool WriteFrame(const void* data, DWORD size)
{
    if (!g.ffmpegPipe) return false;

    DWORD written = 0;
    return WriteFile(g.ffmpegPipe, data, size, &written, NULL) && written == size;
}

void StopFFmpeg()
{
    if (g.ffmpegPipe)
    {
        CloseHandle(g.ffmpegPipe);
        g.ffmpegPipe = NULL;
    }

    if (g.ffmpegProcess)
    {
        DWORD wait = WaitForSingleObject(g.ffmpegProcess, 15000);
        if (wait == WAIT_TIMEOUT)
            TerminateProcess(g.ffmpegProcess, 1);

        CloseHandle(g.ffmpegProcess);
        g.ffmpegProcess = NULL;
    }
}

// -----------------------------
// Recording
// -----------------------------
void RecordLoop(RECT src, int w, int h, int fps)
{
    HDC hdcScreen = GetDC(NULL);
    HDC hdcMem = CreateCompatibleDC(hdcScreen);

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hbmp = CreateDIBSection(hdcScreen, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ oldBmp = SelectObject(hdcMem, hbmp);

    std::vector<uint8_t> bgr((size_t)w * h * 3);
    const int frameDelay = 1000 / fps;

    while (!g.stopRequested.load())
    {
        auto start = std::chrono::steady_clock::now();

        if (!g.pauseFlag.load())
        {
            BitBlt(hdcMem, 0, 0, w, h, hdcScreen, src.left, src.top, SRCCOPY);

            // If overlay is excluded from capture, or overlay is hidden,
            // draw strokes manually into encoded frames.
            bool manualDraw = g.overlayExcluded || !g.drawMode;

            if (manualDraw)
            {
                Graphics gfx(hdcMem);
                gfx.SetSmoothingMode(SmoothingModeAntiAlias);

                Pen pen(Color(255, 255, 64, 64), 4.0f);
                pen.SetStartCap(LineCapRound);
                pen.SetEndCap(LineCapRound);
                pen.SetLineJoin(LineJoinRound);

                SolidBrush brush(Color(255, 255, 64, 64));

                std::lock_guard<std::mutex> lock(g.strokeMutex);

                for (const auto& s : g.strokes)
                {
                    if (s.pts.empty()) continue;

                    if (s.pts.size() == 1)
                    {
                        gfx.FillEllipse(
                            &brush,
                            s.pts[0].x - 2.0f,
                            s.pts[0].y - 2.0f,
                            4.0f,
                            4.0f
                        );
                    }
                    else
                    {
                        for (size_t i = 1; i < s.pts.size(); ++i)
                        {
                            gfx.DrawLine(
                                &pen,
                                s.pts[i - 1].x,
                                s.pts[i - 1].y,
                                s.pts[i].x,
                                s.pts[i].y
                            );
                        }
                    }
                }
            }

            // Convert 32bpp DIB to 24bpp BGR for FFmpeg.
            uint8_t* srcBytes = (uint8_t*)bits;
            int srcStride = w * 4;

            for (int y = 0; y < h; ++y)
            {
                uint8_t* s = srcBytes + y * srcStride;
                uint8_t* d = bgr.data() + (size_t)y * w * 3;

                for (int x = 0; x < w; ++x)
                {
                    d[0] = s[0]; // B
                    d[1] = s[1]; // G
                    d[2] = s[2]; // R

                    s += 4;
                    d += 3;
                }
            }

            if (!WriteFrame(bgr.data(), (DWORD)bgr.size()))
            {
                g.stopRequested.store(true);
                PostMessageW(g_hwndMain, WM_APP_FFMPEG_FAIL, 0, 0);
                break;
            }
        }

        auto end = std::chrono::steady_clock::now();
        int elapsed = (int)std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
        int sleepMs = frameDelay - elapsed;

        if (sleepMs > 0)
            Sleep(sleepMs);
        else
            Sleep(1);
    }

    SelectObject(hdcMem, oldBmp);
    DeleteObject(hbmp);
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScreen);
}

void StartRecording()
{
    if (g.recording || g.selecting)
        return;

    if (!g.configured)
        SetFullScreen();

    RECT src = g.captureRect;

    int w = src.right - src.left;
    int h = src.bottom - src.top;

    if (w < 16 || h < 16)
    {
        MessageBoxW(g_hwndMain, L"Capture area is too small.", L"VS Recorder", MB_OK);
        return;
    }

    w &= ~1;
    h &= ~1;

    src.right = src.left + w;
    src.bottom = src.top + h;

    g.outputPath = MakeOutputPath();

    if (!StartFFmpeg(w, h, g.fps, g.outputPath))
    {
        MessageBoxW(
            g_hwndMain,
            L"Failed to start FFmpeg.\nMake sure ffmpeg.exe is next to VSRecorder.exe.",
            L"VS Recorder",
            MB_OK
        );
        return;
    }

    g.stopRequested.store(false);
    g.pauseFlag.store(false);

    if (g.recordThread.joinable())
        g.recordThread.join();

    g.recording = true;
    g.recordThread = std::thread(RecordLoop, src, w, h, g.fps);

    UpdateStatus();
}

void StopRecording(bool showSave)
{
    if (!g.recording)
        return;

    g.stopRequested.store(true);

    if (g.recordThread.joinable())
        g.recordThread.join();

    StopFFmpeg();

    g.recording = false;
    g.pauseFlag.store(false);

    UpdateStatus();

    if (showSave)
    {
        MessageBoxW(
            g_hwndMain,
            (L"Saved:\n" + g.outputPath).c_str(),
            L"VS Recorder",
            MB_OK
        );
    }
}

void TogglePause()
{
    if (!g.recording)
        return;

    g.pauseFlag.store(!g.pauseFlag.load());
    UpdateStatus();
}

void ToggleDraw()
{
    if (g.selecting)
        return;

    if (!g.configured)
        SetFullScreen();

    g.drawMode = !g.drawMode;
    ShowDrawOverlay();
    UpdateStatus();
}

// -----------------------------
// Overlay / selection / drawing
// -----------------------------
void CancelSelection()
{
    g.selecting = false;

    if (!g.configured)
        SetFullScreen();
    else
        ShowDrawOverlay();

    UpdateStatus();
}

void FinishSelection()
{
    RECT r = NormalizeRect(g_selStart, g_selEnd);

    int w = r.right - r.left;
    int h = r.bottom - r.top;

    if (w < 16 || h < 16)
    {
        CancelSelection();
        return;
    }

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);

    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > sw) r.right = sw;
    if (r.bottom > sh) r.bottom = sh;

    w = r.right - r.left;
    h = r.bottom - r.top;

    w &= ~1;
    h &= ~1;

    if (w < 16 || h < 16)
    {
        CancelSelection();
        return;
    }

    r.right = r.left + w;
    r.bottom = r.top + h;

    g.captureRect = r;
    g.mode = CaptureMode::Region;
    g.configured = true;
    g.selecting = false;

    ShowDrawOverlay();
    UpdateStatus();
}

void ClearStrokes()
{
    {
        std::lock_guard<std::mutex> lock(g.strokeMutex);
        g.strokes.clear();
    }

    if (g_hwndOverlay)
        InvalidateRect(g_hwndOverlay, NULL, FALSE);

    UpdateStatus();
}

void ShowDrawOverlay()
{
    if (!g_hwndOverlay)
        return;

    if (g.selecting)
    {
        int w = GetSystemMetrics(SM_CXSCREEN);
        int h = GetSystemMetrics(SM_CYSCREEN);

        SetWindowPos(
            g_hwndOverlay,
            HWND_TOPMOST,
            0,
            0,
            w,
            h,
            SWP_SHOWWINDOW
        );

        return;
    }

    if (g.drawMode && g.configured)
    {
        RECT r = g.captureRect;

        SetWindowPos(
            g_hwndOverlay,
            HWND_TOPMOST,
            r.left,
            r.top,
            r.right - r.left,
            r.bottom - r.top,
            SWP_SHOWWINDOW
        );
    }
    else
    {
        ShowWindow(g_hwndOverlay, SW_HIDE);
    }

    InvalidateRect(g_hwndOverlay, NULL, FALSE);
}

void SetFullScreen()
{
    if (g.recording)
        return;

    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);

    w &= ~1;
    h &= ~1;

    g.captureRect = { 0, 0, w, h };
    g.mode = CaptureMode::FullScreen;
    g.configured = true;

    ShowDrawOverlay();
    UpdateStatus();
}

void StartSelectRegion()
{
    if (g.recording)
        return;

    g.selecting = true;
    g.drawMode = false;

    ShowDrawOverlay();

    if (g_hwndOverlay)
    {
        SetForegroundWindow(g_hwndOverlay);
        SetFocus(g_hwndOverlay);
    }

    UpdateStatus();
}

LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
        {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);

            RECT rc;
            GetClientRect(hwnd, &rc);

            int w = rc.right;
            int h = rc.bottom;

            if (w > 0 && h > 0)
            {
                HDC mem = CreateCompatibleDC(ps.hdc);
                HBITMAP bmp = CreateCompatibleBitmap(ps.hdc, w, h);
                HGDIOBJ old = SelectObject(mem, bmp);

                Graphics gfx(mem);
                gfx.SetSmoothingMode(SmoothingModeAntiAlias);

                SolidBrush bg(Color(255, 1, 2, 3));
                gfx.FillRectangle(&bg, 0, 0, w, h);

                if (g.selecting)
                {
                    FontFamily family(L"Segoe UI");
                    Font font(&family, 22.0f, FontStyleBold);
                    SolidBrush text(Color(255, 255, 255, 255));

                    gfx.DrawString(
                        L"Drag to select recording region. Press Esc to cancel.",
                        -1,
                        &font,
                        PointF(20.0f, 20.0f),
                        &text
                    );

                    if (g_selDragging)
                    {
                        RECT r = NormalizeRect(g_selStart, g_selEnd);
                        Pen pen(Color(255, 0, 220, 255), 3.0f);
                        gfx.DrawRectangle(&pen, r.left, r.top, r.right - r.left, r.bottom - r.top);
                    }
                }
                else
                {
                    Pen pen(Color(255, 255, 64, 64), 4.0f);
                    pen.SetStartCap(LineCapRound);
                    pen.SetEndCap(LineCapRound);
                    pen.SetLineJoin(LineJoinRound);

                    SolidBrush brush(Color(255, 255, 64, 64));

                    std::lock_guard<std::mutex> lock(g.strokeMutex);

                    for (const auto& s : g.strokes)
                    {
                        if (s.pts.empty()) continue;

                        if (s.pts.size() == 1)
                        {
                            gfx.FillEllipse(
                                &brush,
                                s.pts[0].x - 2.0f,
                                s.pts[0].y - 2.0f,
                                4.0f,
                                4.0f
                            );
                        }
                        else
                        {
                            for (size_t i = 1; i < s.pts.size(); ++i)
                            {
                                gfx.DrawLine(
                                    &pen,
                                    s.pts[i - 1].x,
                                    s.pts[i - 1].y,
                                    s.pts[i].x,
                                    s.pts[i].y
                                );
                            }
                        }
                    }
                }

                BitBlt(ps.hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);

                SelectObject(mem, old);
                DeleteObject(bmp);
                DeleteDC(mem);
            }

            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_LBUTTONDOWN:
        {
            int x = (short)LOWORD(lParam);
            int y = (short)HIWORD(lParam);

            if (g.selecting)
            {
                g_selDragging = true;
                g_selStart = { x, y };
                g_selEnd = { x, y };
                SetCapture(hwnd);
            }
            else if (g.drawMode)
            {
                Stroke s;
                POINT pt{ x, y };
                s.pts.push_back(pt);

                {
                    std::lock_guard<std::mutex> lock(g.strokeMutex);
                    g.strokes.push_back(s);
                }

                SetCapture(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
            }

            return 0;
        }

        case WM_MOUSEMOVE:
        {
            int x = (short)LOWORD(lParam);
            int y = (short)HIWORD(lParam);

            if (g.selecting && g_selDragging)
            {
                g_selEnd = { x, y };
                InvalidateRect(hwnd, NULL, FALSE);
            }
            else if (g.drawMode && !g.selecting && (wParam & MK_LBUTTON))
            {
                POINT pt{ x, y };

                std::lock_guard<std::mutex> lock(g.strokeMutex);

                if (!g.strokes.empty())
                {
                    auto& v = g.strokes.back().pts;

                    if (v.empty() || v.back().x != pt.x || v.back().y != pt.y)
                    {
                        v.push_back(pt);
                        InvalidateRect(hwnd, NULL, FALSE);
                    }
                }
            }

            return 0;
        }

        case WM_LBUTTONUP:
        {
            if (g.selecting && g_selDragging)
            {
                g_selDragging = false;
                ReleaseCapture();
                FinishSelection();
            }
            else if (g.drawMode)
            {
                ReleaseCapture();
            }

            return 0;
        }

        case WM_KEYDOWN:
        {
            if (wParam == VK_ESCAPE)
            {
                if (g.selecting)
                    CancelSelection();
                else
                    ClearStrokes();

                return 0;
            }

            break;
        }

        case WM_DESTROY:
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

HWND CreateOverlayWindow()
{
    WNDCLASSW wc = {};
    wc.lpfnWndProc = OverlayWndProc;
    wc.hInstance = g_hInst;
    wc.lpszClassName = L"VSRecorderOverlay";
    wc.hCursor = LoadCursorW(NULL, IDC_CROSS);
    wc.hbrBackground = NULL;

    RegisterClassW(&wc);

    HWND h = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        L"VSRecorderOverlay",
        L"",
        WS_POPUP,
        0,
        0,
        100,
        100,
        NULL,
        NULL,
        g_hInst,
        NULL
    );

    SetLayeredWindowAttributes(h, RGB(1, 2, 3), 0, LWA_COLORKEY);

    g.overlayExcluded = TryExcludeFromCapture(h);

    return h;
}

// -----------------------------
// UI
// -----------------------------
void UpdateStatus()
{
    std::wstring state = g.recording
        ? (g.pauseFlag.load() ? L"Paused" : L"Recording")
        : L"Idle";

    std::wstring mode = (g.mode == CaptureMode::FullScreen)
        ? L"Full Screen"
        : L"Region";

    int w = g.captureRect.right - g.captureRect.left;
    int h = g.captureRect.bottom - g.captureRect.top;

    std::wstring text =
        L"State: " + state +
        L"    Mode: " + mode +
        L"    Size: " + std::to_wstring(w) + L"x" + std::to_wstring(h) +
        L"    Draw: " + std::wstring(g.drawMode ? L"On" : L"Off");

    if (g.recording && !g.outputPath.empty())
        text += L"\nFile: " + g.outputPath;

    g_status = text;

    if (g_hwndMain)
    {
        SetDlgItemTextW(g_hwndMain, IDC_BTN_PAUSE, g.pauseFlag.load() ? L"Resume" : L"Pause");
        InvalidateRect(g_hwndMain, NULL, FALSE);
    }
}

void DrawButton(LPDRAWITEMSTRUCT dis)
{
    int w = dis->rcItem.right - dis->rcItem.left;
    int h = dis->rcItem.bottom - dis->rcItem.top;

    if (w <= 0 || h <= 0)
        return;

    wchar_t text[128] = {};
    GetWindowTextW(dis->hwndItem, text, 127);

    HDC hdc = dis->hDC;

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);

    Graphics gfx(mem);
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);

    Color c1;
    Color c2;

    switch (dis->CtlID)
    {
        case IDC_BTN_RECORD:
            c1 = Color(255, 244, 87, 87);
            c2 = Color(255, 185, 28, 28);
            break;

        case IDC_BTN_PAUSE:
            c1 = Color(255, 251, 191, 36);
            c2 = Color(255, 217, 119, 6);
            break;

        case IDC_BTN_DRAW:
            c1 = Color(255, 167, 139, 250);
            c2 = Color(255, 124, 58, 237);
            break;

        case IDC_BTN_STOP:
            c1 = Color(255, 148, 163, 184);
            c2 = Color(255, 71, 85, 105);
            break;

        case IDC_BTN_FULLSCREEN:
            c1 = Color(255, 56, 189, 248);
            c2 = Color(255, 2, 132, 199);
            break;

        default:
            c1 = Color(255, 52, 211, 153);
            c2 = Color(255, 5, 150, 105);
            break;
    }

    if (dis->itemState & ODS_SELECTED)
    {
        Color tmp = c1;
        c1 = c2;
        c2 = tmp;
    }

    LinearGradientBrush brush(Rect(0, 0, w, h), c1, c2, LinearGradientModeVertical);
    gfx.FillRectangle(&brush, 0, 0, w, h);

    Pen border(Color(255, 255, 255, 255), 2.0f);
    gfx.DrawRectangle(&border, 1.0f, 1.0f, w - 2.0f, h - 2.0f);

    FontFamily family(L"Segoe UI");
    Font font(&family, 16.0f, FontStyleBold);
    SolidBrush white(Color(255, 255, 255, 255));

    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentCenter);

    RectF rect(0.0f, 0.0f, (REAL)w, (REAL)h);
    gfx.DrawString(text, -1, &font, rect, &sf, &white);

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);

    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void DrawMain(HWND hwnd)
{
    PAINTSTRUCT ps;
    BeginPaint(hwnd, &ps);

    RECT rc;
    GetClientRect(hwnd, &rc);

    int w = rc.right;
    int h = rc.bottom;

    HDC mem = CreateCompatibleDC(ps.hdc);
    HBITMAP bmp = CreateCompatibleBitmap(ps.hdc, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);

    Graphics gfx(mem);
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);

    LinearGradientBrush bg(
        Rect(0, 0, w, h),
        Color(255, 25, 28, 50),
        Color(255, 59, 88, 156),
        LinearGradientModeVertical
    );

    gfx.FillRectangle(&bg, 0, 0, w, h);

    FontFamily family(L"Segoe UI");
    Font titleFont(&family, 28.0f, FontStyleBold);
    SolidBrush white(Color(255, 255, 255, 255));

    gfx.DrawString(L"VS Recorder", -1, &titleFont, PointF(18.0f, 12.0f), &white);

    Font statusFont(&family, 15.0f);
    SolidBrush statusBrush(Color(255, 220, 230, 255));

    StringFormat fmt;
    fmt.SetTrimming(StringTrimmingEllipsisCharacter);

    RectF statusRect(18.0f, 158.0f, (REAL)(w - 36), 80.0f);
    gfx.DrawString(g_status.c_str(), -1, &statusFont, statusRect, &fmt, &statusBrush);

    BitBlt(ps.hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);

    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);

    EndPaint(hwnd, &ps);
}

void CreateButtons(HWND hwnd)
{
    const wchar_t* labels[] =
    {
        L"Record",
        L"Pause",
        L"Draw",
        L"Stop",
        L"Full Screen",
        L"Select Region"
    };

    int ids[] =
    {
        IDC_BTN_RECORD,
        IDC_BTN_PAUSE,
        IDC_BTN_DRAW,
        IDC_BTN_STOP,
        IDC_BTN_FULLSCREEN,
        IDC_BTN_REGION
    };

    int x = 12;
    int y = 76;
    int gap = 12;
    int bw = 153;
    int bh = 64;

    for (int i = 0; i < 6; ++i)
    {
        HWND btn = CreateWindowExW(
            0,
            L"BUTTON",
            labels[i],
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            x + i * (bw + gap),
            y,
            bw,
            bh,
            hwnd,
            (HMENU)(INT_PTR)ids[i],
            g_hInst,
            NULL
        );

        SendMessageW(btn, WM_SETFONT, (WPARAM)g_font, TRUE);
    }
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
        case WM_CREATE:
        {
            g_font = CreateFontW(
                24,
                0,
                0,
                0,
                FW_BOLD,
                0,
                0,
                0,
                DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS,
                CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY,
                DEFAULT_PITCH | FF_DONTCARE,
                L"Segoe UI"
            );

            CreateButtons(hwnd);

            RegisterHotKey(hwnd, HOT_RECORD, MOD_CONTROL | MOD_SHIFT, 'R');
            RegisterHotKey(hwnd, HOT_PAUSE, MOD_CONTROL | MOD_SHIFT, 'P');
            RegisterHotKey(hwnd, HOT_DRAW, MOD_CONTROL | MOD_SHIFT, 'D');
            RegisterHotKey(hwnd, HOT_STOP, MOD_CONTROL | MOD_SHIFT, 'S');

            UpdateStatus();
            return 0;
        }

        case WM_COMMAND:
        {
            switch (LOWORD(wParam))
            {
                case IDC_BTN_RECORD:
                    StartRecording();
                    return 0;

                case IDC_BTN_PAUSE:
                    TogglePause();
                    return 0;

                case IDC_BTN_DRAW:
                    ToggleDraw();
                    return 0;

                case IDC_BTN_STOP:
                    StopRecording(true);
                    return 0;

                case IDC_BTN_FULLSCREEN:
                    SetFullScreen();
                    return 0;

                case IDC_BTN_REGION:
                    StartSelectRegion();
                    return 0;
            }

            break;
        }

        case WM_HOTKEY:
        {
            switch (wParam)
            {
                case HOT_RECORD:
                    StartRecording();
                    return 0;

                case HOT_PAUSE:
                    TogglePause();
                    return 0;

                case HOT_DRAW:
                    ToggleDraw();
                    return 0;

                case HOT_STOP:
                    StopRecording(true);
                    return 0;
            }

            break;
        }

        case WM_MEASUREITEM:
        {
            LPMEASUREITEMSTRUCT mis = (LPMEASUREITEMSTRUCT)lParam;
            mis->itemWidth = 153;
            mis->itemHeight = 64;
            return TRUE;
        }

        case WM_DRAWITEM:
        {
            DrawButton((LPDRAWITEMSTRUCT)lParam);
            return TRUE;
        }

        case WM_PAINT:
        {
            DrawMain(hwnd);
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_APP_FFMPEG_FAIL:
        {
            StopRecording(false);
            return 0;
        }

        case WM_DESTROY:
        {
            UnregisterHotKey(hwnd, HOT_RECORD);
            UnregisterHotKey(hwnd, HOT_PAUSE);
            UnregisterHotKey(hwnd, HOT_DRAW);
            UnregisterHotKey(hwnd, HOT_STOP);

            StopRecording(false);

            PostQuitMessage(0);
            return 0;
        }
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow)
{
    (void)hPrevInstance;
    (void)lpCmdLine;

    g_hInst = hInstance;

    SetProcessDPIAware();

    GdiplusStartupInput gdipInput;
    ULONG_PTR gdipToken = 0;
    GdiplusStartup(&gdipToken, &gdipInput, nullptr);

    WNDCLASSW wc = {};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCE(1));
    wc.hbrBackground = NULL;
    wc.lpszClassName = L"VSRecorderMain";

    RegisterClassW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;

    RECT desired = { 0, 0, 1000, 250 };
    AdjustWindowRectEx(&desired, style, FALSE, 0);

    int ww = desired.right - desired.left;
    int wh = desired.bottom - desired.top;

    int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;

    g_hwndMain = CreateWindowExW(
        WS_EX_APPWINDOW,
        L"VSRecorderMain",
        L"VS Recorder",
        style,
        sx,
        sy,
        ww,
        wh,
        NULL,
        NULL,
        hInstance,
        NULL
    );

    TryExcludeFromCapture(g_hwndMain);

    g_hwndOverlay = CreateOverlayWindow();

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);

    sw &= ~1;
    sh &= ~1;

    g.captureRect = { 0, 0, sw, sh };
    g.mode = CaptureMode::FullScreen;
    g.configured = false;

    UpdateStatus();

    ShowWindow(g_hwndMain, nCmdShow);
    UpdateWindow(g_hwndMain);

    int ans = MessageBoxW(
        g_hwndMain,
        L"First-time capture mode:\n\n"
        L"YES = Full Screen\n"
        L"NO = Select Region",
        L"VS Recorder",
        MB_YESNO | MB_ICONQUESTION
    );

    if (ans == IDYES)
    {
        g.configured = true;
        UpdateStatus();
    }
    else
    {
        StartSelectRegion();
    }

    MSG msg = {};

    while (GetMessageW(&msg, 0, 0, 0))
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(gdipToken);

    return (int)msg.wParam;
}
