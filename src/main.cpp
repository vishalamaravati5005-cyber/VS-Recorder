
#define UNICODE
#define _UNICODE
#define _WIN32_WINNT 0x0601
#define WINVER 0x0601
#define NOMINMAX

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
#include <cstdio>
#include <cstdint>

#pragma comment(lib,"mf.lib")
#pragma comment(lib,"mfplat.lib")
#pragma comment(lib,"mfreadwrite.lib")
#pragma comment(lib,"mfuuid.lib")
#pragma comment(lib,"gdiplus.lib")
#pragma comment(lib,"user32.lib")
#pragma comment(lib,"gdi32.lib")
#pragma comment(lib,"ole32.lib")
#pragma comment(lib,"shell32.lib")

using namespace Gdiplus;

#define BTN_REC    101
#define BTN_PAUSE  102
#define BTN_DRAW   103
#define BTN_STOP   104
#define BTN_FULL   105
#define BTN_REGION 106

#define HK_REC     201
#define HK_PAUSE   202
#define HK_DRAW    203
#define HK_STOP    204

#define WM_REC_STARTED (WM_APP+1)
#define WM_REC_FAILED  (WM_APP+2)
#define WM_REC_STOPPED (WM_APP+3)

static const int   FPS       = 20;
static const COLORREF KEYCLR = RGB(1,2,3);
static const int   PEN_W     = 4;

enum class Mode { Full, Region };
struct Stroke { std::vector<POINT> pts; };

struct State
{
    bool  configured = false;
    bool  selecting  = false;
    bool  drawMode   = false;

    std::atomic<bool> recording{false};
    std::atomic<bool> paused{false};
    std::atomic<bool> stopReq{false};
    std::atomic<long> recHr{0};
    std::atomic<bool> fileOk{false};

    Mode  mode = Mode::Full;
    RECT  rc{0,0,800,600};

    std::vector<Stroke> strokes;
    std::mutex mtx;

    std::thread th;
    std::wstring out;
};

static State g;
static HINSTANCE hInst = NULL;
static HWND hMain = NULL, hOvl = NULL;
static HFONT hFont = NULL;
static std::wstring status = L"Starting...";
static bool  selDrag = false;
static POINT selA{0,0}, selB{0,0};
static bool  mfReady = false;

void UpdateStatus();
void ShowOverlay();
void SetFull();
void StartSelect();
void ClearStrokes();
void StopRec(bool msg);
LRESULT CALLBACK OvlProc(HWND,UINT,WPARAM,LPARAM);

/* ---------- helpers ---------- */
static std::wstring HrText(HRESULT hr)
{
    wchar_t b[64]; swprintf_s(b, L"0x%08X", (unsigned)hr);
    std::wstring s = b;
    switch (hr) {
        case MF_E_INVALIDMEDIATYPE:        s += L" (MF_E_INVALIDMEDIATYPE)"; break;
        case MF_E_TRANSFORM_TYPE_NOT_SET:  s += L" (MF_E_TRANSFORM_TYPE_NOT_SET)"; break;
        case MF_E_TOPO_CODEC_NOT_FOUND:    s += L" (no encoder found)"; break;
        case E_OUTOFMEMORY:                s += L" (out of memory)"; break;
        case MF_E_NOT_FOUND:               s += L" (MF_E_NOT_FOUND)"; break;
        case REGDB_E_CLASSNOTREG:          s += L" (component not registered)"; break;
        default: break;
    }
    return s;
}

static std::wstring ModuleDir()
{
    wchar_t p[MAX_PATH] = {};
    GetModuleFileNameW(NULL, p, MAX_PATH);
    std::wstring s = p;
    size_t k = s.find_last_of(L"\\/");
    return (k == std::wstring::npos) ? L"." : s.substr(0, k);
}

static std::wstring OutPath(const wchar_t* ext)
{
    SYSTEMTIME t; GetLocalTime(&t);
    wchar_t b[160];
    swprintf_s(b, L"VSRecorder_%04d%02d%02d_%02d%02d%02d.%s",
               t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond, ext);
    return ModuleDir() + L"\\" + b;
}

static RECT NormRect(POINT a, POINT b)
{
    RECT r;
    r.left   = std::min(a.x,b.x);
    r.top    = std::min(a.y,b.y);
    r.right  = std::max(a.x,b.x);
    r.bottom = std::max(a.y,b.y);
    return r;
}

