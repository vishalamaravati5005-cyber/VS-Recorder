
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
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <gdiplus.h>
#include <vector>
#include <mutex>
#include <thread>
#include <atomic>
#include <string>
#include <algorithm>
#include <chrono>

#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "ole32.lib")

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

enum class CaptureMode { FullScreen, Region };

struct Stroke { std::vector<POINT> pts; };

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

    IMFSinkWriter* pWriter = NULL;
    DWORD streamIndex = 0;
    LONGLONG rtStart = 0;
    LONGLONG rtDuration = 0;

    std::thread recordThread;
    int fps = 30;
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

void UpdateStatus();
void ShowDrawOverlay();
void SetFullScreen();
void StartSelectRegion();
void ClearStrokes();
void StopRecording(bool showSave = true);
void RecordLoop(RECT src, int w, int h, int fps);
LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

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

std::wstring MakeOutputPath()
{
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    wchar_t buf[128] = {};
    swprintf_s(buf, L"VSRecorder_%04d%02d%02d_%02d%02d%02d.mp4",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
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
    SetWindowDisplayAffinityProc fn = (SetWindowDisplayAffinityProc)GetProcAddress(user32, "SetWindowDisplayAffinity");
    if (!fn) return false;
    return fn(hwnd, 17) ? true : false;
}

HRESULT CreateMediaWriter(int w, int h, int fps, const std::wstring& path)
{
    HRESULT hr = S_OK;
    IMFMediaType* pVideoType = NULL;
    
    hr = MFCreateSinkWriterFromURL(path.c_str(), NULL, NULL, &g.pWriter);
    if (FAILED(hr)) return hr;

    hr = MFCreateMediaType(&pVideoType);
    if (FAILED(hr)) goto done;

    hr = pVideoType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (FAILED(hr)) goto done;

    hr = pVideoType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    if (FAILED(hr)) goto done;

    hr = MFSetAttributeSize(pVideoType, MF_MT_FRAME_SIZE, w, h);
    if (FAILED(hr)) goto done;

    hr = MFSetAttributeRatio(pVideoType, MF_MT_FRAME_RATE, fps, 1);
    if (FAILED(hr)) goto done;

    hr = MFSetAttributeRatio(pVideoType, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (FAILED(hr)) goto done;

    hr = pVideoType->SetUINT32(MF_MT_AVG_BITRATE, w * h * 3 * 8 * fps);
    if (FAILED(hr)) goto done;

    hr = pVideoType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (FAILED(hr)) goto done;

    hr = g.pWriter->AddStream(pVideoType, &g.streamIndex);
    if (FAILED(hr)) goto done;

    hr = g.pWriter->SetInputMediaType(g.streamIndex, pVideoType, NULL);
    if (FAILED(hr)) goto done;

    hr = g.pWriter->BeginWriting();

done:
    if (pVideoType) pVideoType->Release();
    return hr;
}

HRESULT WriteVideoFrame(IMFSinkWriter* pWriter, DWORD streamIndex, const BYTE* pData, UINT32 cbData, LONGLONG rtStart, LONGLONG rtDuration)
{
    HRESULT hr = S_OK;
    IMFSample* pSample = NULL;
    IMFMediaBuffer* pBuffer = NULL;
    BYTE* pDest = NULL;

    hr = MFCreateMemoryBuffer(cbData, &pBuffer);
    if (FAILED(hr)) goto done;

    hr = pBuffer->Lock(&pDest, NULL, NULL);
    if (FAILED(hr)) goto done;

    hr = MFCopyImage(pDest, cbData, pData, cbData, cbData, 1);
    if (FAILED(hr)) goto done;

    hr = pBuffer->Unlock();
    if (FAILED(hr)) goto done;

    hr = pBuffer->SetCurrentLength(cbData);
    if (FAILED(hr)) goto done;

    hr = MFCreateSample(&pSample);
    if (FAILED(hr)) goto done;

    hr = pSample->AddBuffer(pBuffer);
    if (FAILED(hr)) goto done;

    hr = pSample->SetSampleTime(rtStart);
    if (FAILED(hr)) goto done;

    hr = pSample->SetSampleDuration(rtDuration);
    if (FAILED(hr)) goto done;

    hr = pWriter->WriteSample(streamIndex, pSample);

done:
    if (pSample) pSample->Release();
    if (pBuffer) pBuffer->Release();
    return hr;
}

void RecordLoop(RECT src, int w, int h, int fps)
{
    HDC hdcScreen = GetDC(NULL);
    HDC hdcMem = CreateCompatibleDC(hdcScreen);

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 24;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hbmp = CreateDIBSection(hdcScreen, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ oldBmp = SelectObject(hdcMem, hbmp);

    UINT32 cbImage = w * 3 * ((h + 1) & ~1);
    std::vector<BYTE> frameBuffer(cbImage);

    LONGLONG rtFrameDuration = 10000000 / fps;
    LONGLONG rtStart = 0;

    while (!g.stopRequested.load()) {
        auto start = std::chrono::steady_clock::now();

        if (!g.pauseFlag.load()) {
            BitBlt(hdcMem, 0, 0, w, h, hdcScreen, src.left, src.top, SRCCOPY);

            bool manualDraw = g.overlayExcluded && g.drawMode;
            if (manualDraw) {
                Graphics gfx(hdcMem);
                gfx.SetSmoothingMode(SmoothingModeAntiAlias);
                Pen pen(Color(255, 255, 64, 64), 4.0f);
                pen.SetStartCap(LineCapRound);
                pen.SetEndCap(LineCapRound);
                SolidBrush brush(Color(255, 255, 64, 64));

                std::lock_guard<std::mutex> lock(g.strokeMutex);
                for (const auto& s : g.strokes) {
                    if (s.pts.empty()) continue;
                    if (s.pts.size() == 1) {
                        gfx.FillEllipse(&brush, s.pts[0].x - 2.0f, s.pts[0].y - 2.0f, 4.0f, 4.0f);
                    } else {
                        for (size_t i = 1; i < s.pts.size(); ++i) {
                            gfx.DrawLine(&pen, s.pts[i - 1].x, s.pts[i - 1].y, s.pts[i].x, s.pts[i].y);
                        }
                    }
                }
            }

            BYTE* pSrc = (BYTE*)bits;
            BYTE* pDest = frameBuffer.data();
            int srcStride = ((w * 3 + 3) & ~3);

            for (int y = 0; y < h; ++y) {
                memcpy(pDest, pSrc, w * 3);
                pSrc += srcStride;
                pDest += w * 3;
            }

            HRESULT hr = WriteVideoFrame(g.pWriter, g.streamIndex, frameBuffer.data(), cbImage, rtStart, rtFrameDuration);
            if (FAILED(hr)) {
                g.stopRequested.store(true);
                PostMessageW(g_hwndMain, WM_APP + 1, 0, 0);
                break;
            }

            rtStart += rtFrameDuration;
        }

        auto end = std::chrono::steady_clock::now();
        int elapsed = (int)std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
        int sleepMs = (1000 / fps) - elapsed;
        if (sleepMs > 0) Sleep(sleepMs);
        else Sleep(1);
    }

    SelectObject(hdcMem, oldBmp);
    DeleteObject(hbmp);
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScreen);
}

void StartRecording()
{
    if (g.recording || g.selecting) return;
    if (!g.configured) SetFullScreen();

    RECT src = g.captureRect;
    int w = src.right - src.left;
    int h = src.bottom - src.top;

    if (w < 16 || h < 16) {
        MessageBoxW(g_hwndMain, L"Capture area is too small.", L"VS Recorder", MB_OK | MB_ICONWARNING);
        return;
    }

    w &= ~1; h &= ~1;
    src.right = src.left + w;
    src.bottom = src.top + h;

    g.outputPath = MakeOutputPath();
    g_status = L"Initializing Media Foundation...";
    InvalidateRect(g_hwndMain, NULL, FALSE);

    HRESULT hr = CreateMediaWriter(w, h, g.fps, g.outputPath);
    if (FAILED(hr)) {
        std::wstring err = L"Failed to create video writer.\n\nError code: " + std::to_wstring(hr) + L"\n\n";
        err += L"Make sure Windows Media Foundation is available on your system.";
        MessageBoxW(g_hwndMain, err.c_str(), L"VS Recorder - Error", MB_OK | MB_ICONERROR);
        g_status = L"ERROR: Media Foundation initialization failed!";
        InvalidateRect(g_hwndMain, NULL, FALSE);
        return;
    }

    g.stopRequested.store(false);
    g.pauseFlag.store(false);
    if (g.recordThread.joinable()) g.recordThread.join();

    g.recording = true;
    g.recordThread = std::thread(RecordLoop, src, w, h, g.fps);
    g_status = L"Recording started successfully!";
    UpdateStatus();
}

void StopRecording(bool showSave)
{
    if (!g.recording) return;
    g.stopRequested.store(true);
    if (g.recordThread.joinable()) g.recordThread.join();

    if (g.pWriter) {
        g.pWriter->Finalize();
        g.pWriter->Release();
        g.pWriter = NULL;
    }

    g.recording = false;
    g.pauseFlag.store(false);
    UpdateStatus();

    if (showSave) {
        MessageBoxW(g_hwndMain, (L"Saved successfully:\n" + g.outputPath).c_str(), L"VS Recorder", MB_OK | MB_ICONINFORMATION);
    }
}

void TogglePause()
{
    if (!g.recording) return;
    g.pauseFlag.store(!g.pauseFlag.load());
    UpdateStatus();
}

void ToggleDraw()
{
    if (g.selecting) return;
    if (!g.configured) SetFullScreen();
    g.drawMode = !g.drawMode;
    ShowDrawOverlay();
    UpdateStatus();
}

void CancelSelection()
{
    g.selecting = false;
    if (!g.configured) SetFullScreen();
    else ShowDrawOverlay();
    UpdateStatus();
}

void FinishSelection()
{
    RECT r = NormalizeRect(g_selStart, g_selEnd);
    int w = r.right - r.left;
    int h = r.bottom - r.top;

    if (w < 16 || h < 16) { CancelSelection(); return; }

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > sw) r.right = sw;
    if (r.bottom > sh) r.bottom = sh;

    w = r.right - r.left; h = r.bottom - r.top;
    w &= ~1; h &= ~1;
    if (w < 16 || h < 16) { CancelSelection(); return; }

    r.right = r.left + w; r.bottom = r.top + h;
    g.captureRect = r;
    g.mode = CaptureMode::Region;
    g.configured = true;
    g.selecting = false;
    ShowDrawOverlay();
    UpdateStatus();
}

void ClearStrokes()
{
    std::lock_guard<std::mutex> lock(g.strokeMutex);
    g.strokes.clear();
    if (g_hwndOverlay) InvalidateRect(g_hwndOverlay, NULL, FALSE);
    UpdateStatus();
}

void ShowDrawOverlay()
{
    if (!g_hwndOverlay) return;
    if (g.selecting) {
        SetWindowPos(g_hwndOverlay, HWND_TOPMOST, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), SWP_SHOWWINDOW);
        return;
    }
    if (g.drawMode && g.configured) {
        RECT r = g.captureRect;
        SetWindowPos(g_hwndOverlay, HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_SHOWWINDOW);
    } else {
        ShowWindow(g_hwndOverlay, SW_HIDE);
    }
    InvalidateRect(g_hwndOverlay, NULL, FALSE);
}