static void ExcludeFromCapture(HWND h)
{
    typedef BOOL (WINAPI *Fn)(HWND, DWORD);
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (!u) return;
    Fn f = (Fn)GetProcAddress(u, "SetWindowDisplayAffinity");
    if (f) f(h, 0x11); /* WDA_EXCLUDEFROMCAPTURE */
}

static bool FileHasData(const std::wstring& p)
{
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a)) return false;
    return (a.nFileSizeHigh > 0) || (a.nFileSizeLow > 1024);
}

/* ---------- BGRx (top-down) -> NV12 ---------- */
static void BGRxToNV12(const BYTE* src, int stride, int w, int h, BYTE* nv)
{
    BYTE* Y  = nv;
    BYTE* UV = nv + (size_t)w * h;

    for (int y = 0; y < h; ++y) {
        const BYTE* s = src + (size_t)y * stride;
        BYTE* yy = Y + (size_t)y * w;
        for (int x = 0; x < w; ++x) {
            int b = s[0], gg = s[1], r = s[2];
            yy[x] = (BYTE)(((66*r + 129*gg + 25*b + 128) >> 8) + 16);
            s += 4;
        }
    }
    for (int y = 0; y < h; y += 2) {
        const BYTE* s0 = src + (size_t)y * stride;
        const BYTE* s1 = src + (size_t)(y+1) * stride;
        BYTE* uv = UV + (size_t)(y/2) * w;
        for (int x = 0; x < w; x += 2) {
            int b  = (s0[0] + s0[4] + s1[0] + s1[4]) >> 2;
            int gg = (s0[1] + s0[5] + s1[1] + s1[5]) >> 2;
            int r  = (s0[2] + s0[6] + s1[2] + s1[6]) >> 2;
            uv[x]   = (BYTE)(((-38*r - 74*gg + 112*b + 128) >> 8) + 128);
            uv[x+1] = (BYTE)(((112*r - 94*gg -  18*b + 128) >> 8) + 128);
            s0 += 8; s1 += 8;
        }
    }
}

/* ---------- strokes (screen coordinates) ---------- */
static void PaintStrokes(HDC hdc, int originX, int originY)
{
    Graphics gfx(hdc);
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);
    gfx.TranslateTransform((REAL)-originX, (REAL)-originY);

    Pen pen(Color(255,255,40,40), (REAL)PEN_W);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    pen.SetLineJoin(LineJoinRound);
    SolidBrush dot(Color(255,255,40,40));

    std::lock_guard<std::mutex> lk(g.mtx);
    for (const Stroke& s : g.strokes) {
        if (s.pts.empty()) continue;
        if (s.pts.size() == 1) {
            gfx.FillEllipse(&dot, s.pts[0].x - PEN_W/2.0f, s.pts[0].y - PEN_W/2.0f,
                            (REAL)PEN_W, (REAL)PEN_W);
        } else {
            for (size_t i = 1; i < s.pts.size(); ++i)
                gfx.DrawLine(&pen, s.pts[i-1].x, s.pts[i-1].y, s.pts[i].x, s.pts[i].y);
        }
    }
}

/* ---------- Media Foundation writer ---------- */
static HRESULT OpenWriter(int w, int h, const std::wstring& file,
                          IMFSinkWriter** ppW, DWORD* pStream, bool useWmv)
{
    IMFSinkWriter* wr = NULL;
    IMFAttributes* at = NULL;
    IMFMediaType* outT = NULL;
    IMFMediaType* inT  = NULL;
    HRESULT hr;

    hr = MFCreateAttributes(&at, 2);
    if (FAILED(hr)) return hr;
    at->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    at->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);

    hr = MFCreateSinkWriterFromURL(file.c_str(), NULL, at, &wr);
    at->Release();
    if (FAILED(hr)) return hr;

    UINT32 br = (UINT32)std::min<UINT64>(20000000ULL,
                 std::max<UINT64>(1500000ULL, (UINT64)w * h * FPS / 6));

    hr = MFCreateMediaType(&outT);
    if (FAILED(hr)) goto fail;
    outT->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outT->SetGUID(MF_MT_SUBTYPE, useWmv ? MFVideoFormat_WMV3 : MFVideoFormat_H264);
    outT->SetUINT32(MF_MT_AVG_BITRATE, br);
    outT->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(outT, MF_MT_FRAME_SIZE, (UINT32)w, (UINT32)h);
    MFSetAttributeRatio(outT, MF_MT_FRAME_RATE, FPS, 1);
    MFSetAttributeRatio(outT, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    hr = wr->AddStream(outT, pStream);
    if (FAILED(hr)) goto fail;

    /* INPUT must be UNCOMPRESSED. NV12 is accepted by every Windows encoder. */
    hr = MFCreateMediaType(&inT);
    if (FAILED(hr)) goto fail;
    inT->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inT->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    inT->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(inT, MF_MT_FRAME_SIZE, (UINT32)w, (UINT32)h);
    MFSetAttributeRatio(inT, MF_MT_FRAME_RATE, FPS, 1);
    MFSetAttributeRatio(inT, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    hr = wr->SetInputMediaType(*pStream, inT, NULL);
    if (FAILED(hr)) goto fail;

    hr = wr->BeginWriting();
    if (FAILED(hr)) goto fail;

    outT->Release(); inT->Release();
    *ppW = wr;
    return S_OK;

fail:
    if (outT) outT->Release();
    if (inT)  inT->Release();
    wr->Release();
    return hr;
}

/* ---------- recording thread (owns COM + writer) ---------- */
static void RecThread(RECT src, int w, int h, std::wstring file)
{
    HRESULT hrCo = CoInitializeEx(NULL, COINIT_MULTITHREADED);

    IMFSinkWriter* wr = NULL;
    DWORD stream = 0;
    bool wmv = false;
    HRESULT hr = S_OK;

    if (!mfReady) hr = MF_E_NOT_INITIALIZED;

    if (SUCCEEDED(hr)) {
        hr = OpenWriter(w, h, file, &wr, &stream, false);
        if (FAILED(hr)) {
            std::wstring wmvFile = file.substr(0, file.size()-4) + L".wmv";
            HRESULT hr2 = OpenWriter(w, h, wmvFile, &wr, &stream, true);
            if (SUCCEEDED(hr2)) { hr = S_OK; wmv = true; g.out = wmvFile; }
            else                { hr = hr; }
        }
    }

    if (FAILED(hr)) {
        g.recHr.store((long)hr);
        PostMessageW(hMain, WM_REC_FAILED, 0, 0);
        if (SUCCEEDED(hrCo)) CoUninitialize();
        return;
    }

    HDC hdcScr = GetDC(NULL);
    HDC hdcMem = CreateCompatibleDC(hdcScr);

    BITMAPINFO bi{};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = w;
    bi.bmiHeader.biHeight      = -h;          /* top-down */
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;          /* GDI+ needs 32bpp */
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = NULL;
    HBITMAP dib = CreateDIBSection(hdcScr, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = SelectObject(hdcMem, dib);

    const size_t nvSize = (size_t)w * h * 3 / 2;
    std::vector<BYTE> nv(nvSize);

    const LONGLONG dur = 10000000LL / FPS;
    LONGLONG t = 0;
    const DWORD frameMs = 1000 / FPS;

    PostMessageW(hMain, WM_REC_STARTED, 0, 0);

    LARGE_INTEGER freq, next;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&next);
    const LONGLONG step = freq.QuadPart / FPS;

    while (!g.stopReq.load())
    {
        if (!g.paused.load() && dib && bits)
        {
            BitBlt(hdcMem, 0, 0, w, h, hdcScr, src.left, src.top, SRCCOPY);

            /* always composite annotations into the encoded frame */
            PaintStrokes(hdcMem, src.left, src.top);

            BGRxToNV12((const BYTE*)bits, w*4, w, h, nv.data());

            IMFMediaBuffer* buf = NULL;
            IMFSample* smp = NULL;
            BYTE* dst = NULL;

            hr = MFCreateMemoryBuffer((DWORD)nvSize, &buf);
            if (SUCCEEDED(hr)) hr = buf->Lock(&dst, NULL, NULL);
            if (SUCCEEDED(hr)) {
                memcpy(dst, nv.data(), nvSize);
                buf->Unlock();
                hr = buf->SetCurrentLength((DWORD)nvSize);
            }
            if (SUCCEEDED(hr)) hr = MFCreateSample(&smp);
            if (SUCCEEDED(hr)) hr = smp->AddBuffer(buf);
            if (SUCCEEDED(hr)) hr = smp->SetSampleTime(t);
            if (SUCCEEDED(hr)) hr = smp->SetSampleDuration(dur);
            if (SUCCEEDED(hr)) hr = wr->WriteSample(stream, smp);

            if (smp) smp->Release();
            if (buf) buf->Release();

            if (FAILED(hr)) { g.recHr.store((long)hr); break; }
            t += dur;
        }

        next.QuadPart += step;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        LONGLONG waitMs = (next.QuadPart - now.QuadPart) * 1000 / freq.QuadPart;
        if (waitMs > 0) Sleep((DWORD)std::min<LONGLONG>(waitMs, frameMs));
        else { QueryPerformanceCounter(&next); Sleep(1); }
    }

    HRESULT hrFin = wr->Finalize();
    wr->Release();

    if (dib) { SelectObject(hdcMem, old); DeleteObject(dib); }
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScr);

    if (SUCCEEDED(hr)) hr = hrFin;
    g.recHr.store((long)hr);
    g.fileOk.store(FileHasData(g.out));

    PostMessageW(hMain, WM_REC_STOPPED, 0, 0);
    if (SUCCEEDED(hrCo)) CoUninitialize();
}