void SetFullScreen()
{
    if (g.recording) return;
    int w = GetSystemMetrics(SM_CXSCREEN) & ~1;
    int h = GetSystemMetrics(SM_CYSCREEN) & ~1;
    g.captureRect = { 0, 0, w, h };
    g.mode = CaptureMode::FullScreen;
    g.configured = true;
    ShowDrawOverlay();
    UpdateStatus();
}

void StartSelectRegion()
{
    if (g.recording) return;
    g.selecting = true;
    g.drawMode = false;
    ShowDrawOverlay();
    if (g_hwndOverlay) { SetForegroundWindow(g_hwndOverlay); SetFocus(g_hwndOverlay); }
    UpdateStatus();
}

LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            RECT rc; GetClientRect(hwnd, &rc);
            int w = rc.right, h = rc.bottom;
            if (w > 0 && h > 0) {
                HDC mem = CreateCompatibleDC(ps.hdc);
                HBITMAP bmp = CreateCompatibleBitmap(ps.hdc, w, h);
                HGDIOBJ old = SelectObject(mem, bmp);
                Graphics gfx(mem);
                gfx.SetSmoothingMode(SmoothingModeAntiAlias);
                gfx.FillRectangle(&SolidBrush(Color(255, 1, 2, 3)), 0, 0, w, h);

                if (g.selecting) {
                    FontFamily family(L"Segoe UI");
                    Font font(&family, 22.0f, FontStyleBold);
                    gfx.DrawString(L"Drag to select region. Press Esc to cancel.", -1, &font, PointF(20.0f, 20.0f), &SolidBrush(Color(255, 255, 255, 255)));
                    if (g_selDragging) {
                        RECT r = NormalizeRect(g_selStart, g_selEnd);
                        gfx.DrawRectangle(&Pen(Color(255, 0, 220, 255), 3.0f), r.left, r.top, r.right - r.left, r.bottom - r.top);
                    }
                } else {
                    Pen pen(Color(255, 255, 64, 64), 4.0f);
                    pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound);
                    SolidBrush brush(Color(255, 255, 64, 64));
                    std::lock_guard<std::mutex> lock(g.strokeMutex);
                    for (const auto& s : g.strokes) {
                        if (s.pts.empty()) continue;
                        if (s.pts.size() == 1) gfx.FillEllipse(&brush, s.pts[0].x - 2.0f, s.pts[0].y - 2.0f, 4.0f, 4.0f);
                        else {
                            for (size_t i = 1; i < s.pts.size(); ++i)
                                gfx.DrawLine(&pen, s.pts[i - 1].x, s.pts[i - 1].y, s.pts[i].x, s.pts[i].y);
                        }
                    }
                }
                BitBlt(ps.hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
                SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            int x = (short)LOWORD(lParam), y = (short)HIWORD(lParam);
            if (g.selecting) {
                g_selDragging = true; g_selStart = { x, y }; g_selEnd = { x, y };
                SetCapture(hwnd);
            } else if (g.drawMode) {
                Stroke s;
                POINT pt = { x, y };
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
        case WM_MOUSEMOVE: {
            int x = (short)LOWORD(lParam), y = (short)HIWORD(lParam);
            if (g.selecting && g_selDragging) {
                g_selEnd = { x, y }; InvalidateRect(hwnd, NULL, FALSE);
            } else if (g.drawMode && !g.selecting && (wParam & MK_LBUTTON)) {
                POINT pt = { x, y };
                std::lock_guard<std::mutex> lock(g.strokeMutex);
                if (!g.strokes.empty()) {
                    auto& v = g.strokes.back().pts;
                    if (v.empty() || v.back().x != pt.x || v.back().y != pt.y) {
                        v.push_back(pt);
                        InvalidateRect(hwnd, NULL, FALSE);
                    }
                }
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (g.selecting && g_selDragging) { g_selDragging = false; ReleaseCapture(); FinishSelection(); }
            else if (g.drawMode) { ReleaseCapture(); }
            return 0;
        }
        case WM_KEYDOWN: {
            if (wParam == VK_ESCAPE) {
                if (g.selecting) CancelSelection();
                else ClearStrokes();
                return 0;
            }
            break;
        }
        case WM_DESTROY: return 0;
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

    HWND h = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"VSRecorderOverlay", L"", WS_POPUP, 0, 0, 100, 100, NULL, NULL, g_hInst, NULL);
    SetLayeredWindowAttributes(h, RGB(1, 2, 3), 0, LWA_COLORKEY);
    g.overlayExcluded = TryExcludeFromCapture(h);
    return h;
}

void UpdateStatus()
{
    std::wstring state = g.recording ? (g.pauseFlag.load() ? L"PAUSED" : L"RECORDING") : L"READY";
    std::wstring mode = (g.mode == CaptureMode::FullScreen) ? L"Full Screen" : L"Region";
    int w = g.captureRect.right - g.captureRect.left;
    int h = g.captureRect.bottom - g.captureRect.top;

    g_status = L"State: " + state + L"  |  Mode: " + mode + L"  |  Size: " + std::to_wstring(w) + L"x" + std::to_wstring(h) +
               L"  |  Draw: " + std::wstring(g.drawMode ? L"ON" : L"OFF") +
               L"\nHotkeys: Ctrl+Shift+R (Rec) | P (Pause) | D (Draw) | S (Stop)";
    if (g.recording && !g.outputPath.empty()) g_status += L"\nFile: " + g.outputPath;

    if (g_hwndMain) {
        SetDlgItemTextW(g_hwndMain, IDC_BTN_PAUSE, g.pauseFlag.load() ? L"Resume" : L"Pause");
        InvalidateRect(g_hwndMain, NULL, FALSE);
    }
}

void DrawButton(LPDRAWITEMSTRUCT dis)
{
    int w = dis->rcItem.right - dis->rcItem.left;
    int h = dis->rcItem.bottom - dis->rcItem.top;
    if (w <= 0 || h <= 0) return;

    wchar_t text[128] = {};
    GetWindowTextW(dis->hwndItem, text, 127);

    HDC hdc = dis->hDC;
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);

    Graphics gfx(mem);
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);

    Color c1, c2;
    switch (dis->CtlID) {
        case IDC_BTN_RECORD: c1 = Color(255, 244, 87, 87); c2 = Color(255, 185, 28, 28); break;
        case IDC_BTN_PAUSE: c1 = Color(255, 251, 191, 36); c2 = Color(255, 217, 119, 6); break;
        case IDC_BTN_DRAW: c1 = Color(255, 167, 139, 250); c2 = Color(255, 124, 58, 237); break;
        case IDC_BTN_STOP: c1 = Color(255, 148, 163, 184); c2 = Color(255, 71, 85, 105); break;
        case IDC_BTN_FULLSCREEN: c1 = Color(255, 56, 189, 248); c2 = Color(255, 2, 132, 199); break;
        default: c1 = Color(255, 52, 211, 153); c2 = Color(255, 5, 150, 105); break;
    }

    if (dis->itemState & ODS_SELECTED) { std::swap(c1, c2); }

    gfx.FillRectangle(&LinearGradientBrush(Rect(0, 0, w, h), c1, c2, LinearGradientModeVertical), 0, 0, w, h);
    gfx.DrawRectangle(&Pen(Color(255, 255, 255, 255), 2.0f), 1.0f, 1.0f, w - 2.0f, h - 2.0f);

    FontFamily family(L"Segoe UI");
    Font font(&family, 16.0f, FontStyleBold);
    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentCenter);
    gfx.DrawString(text, -1, &font, RectF(0.0f, 0.0f, (REAL)w, (REAL)h), &sf, &SolidBrush(Color(255, 255, 255, 255)));

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem);
}