/* ---------- actions ---------- */
static void StartRec()
{
    if (g.recording.load() || g.selecting) return;
    if (!g.configured) SetFull();

    RECT src = g.rc;
    int w = (src.right - src.left) & ~1;
    int h = (src.bottom - src.top) & ~1;
    if (w < 32 || h < 32) {
        MessageBoxW(hMain, L"Capture area is too small (min 32x32).", L"VS Recorder", MB_OK|MB_ICONWARNING);
        return;
    }
    src.right = src.left + w;
    src.bottom = src.top + h;

    if (!mfReady) {
        MessageBoxW(hMain,
            L"Windows Media Foundation is not available on this PC.\n\n"
            L"On Windows 'N' editions install the Media Feature Pack.",
            L"VS Recorder", MB_OK|MB_ICONERROR);
        return;
    }

    g.out = OutPath(L"mp4");
    g.stopReq.store(false);
    g.paused.store(false);
    g.recHr.store(0);
    g.fileOk.store(false);

    if (g.th.joinable()) g.th.join();

    g.recording.store(true);
    status = L"Starting encoder...";
    InvalidateRect(hMain, NULL, FALSE);

    g.th = std::thread(RecThread, src, w, h, g.out);
}

static void StopRec(bool showMsg)
{
    if (!g.recording.load()) return;
    g.stopReq.store(true);
    if (g.th.joinable()) g.th.join();
    g.recording.store(false);
    g.paused.store(false);
    UpdateStatus();

    if (showMsg) {
        HRESULT hr = (HRESULT)g.recHr.load();
        if (g.fileOk.load()) {
            MessageBoxW(hMain, (L"Saved:\n" + g.out).c_str(), L"VS Recorder", MB_OK|MB_ICONINFORMATION);
        } else {
            std::wstring m = L"Recording did not produce a valid file.\n\nHRESULT: " + HrText(hr);
            MessageBoxW(hMain, m.c_str(), L"VS Recorder", MB_OK|MB_ICONERROR);
        }
    }
}

static void TogglePause()
{
    if (!g.recording.load()) return;
    g.paused.store(!g.paused.load());
    UpdateStatus();
}

static void ToggleDraw()
{
    if (g.selecting) return;
    if (!g.configured) SetFull();
    g.drawMode = !g.drawMode;
    ShowOverlay();
    UpdateStatus();
}

static void ClearStrokes()
{
    { std::lock_guard<std::mutex> lk(g.mtx); g.strokes.clear(); }
    if (hOvl) { InvalidateRect(hOvl, NULL, FALSE); UpdateWindow(hOvl); }
}

static void CancelSelect()
{
    g.selecting = false;
    if (!g.configured) SetFull(); else ShowOverlay();
    UpdateStatus();
}

static void FinishSelect()
{
    RECT r = NormRect(selA, selB);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    r.left = std::max(0L, r.left); r.top = std::max(0L, r.top);
    r.right = std::min((LONG)sw, r.right); r.bottom = std::min((LONG)sh, r.bottom);

    int w = (r.right - r.left) & ~1;
    int h = (r.bottom - r.top) & ~1;
    if (w < 32 || h < 32) { CancelSelect(); return; }

    r.right = r.left + w; r.bottom = r.top + h;
    g.rc = r;
    g.mode = Mode::Region;
    g.configured = true;
    g.selecting = false;
    ShowOverlay();
    UpdateStatus();
}

static void SetFull()
{
    if (g.recording.load()) return;
    int w = GetSystemMetrics(SM_CXSCREEN) & ~1;
    int h = GetSystemMetrics(SM_CYSCREEN) & ~1;
    g.rc = {0,0,w,h};
    g.mode = Mode::Full;
    g.configured = true;
    ShowOverlay();
    UpdateStatus();
}

static void StartSelect()
{
    if (g.recording.load()) return;
    g.selecting = true;
    g.drawMode = false;
    ShowOverlay();
    if (hOvl) { SetForegroundWindow(hOvl); SetFocus(hOvl); }
    UpdateStatus();
}