void DrawMain(HWND hwnd)
{
    PAINTSTRUCT ps;
    BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int w = rc.right, h = rc.bottom;

    HDC mem = CreateCompatibleDC(ps.hdc);
    HBITMAP bmp = CreateCompatibleBitmap(ps.hdc, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);

    Graphics gfx(mem);
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);
    gfx.FillRectangle(&LinearGradientBrush(Rect(0, 0, w, h), Color(255, 25, 28, 50), Color(255, 59, 88, 156), LinearGradientModeVertical), 0, 0, w, h);

    FontFamily family(L"Segoe UI");
    gfx.DrawString(L"VS Recorder", -1, &Font(&family, 28.0f, FontStyleBold), PointF(18.0f, 12.0f), &SolidBrush(Color(255, 255, 255, 255)));

    StringFormat fmt;
    fmt.SetTrimming(StringTrimmingEllipsisCharacter);
    gfx.DrawString(g_status.c_str(), -1, &Font(&family, 15.0f), RectF(18.0f, 158.0f, (REAL)(w - 36), 80.0f), &fmt, &SolidBrush(Color(255, 220, 230, 255)));

    BitBlt(ps.hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

void CreateButtons(HWND hwnd)
{
    const wchar_t* labels[] = { L"Record", L"Pause", L"Draw", L"Stop", L"Full Screen", L"Select Region" };
    int ids[] = { IDC_BTN_RECORD, IDC_BTN_PAUSE, IDC_BTN_DRAW, IDC_BTN_STOP, IDC_BTN_FULLSCREEN, IDC_BTN_REGION };
    int x = 12, y = 76, gap = 12, bw = 150, bh = 64;

    for (int i = 0; i < 6; ++i) {
        HWND btn = CreateWindowExW(0, L"BUTTON", labels[i], WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            x + i * (bw + gap), y, bw, bh, hwnd, (HMENU)(INT_PTR)ids[i], g_hInst, NULL);
        SendMessageW(btn, WM_SETFONT, (WPARAM)g_font, TRUE);
    }
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
        case WM_CREATE: {
            g_font = CreateFontW(24, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
            CreateButtons(hwnd);
            RegisterHotKey(hwnd, HOT_RECORD, MOD_CONTROL | MOD_SHIFT, 'R');
            RegisterHotKey(hwnd, HOT_PAUSE, MOD_CONTROL | MOD_SHIFT, 'P');
            RegisterHotKey(hwnd, HOT_DRAW, MOD_CONTROL | MOD_SHIFT, 'D');
            RegisterHotKey(hwnd, HOT_STOP, MOD_CONTROL | MOD_SHIFT, 'S');
            UpdateStatus();
            return 0;
        }
        case WM_COMMAND: {
            switch (LOWORD(wParam)) {
                case IDC_BTN_RECORD: Beep(600, 100); StartRecording(); return 0;
                case IDC_BTN_PAUSE: Beep(600, 100); TogglePause(); return 0;
                case IDC_BTN_DRAW: Beep(600, 100); ToggleDraw(); return 0;
                case IDC_BTN_STOP: Beep(600, 100); StopRecording(true); return 0;
                case IDC_BTN_FULLSCREEN: Beep(600, 100); SetFullScreen(); return 0;
                case IDC_BTN_REGION: Beep(600, 100); StartSelectRegion(); return 0;
            }
            break;
        }
        case WM_HOTKEY: {
            switch (wParam) {
                case HOT_RECORD: Beep(600, 100); StartRecording(); return 0;
                case HOT_PAUSE: Beep(600, 100); TogglePause(); return 0;
                case HOT_DRAW: Beep(600, 100); ToggleDraw(); return 0;
                case HOT_STOP: Beep(600, 100); StopRecording(true); return 0;
            }
            break;
        }
        case WM_MEASUREITEM: {
            LPMEASUREITEMSTRUCT mis = (LPMEASUREITEMSTRUCT)lParam;
            mis->itemWidth = 150; mis->itemHeight = 64;
            return TRUE;
        }
        case WM_DRAWITEM: {
            DrawButton((LPDRAWITEMSTRUCT)lParam);
            return TRUE;
        }
        case WM_PAINT: {
            DrawMain(hwnd);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_APP + 1: {
            StopRecording(false);
            return 0;
        }
        case WM_DESTROY: {
            UnregisterHotKey(hwnd, HOT_RECORD); UnregisterHotKey(hwnd, HOT_PAUSE);
            UnregisterHotKey(hwnd, HOT_DRAW); UnregisterHotKey(hwnd, HOT_STOP);
            StopRecording(false);
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow)
{
    (void)hPrevInstance; (void)lpCmdLine;
    g_hInst = hInstance;
    SetProcessDPIAware();

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    MFStartup(MF_VERSION);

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

    g_hwndMain = CreateWindowExW(WS_EX_APPWINDOW, L"VSRecorderMain", L"VS Recorder", style, sx, sy, ww, wh, NULL, NULL, hInstance, NULL);
    TryExcludeFromCapture(g_hwndMain);
    g_hwndOverlay = CreateOverlayWindow();

    int sw = GetSystemMetrics(SM_CXSCREEN) & ~1;
    int sh = GetSystemMetrics(SM_CYSCREEN) & ~1;
    g.captureRect = { 0, 0, sw, sh };
    g.mode = CaptureMode::FullScreen;
    g.configured = false;

    ShowWindow(g_hwndMain, nCmdShow);
    UpdateWindow(g_hwndMain);

    int ans = MessageBoxW(g_hwndMain, L"First-time capture mode:\n\nYES = Full Screen\nNO = Select Region", L"VS Recorder", MB_YESNO | MB_ICONQUESTION);
    if (ans == IDYES) {
        g.configured = true;
        UpdateStatus();
    } else {
        StartSelectRegion();
    }

    MSG msg = {};
    while (GetMessageW(&msg, 0, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(gdipToken);
    MFShutdown();
    CoUninitialize();
    return (int)msg.wParam;
}