/* ---------- overlay z-order: control panel stays clickable ---------- */
static void ShowOverlay()
{
    if (!hOvl) return;

    if (g.selecting) {
        SetWindowPos(hOvl, HWND_TOPMOST, 0, 0,
                     GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
                     SWP_SHOWWINDOW);
        InvalidateRect(hOvl, NULL, FALSE);
        UpdateWindow(hOvl);
        return;
    }

    if (g.drawMode && g.configured) {
        RECT r = g.rc;
        SetWindowPos(hOvl, HWND_TOPMOST, r.left, r.top,
                     r.right-r.left, r.bottom-r.top, SWP_SHOWWINDOW);
        /* keep the buttons ABOVE the overlay so they always work */
        SetWindowPos(hMain, HWND_TOPMOST, 0,0,0,0,
                     SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        InvalidateRect(hOvl, NULL, FALSE);
        UpdateWindow(hOvl);
    } else {
        ShowWindow(hOvl, SW_HIDE);
    }
}

/* ---------- overlay window ---------- */
LRESULT CALLBACK OvlProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m)
    {
    case WM_ERASEBKGND: return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        RECT cr; GetClientRect(h, &cr);
        int w = cr.right, hh = cr.bottom;
        if (w > 0 && hh > 0) {
            HDC mem = CreateCompatibleDC(ps.hdc);
            HBITMAP bmp = CreateCompatibleBitmap(ps.hdc, w, hh);
            HGDIOBJ o = SelectObject(mem, bmp);
            {
                Graphics gfx(mem);
                gfx.SetSmoothingMode(SmoothingModeAntiAlias);
                SolidBrush key(Color(255,1,2,3));
                gfx.FillRectangle(&key, 0, 0, w, hh);

                if (g.selecting) {
                    FontFamily fam(L"Segoe UI");
                    Font f(&fam, 22.0f, FontStyleBold);
                    SolidBrush wht(Color(255,255,255,255));
                    gfx.DrawString(L"Drag to select the recording area.  Esc = cancel.",
                                   -1, &f, PointF(24.0f,24.0f), &wht);
                    if (selDrag) {
                        RECT r = NormRect(selA, selB);
                        Pen p(Color(255,0,220,255), 3.0f);
                        gfx.DrawRectangle(&p, r.left, r.top, r.right-r.left, r.bottom-r.top);
                    }
                } else if (g.drawMode) {
                    RECT wr; GetWindowRect(h, &wr);
                    PaintStrokes(mem, wr.left, wr.top);
                }
            }
            BitBlt(ps.hdc, 0,0,w,hh, mem, 0,0, SRCCOPY);
            SelectObject(mem, o); DeleteObject(bmp); DeleteDC(mem);
        }
        EndPaint(h, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        if (g.selecting) {
            selDrag = true; selA = {x,y}; selB = {x,y};
            SetCapture(h);
        } else if (g.drawMode) {
            POINT p{x,y}; ClientToScreen(h, &p);
            Stroke s; s.pts.push_back(p);
            { std::lock_guard<std::mutex> lk(g.mtx); g.strokes.push_back(s); }
            SetCapture(h);
            InvalidateRect(h, NULL, FALSE); UpdateWindow(h);
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        if (g.selecting && selDrag) {
            selB = {x,y};
            InvalidateRect(h, NULL, FALSE); UpdateWindow(h);
        } else if (g.drawMode && (wp & MK_LBUTTON)) {
            POINT p{x,y}; ClientToScreen(h, &p);
            bool added = false;
            {
                std::lock_guard<std::mutex> lk(g.mtx);
                if (!g.strokes.empty()) {
                    auto& v = g.strokes.back().pts;
                    if (v.empty() || v.back().x != p.x || v.back().y != p.y) { v.push_back(p); added = true; }
                }
            }
            if (added) { InvalidateRect(h, NULL, FALSE); UpdateWindow(h); }
        }
        return 0;
    }

    case WM_LBUTTONUP:
        if (g.selecting && selDrag) { selDrag = false; ReleaseCapture(); FinishSelect(); }
        else if (g.drawMode) ReleaseCapture();
        return 0;

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { if (g.selecting) CancelSelect(); else ClearStrokes(); return 0; }
        break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static HWND MakeOverlay()
{
    WNDCLASSW wc{};
    wc.lpfnWndProc   = OvlProc;
    wc.hInstance     = hInst;
    wc.lpszClassName = L"VSOvl";
    wc.hCursor       = LoadCursorW(NULL, IDC_CROSS);
    RegisterClassW(&wc);

    HWND h = CreateWindowExW(
        WS_EX_LAYERED|WS_EX_TOPMOST|WS_EX_TOOLWINDOW,
        L"VSOvl", L"", WS_POPUP, 0,0,100,100, NULL,NULL,hInst,NULL);

    SetLayeredWindowAttributes(h, KEYCLR, 0, LWA_COLORKEY);
    return h;
}

/* ---------- main UI ---------- */
static void UpdateStatus()
{
    std::wstring st = g.recording.load() ? (g.paused.load() ? L"PAUSED" : L"RECORDING") : L"READY";
    std::wstring md = (g.mode == Mode::Full) ? L"Full Screen" : L"Region";
    int w = g.rc.right-g.rc.left, h = g.rc.bottom-g.rc.top;

    status = L"State: " + st + L"   Mode: " + md +
             L"   Size: " + std::to_wstring(w) + L"x" + std::to_wstring(h) +
             L"   Draw: " + (g.drawMode ? L"ON" : L"OFF") +
             L"   FPS: " + std::to_wstring(FPS) +
             L"\nCtrl+Shift+R Record | P Pause | D Draw | S Stop | Esc clear drawings" +
             L"\nEngine: Windows Media Foundation (H.264 / NV12)";
    if (g.recording.load() && !g.out.empty()) status += L"\nFile: " + g.out;

    if (hMain) {
        SetDlgItemTextW(hMain, BTN_PAUSE, g.paused.load() ? L"Resume" : L"Pause");
        InvalidateRect(hMain, NULL, FALSE);
    }
}

static void DrawBtn(LPDRAWITEMSTRUCT di)
{
    int w = di->rcItem.right - di->rcItem.left;
    int h = di->rcItem.bottom - di->rcItem.top;
    if (w <= 0 || h <= 0) return;

    wchar_t txt[128] = {};
    GetWindowTextW(di->hwndItem, txt, 127);

    HDC mem = CreateCompatibleDC(di->hDC);
    HBITMAP bmp = CreateCompatibleBitmap(di->hDC, w, h);
    HGDIOBJ o = SelectObject(mem, bmp);
    {
        Graphics gfx(mem);
        gfx.SetSmoothingMode(SmoothingModeAntiAlias);
        Color a, b;
        switch (di->CtlID) {
            case BTN_REC:   a=Color(255,244,87,87);  b=Color(255,185,28,28);  break;
            case BTN_PAUSE: a=Color(255,251,191,36); b=Color(255,217,119,6);  break;
            case BTN_DRAW:  a=Color(255,167,139,250);b=Color(255,124,58,237); break;
            case BTN_STOP:  a=Color(255,148,163,184);b=Color(255,71,85,105);  break;
            case BTN_FULL:  a=Color(255,56,189,248); b=Color(255,2,132,199);  break;
            default:        a=Color(255,52,211,153); b=Color(255,5,150,105);  break;
        }
        if (di->itemState & ODS_SELECTED) std::swap(a,b);

        LinearGradientBrush lg(Rect(0,0,w,h), a, b, LinearGradientModeVertical);
        gfx.FillRectangle(&lg, 0,0,w,h);
        Pen bd(Color(255,255,255,255), 2.0f);
        gfx.DrawRectangle(&bd, 1.0f,1.0f, w-2.0f, h-2.0f);

        FontFamily fam(L"Segoe UI");
        Font f(&fam, 16.0f, FontStyleBold);
        SolidBrush wht(Color(255,255,255,255));
        StringFormat sf;
        sf.SetAlignment(StringAlignmentCenter);
        sf.SetLineAlignment(StringAlignmentCenter);
        RectF rr(0.0f,0.0f,(REAL)w,(REAL)h);
        gfx.DrawString(txt, -1, &f, rr, &sf, &wht);
    }
    BitBlt(di->hDC, 0,0,w,h, mem, 0,0, SRCCOPY);
    SelectObject(mem, o); DeleteObject(bmp); DeleteDC(mem);
}

static void DrawMain(HWND h)
{
    PAINTSTRUCT ps; BeginPaint(h, &ps);
    RECT cr; GetClientRect(h, &cr);
    int w = cr.right, hh = cr.bottom;

    HDC mem = CreateCompatibleDC(ps.hdc);
    HBITMAP bmp = CreateCompatibleBitmap(ps.hdc, w, hh);
    HGDIOBJ o = SelectObject(mem, bmp);
    {
        Graphics gfx(mem);
        gfx.SetSmoothingMode(SmoothingModeAntiAlias);
        gfx.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
        LinearGradientBrush bg(Rect(0,0,w,hh), Color(255,25,28,50), Color(255,59,88,156), LinearGradientModeVertical);
        gfx.FillRectangle(&bg, 0,0,w,hh);

        FontFamily fam(L"Segoe UI");
        Font title(&fam, 26.0f, FontStyleBold);
        SolidBrush wht(Color(255,255,255,255));
        gfx.DrawString(L"VS Recorder", -1, &title, PointF(16.0f,10.0f), &wht);

        Font sf(&fam, 13.0f, FontStyleRegular);
        SolidBrush sub(Color(255,225,235,255));
        StringFormat fmt;
        fmt.SetTrimming(StringTrimmingEllipsisCharacter);
        RectF box(16.0f, 152.0f, (REAL)(w-32), 90.0f);
        gfx.DrawString(status.c_str(), -1, &sf, box, &fmt, &sub);
    }
    BitBlt(ps.hdc, 0,0,w,hh, mem, 0,0, SRCCOPY);
    SelectObject(mem, o); DeleteObject(bmp); DeleteDC(mem);
    EndPaint(h, &ps);
}

static void MakeButtons(HWND h)
{
    const wchar_t* lbl[] = {L"Record",L"Pause",L"Draw",L"Stop",L"Full Screen",L"Select Region"};
    int ids[] = {BTN_REC,BTN_PAUSE,BTN_DRAW,BTN_STOP,BTN_FULL,BTN_REGION};
    const int x0=12, y0=72, gap=12, bw=152, bh=64;
    for (int i=0;i<6;++i) {
        HWND b = CreateWindowExW(0, L"BUTTON", lbl[i],
            WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,
            x0+i*(bw+gap), y0, bw, bh, h, (HMENU)(INT_PTR)ids[i], hInst, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)hFont, TRUE);
    }
}

LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m)
    {
    case WM_CREATE:
        hFont = CreateFontW(22,0,0,0,FW_BOLD,0,0,0,DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,
                            ANTIALIASED_QUALITY,DEFAULT_PITCH|FF_DONTCARE,L"Segoe UI");
        MakeButtons(h);
        RegisterHotKey(h, HK_REC,   MOD_CONTROL|MOD_SHIFT, 'R');
        RegisterHotKey(h, HK_PAUSE, MOD_CONTROL|MOD_SHIFT, 'P');
        RegisterHotKey(h, HK_DRAW,  MOD_CONTROL|MOD_SHIFT, 'D');
        RegisterHotKey(h, HK_STOP,  MOD_CONTROL|MOD_SHIFT, 'S');
        UpdateStatus();
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
            case BTN_REC:    StartRec();      return 0;
            case BTN_PAUSE:  TogglePause();   return 0;
            case BTN_DRAW:   ToggleDraw();    return 0;
            case BTN_STOP:   StopRec(true);   return 0;
            case BTN_FULL:   SetFull();       return 0;
            case BTN_REGION: StartSelect();   return 0;
        }
        break;

    case WM_HOTKEY:
        switch (wp) {
            case HK_REC:   StartRec();    return 0;
            case HK_PAUSE: TogglePause(); return 0;
            case HK_DRAW:  ToggleDraw();  return 0;
            case HK_STOP:  StopRec(true); return 0;
        }
        break;

    case WM_MEASUREITEM: {
        LPMEASUREITEMSTRUCT mi = (LPMEASUREITEMSTRUCT)lp;
        mi->itemWidth = 152; mi->itemHeight = 64;
        return TRUE;
    }
    case WM_DRAWITEM: DrawBtn((LPDRAWITEMSTRUCT)lp); return TRUE;
    case WM_PAINT:    DrawMain(h); return 0;
    case WM_ERASEBKGND: return 1;

    case WM_REC_STARTED:
        status = L"Recording...";
        UpdateStatus();
        return 0;

    case WM_REC_FAILED: {
        g.recording.store(false);
        if (g.th.joinable()) g.th.join();
        HRESULT hr = (HRESULT)g.recHr.load();
        std::wstring msg = L"Could not start the Windows encoder.\n\nHRESULT: " + HrText(hr) +
                           L"\n\nOn Windows 'N' editions install the Media Feature Pack.";
        MessageBoxW(h, msg.c_str(), L"VS Recorder", MB_OK|MB_ICONERROR);
        UpdateStatus();
        return 0;
    }

    case WM_REC_STOPPED:
        if (g.th.joinable()) g.th.join();
        g.recording.store(false);
        UpdateStatus();
        return 0;

    case WM_DESTROY:
        UnregisterHotKey(h, HK_REC); UnregisterHotKey(h, HK_PAUSE);
        UnregisterHotKey(h, HK_DRAW); UnregisterHotKey(h, HK_STOP);
        StopRec(false);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

int WINAPI WinMain(HINSTANCE hi, HINSTANCE, LPSTR, int show)
{
    hInst = hi;
    SetProcessDPIAware();

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    mfReady = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_FULL));

    GdiplusStartupInput gi; ULONG_PTR gt = 0;
    GdiplusStartup(&gt, &gi, NULL);

    WNDCLASSW wc{};
    wc.style         = CS_HREDRAW|CS_VREDRAW;
    wc.lpfnWndProc   = MainProc;
    wc.hInstance     = hi;
    wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon         = LoadIconW(hi, MAKEINTRESOURCE(1));
    wc.lpszClassName = L"VSMain";
    RegisterClassW(&wc);

    DWORD sty = WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX;
    RECT want{0,0,1000,250};
    AdjustWindowRectEx(&want, sty, FALSE, 0);
    int ww = want.right-want.left, wh = want.bottom-want.top;

    hMain = CreateWindowExW(WS_EX_APPWINDOW, L"VSMain", L"VS Recorder", sty,
        (GetSystemMetrics(SM_CXSCREEN)-ww)/2,
        (GetSystemMetrics(SM_CYSCREEN)-wh)/2,
        ww, wh, NULL,NULL,hi,NULL);

    ExcludeFromCapture(hMain);
    SetWindowPos(hMain, HWND_TOPMOST, 0,0,0,0, SWP_NOMOVE|SWP_NOSIZE);

    hOvl = MakeOverlay();

    g.rc = {0,0, GetSystemMetrics(SM_CXSCREEN)&~1, GetSystemMetrics(SM_CYSCREEN)&~1};
    g.mode = Mode::Full;
    g.configured = false;

    ShowWindow(hMain, show);
    UpdateWindow(hMain);
    UpdateStatus();

    int a = MessageBoxW(hMain,
        L"Choose the capture area (asked once):\n\nYES  = Full Screen\nNO   = Select Region",
        L"VS Recorder", MB_YESNO|MB_ICONQUESTION);
    if (a == IDYES) { g.configured = true; UpdateStatus(); }
    else StartSelect();

    MSG msg{};
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    StopRec(false);
    GdiplusShutdown(gt);
    if (mfReady) MFShutdown();
    CoUninitialize();
    return (int)msg.wParam;
}
