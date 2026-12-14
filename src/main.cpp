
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
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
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
#include <cstring>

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

#define BTN_REC 101
#define BTN_PAU 102
#define BTN_DRW 103
#define BTN_STP 104
#define BTN_FUL 105
#define BTN_REG 106
#define HK_REC 201
#define HK_PAU 202
#define HK_DRW 203
#define HK_STP 204
#define WM_REC_OK   (WM_APP+1)
#define WM_REC_BAD  (WM_APP+2)
#define WM_REC_END  (WM_APP+3)

static const int FPS = 20;
static const int PENW = 4;

enum class Mode { Full, Region };
struct Stroke { std::vector<POINT> pts; };

static struct {
    bool configured=false, selecting=false, drawMode=false;
    std::atomic<bool> recording{false}, paused{false}, stopReq{false};
    std::atomic<long> hr{0};
    std::atomic<int>  usedWmv{0};
    std::atomic<bool> fileOk{false};
    Mode mode=Mode::Full;
    RECT rc{0,0,800,600};
    std::vector<Stroke> strokes;
    std::mutex mtx;
    std::thread th;
    std::wstring outMp4, outWmv;
    std::wstring hkFail;
} g;

static HINSTANCE hInst=NULL;
static HWND hMain=NULL, hOvl=NULL;
static HFONT hFont=NULL;
static std::wstring status=L"Starting";
static bool selDrag=false; static POINT selA{0,0}, selB{0,0};
static bool mfReady=false;
static bool ovlShown=false;
static int ovlW=0, ovlH=0, ovlX=0, ovlY=0;
static HBITMAP ovlDib=NULL; static void* ovlBits=NULL;
static DWORD lastPaint=0;
static std::wstring logPath;

/* ---------------- logging ---------------- */
static void LOG(const std::wstring& s)
{
    SYSTEMTIME t; GetLocalTime(&t);
    wchar_t b[64];
    swprintf_s(b,L"[%02d:%02d:%02d.%03d] ",t.wHour,t.wMinute,t.wSecond,t.wMilliseconds);
    FILE* f=NULL;
    if (_wfopen_s(&f, logPath.c_str(), L"a+, ccs=UTF-8")==0 && f) {
        fwprintf(f,L"%s%s\n",b,s.c_str());
        fclose(f);
    }
}
static void LOGH(const wchar_t* what, HRESULT hr)
{
    wchar_t b[160]; swprintf_s(b,L"%s -> 0x%08X",what,(unsigned)hr);
    LOG(b);
}
static std::wstring HrName(HRESULT hr){
    wchar_t b[64]; swprintf_s(b,L"0x%08X",(unsigned)hr);
    std::wstring s=b;
    if(hr==MF_E_INVALIDMEDIATYPE) s+=L" MF_E_INVALIDMEDIATYPE";
    else if(hr==MF_E_TOPO_CODEC_NOT_FOUND) s+=L" codec not found";
    else if(hr==MF_E_NOT_INITIALIZED) s+=L" MF not initialized";
    else if(hr==E_OUTOFMEMORY) s+=L" out of memory";
    return s;
}

static std::wstring Dir()
{
    wchar_t p[MAX_PATH]={}; GetModuleFileNameW(NULL,p,MAX_PATH);
    std::wstring s=p; size_t k=s.find_last_of(L"\\/");
    return k==std::wstring::npos?L".":s.substr(0,k);
}
static std::wstring Stamp(const wchar_t* ext)
{
    SYSTEMTIME t; GetLocalTime(&t); wchar_t b[160];
    swprintf_s(b,L"VSRecorder_%04d%02d%02d_%02d%02d%02d.%s",
        t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,ext);
    return Dir()+L"\\"+b;
}
static RECT Norm(POINT a,POINT b){
    RECT r; r.left=std::min(a.x,b.x); r.top=std::min(a.y,b.y);
    r.right=std::max(a.x,b.x); r.bottom=std::max(a.y,b.y); return r;
}
static bool HasData(const std::wstring& p){
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if(!GetFileAttributesExW(p.c_str(),GetFileExInfoStandard,&a)) return false;
    return a.nFileSizeHigh>0 || a.nFileSizeLow>1024;
}
static void ExclCapture(HWND h){
    typedef BOOL(WINAPI*F)(HWND,DWORD);
    HMODULE u=GetModuleHandleW(L"user32.dll"); if(!u) return;
    F f=(F)GetProcAddress(u,"SetWindowDisplayAffinity"); if(f) f(h,0x11);
}

void UpdateStatus(); void ShowOverlay(); void SetFull();
void StartSelect(); void StopRec(bool);
LRESULT CALLBACK OvlProc(HWND,UINT,WPARAM,LPARAM);

/* ---------------- BGRx -> NV12 ---------------- */
static void ToNV12(const BYTE* s,int stride,int w,int h,BYTE* nv)
{
    BYTE* Y=nv; BYTE* UV=nv+(size_t)w*h;
    for(int y=0;y<h;++y){
        const BYTE* p=s+(size_t)y*stride; BYTE* q=Y+(size_t)y*w;
        for(int x=0;x<w;++x){
            int b=p[0],gg=p[1],r=p[2];
            q[x]=(BYTE)(((66*r+129*gg+25*b+128)>>8)+16);
            p+=4;
        }
    }
    for(int y=0;y<h;y+=2){
        const BYTE* p0=s+(size_t)y*stride;
        const BYTE* p1=s+(size_t)(y+1)*stride;
        BYTE* uv=UV+(size_t)(y/2)*w;
        for(int x=0;x<w;x+=2){
            int b=(p0[0]+p0[4]+p1[0]+p1[4])>>2;
            int gg=(p0[1]+p0[5]+p1[1]+p1[5])>>2;
            int r=(p0[2]+p0[6]+p1[2]+p1[6])>>2;
            uv[x]=(BYTE)(((-38*r-74*gg+112*b+128)>>8)+128);
            uv[x+1]=(BYTE)(((112*r-94*gg-18*b+128)>>8)+128);
            p0+=8; p1+=8;
        }
    }
}

/* ---------------- strokes (screen coords) ---------------- */
static void PaintStrokes(Graphics& gfx,int ox,int oy)
{
    gfx.TranslateTransform((REAL)-ox,(REAL)-oy);
    Pen pen(Color(255,255,40,40),(REAL)PENW);
    pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound); pen.SetLineJoin(LineJoinRound);
    SolidBrush dot(Color(255,255,40,40));
    std::lock_guard<std::mutex> lk(g.mtx);
    for(const Stroke& s:g.strokes){
        if(s.pts.empty()) continue;
        if(s.pts.size()==1)
            gfx.FillEllipse(&dot,s.pts[0].x-PENW/2.0f,s.pts[0].y-PENW/2.0f,(REAL)PENW,(REAL)PENW);
        else
            for(size_t i=1;i<s.pts.size();++i)
                gfx.DrawLine(&pen,s.pts[i-1].x,s.pts[i-1].y,s.pts[i].x,s.pts[i].y);
    }
    gfx.ResetTransform();
}
static void PaintStrokesHDC(HDC dc,int ox,int oy){
    Graphics gfx(dc); gfx.SetSmoothingMode(SmoothingModeAntiAlias); PaintStrokes(gfx,ox,oy);
}

/* ---------------- overlay: per-pixel alpha, HIT-TESTABLE ---------------- */
static void OvlResize(int w,int h)
{
    if(ovlDib && ovlW==w && ovlH==h) return;
    if(ovlDib){ DeleteObject(ovlDib); ovlDib=NULL; ovlBits=NULL; }
    BITMAPINFO bi{}; bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth=w; bi.bmiHeader.biHeight=-h;
    bi.bmiHeader.biPlanes=1; bi.bmiHeader.biBitCount=32; bi.bmiHeader.biCompression=BI_RGB;
    HDC scr=GetDC(NULL);
    ovlDib=CreateDIBSection(scr,&bi,DIB_RGB_COLORS,&ovlBits,NULL,0);
    ReleaseDC(NULL,scr);
    ovlW=w; ovlH=h;
}

static void OvlRender()
{
    if(!hOvl || !ovlShown) return;
    int w=ovlW,h=ovlH;
    if(w<=0||h<=0||!ovlDib||!ovlBits) return;

    {
        Bitmap bmp(w,h,w*4,PixelFormat32bppPARGB,(BYTE*)ovlBits);
        Graphics gfx(&bmp);
        gfx.SetSmoothingMode(SmoothingModeAntiAlias);
        /* alpha=1 => invisible but RECEIVES MOUSE (alpha 0 would be click-through) */
        /* Reset pixels outright. An alpha-1 brush only BLENDs and never
           erases old strokes. 0x01010101 = premultiplied BGRA alpha 1:
           hit-testable, and neutral (no black dim). */
        memset(ovlBits, 0x01, (size_t)w * h * 4);

        if(g.selecting){
            FontFamily fam(L"Segoe UI");
            Font f(&fam,22.0f,FontStyleBold);
            SolidBrush wht(Color(255,255,255,255));
            gfx.DrawString(L"Drag to select area.   Esc = cancel.",-1,&f,PointF(24.0f,24.0f),&wht);
            if(selDrag){
                RECT r=Norm(selA,selB);
                Pen p(Color(255,0,220,255),3.0f);
                gfx.DrawRectangle(&p,r.left,r.top,r.right-r.left,r.bottom-r.top);
            }
        } else if(g.drawMode){
            PaintStrokes(gfx,ovlX,ovlY);
        }
    }

    HDC scr=GetDC(NULL);
    HDC mem=CreateCompatibleDC(scr);
    HGDIOBJ o=SelectObject(mem,ovlDib);
    POINT src{0,0}, dst{ovlX,ovlY}; SIZE sz{w,h};
    BLENDFUNCTION bf; bf.BlendOp=AC_SRC_OVER; bf.BlendFlags=0;
    bf.SourceConstantAlpha=255; bf.AlphaFormat=AC_SRC_ALPHA;
    BOOL ok=UpdateLayeredWindow(hOvl,scr,&dst,&sz,mem,&src,0,&bf,ULW_ALPHA);
    if(!ok){ static bool once=false; if(!once){ once=true;
        LOGH(L"UpdateLayeredWindow failed, GLE",(HRESULT)GetLastError()); } }
    SelectObject(mem,o); DeleteDC(mem); ReleaseDC(NULL,scr);
}

static void ShowOverlay()
{
    if(!hOvl) return;
    if(g.selecting){
        ovlX=0; ovlY=0;
        OvlResize(GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN));
        ovlShown=true;
        SetWindowPos(hOvl,HWND_TOPMOST,0,0,ovlW,ovlH,SWP_SHOWWINDOW|SWP_NOACTIVATE);
        OvlRender();
        SetWindowPos(hOvl,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        return;
    }
    if(g.drawMode && g.configured){
        RECT r=g.rc; ovlX=r.left; ovlY=r.top;
        OvlResize(r.right-r.left,r.bottom-r.top);
        ovlShown=true;
        SetWindowPos(hOvl,HWND_TOPMOST,ovlX,ovlY,ovlW,ovlH,SWP_SHOWWINDOW|SWP_NOACTIVATE);
        OvlRender();
        /* control panel ABOVE overlay so buttons stay clickable */
        SetWindowPos(hMain,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    } else {
        ovlShown=false;
        ShowWindow(hOvl,SW_HIDE);
    }
}
static void OvlTouch(bool now)
{
    DWORD t=GetTickCount();
    if(!now && t-lastPaint<15) return;
    lastPaint=t; OvlRender();
}

/* ---------------- MF writer ---------------- */
static HRESULT OpenWriter(int w,int h,const std::wstring& f,IMFSinkWriter** pw,DWORD* ps,bool wmv)
{
    IMFSinkWriter* wr=NULL; IMFAttributes* at=NULL;
    IMFMediaType* ot=NULL; IMFMediaType* it=NULL; HRESULT hr;

    hr=MFCreateAttributes(&at,2); if(FAILED(hr)) return hr;
    at->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS,TRUE);
    at->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING,TRUE);
    hr=MFCreateSinkWriterFromURL(f.c_str(),NULL,at,&wr);
    at->Release();
    if(FAILED(hr)){ LOGH(L"MFCreateSinkWriterFromURL",hr); return hr; }

    UINT32 br=(UINT32)std::min<UINT64>(20000000ULL,std::max<UINT64>(1500000ULL,(UINT64)w*h*FPS/6));
    hr=MFCreateMediaType(&ot); if(FAILED(hr)) goto bad;
    ot->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);
    ot->SetGUID(MF_MT_SUBTYPE,wmv?MFVideoFormat_WMV3:MFVideoFormat_H264);
    ot->SetUINT32(MF_MT_AVG_BITRATE,br);
    ot->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
    MFSetAttributeSize(ot,MF_MT_FRAME_SIZE,(UINT32)w,(UINT32)h);
    MFSetAttributeRatio(ot,MF_MT_FRAME_RATE,FPS,1);
    MFSetAttributeRatio(ot,MF_MT_PIXEL_ASPECT_RATIO,1,1);
    hr=wr->AddStream(ot,ps); if(FAILED(hr)){ LOGH(L"AddStream",hr); goto bad; }

    hr=MFCreateMediaType(&it); if(FAILED(hr)) goto bad;
    it->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);
    it->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_NV12);   /* uncompressed INPUT */
    it->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
    MFSetAttributeSize(it,MF_MT_FRAME_SIZE,(UINT32)w,(UINT32)h);
    MFSetAttributeRatio(it,MF_MT_FRAME_RATE,FPS,1);
    MFSetAttributeRatio(it,MF_MT_PIXEL_ASPECT_RATIO,1,1);
    hr=wr->SetInputMediaType(*ps,it,NULL);
    if(FAILED(hr)){ LOGH(L"SetInputMediaType(NV12)",hr); goto bad; }

    hr=wr->BeginWriting(); if(FAILED(hr)){ LOGH(L"BeginWriting",hr); goto bad; }
    ot->Release(); it->Release(); *pw=wr; return S_OK;
bad:
    if(ot) ot->Release();
    if(it) it->Release();
    wr->Release(); return hr;
}

static void RecThread(RECT src,int w,int h,std::wstring mp4,std::wstring wmv)
{
    HRESULT hc=CoInitializeEx(NULL,COINIT_MULTITHREADED);
    LOG(L"RecThread start");
    IMFSinkWriter* wr=NULL; DWORD st=0; HRESULT hr=S_OK; bool useWmv=false;

    if(!mfReady) hr=MF_E_NOT_INITIALIZED;
    if(SUCCEEDED(hr)){
        hr=OpenWriter(w,h,mp4,&wr,&st,false);
        if(FAILED(hr)){
            LOG(L"H264 failed, trying WMV3");
            HRESULT h2=OpenWriter(w,h,wmv,&wr,&st,true);
            if(SUCCEEDED(h2)){ hr=S_OK; useWmv=true; } else hr=h2;
        }
    }
    g.usedWmv.store(useWmv?1:0);
    if(FAILED(hr)){ g.hr.store((long)hr); LOGH(L"writer open FAILED",hr);
        PostMessageW(hMain,WM_REC_BAD,0,0);
        if(SUCCEEDED(hc)) CoUninitialize(); return; }

    LOG(useWmv?L"encoder: WMV3":L"encoder: H264");

    HDC scr=GetDC(NULL), mem=CreateCompatibleDC(scr);
    BITMAPINFO bi{}; bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth=w; bi.bmiHeader.biHeight=-h;
    bi.bmiHeader.biPlanes=1; bi.bmiHeader.biBitCount=32; bi.bmiHeader.biCompression=BI_RGB;
    void* bits=NULL;
    HBITMAP dib=CreateDIBSection(scr,&bi,DIB_RGB_COLORS,&bits,NULL,0);
    HGDIOBJ old=SelectObject(mem,dib);
    if(!dib||!bits){ LOG(L"CreateDIBSection failed"); g.hr.store((long)E_OUTOFMEMORY);
        wr->Release(); DeleteDC(mem); ReleaseDC(NULL,scr);
        PostMessageW(hMain,WM_REC_BAD,0,0);
        if(SUCCEEDED(hc)) CoUninitialize(); return; }

    const size_t ns=(size_t)w*h*3/2;
    std::vector<BYTE> nv(ns);
    const LONGLONG dur=10000000LL/FPS;
    LONGLONG t=0; unsigned frames=0;

    PostMessageW(hMain,WM_REC_OK,0,0);

    LARGE_INTEGER fq,nx; QueryPerformanceFrequency(&fq); QueryPerformanceCounter(&nx);
    const LONGLONG step=fq.QuadPart/FPS;

    while(!g.stopReq.load()){
        if(!g.paused.load()){
            BitBlt(mem,0,0,w,h,scr,src.left,src.top,SRCCOPY);
            PaintStrokesHDC(mem,src.left,src.top);
            ToNV12((const BYTE*)bits,w*4,w,h,nv.data());

            IMFMediaBuffer* buf=NULL; IMFSample* smp=NULL; BYTE* d=NULL;
            hr=MFCreateMemoryBuffer((DWORD)ns,&buf);
            if(SUCCEEDED(hr)) hr=buf->Lock(&d,NULL,NULL);
            if(SUCCEEDED(hr)){ memcpy(d,nv.data(),ns); buf->Unlock(); hr=buf->SetCurrentLength((DWORD)ns); }
            if(SUCCEEDED(hr)) hr=MFCreateSample(&smp);
            if(SUCCEEDED(hr)) hr=smp->AddBuffer(buf);
            if(SUCCEEDED(hr)) hr=smp->SetSampleTime(t);
            if(SUCCEEDED(hr)) hr=smp->SetSampleDuration(dur);
            if(SUCCEEDED(hr)) hr=wr->WriteSample(st,smp);
            if(smp) smp->Release();
            if(buf) buf->Release();
            if(FAILED(hr)){ LOGH(L"WriteSample",hr); g.hr.store((long)hr); break; }
            t+=dur; ++frames;
        }
        nx.QuadPart+=step;
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        LONGLONG ms=(nx.QuadPart-now.QuadPart)*1000/fq.QuadPart;
        if(ms>0) Sleep((DWORD)std::min<LONGLONG>(ms,1000/FPS));
        else { QueryPerformanceCounter(&nx); Sleep(1); }
    }

    HRESULT hf=wr->Finalize(); LOGH(L"Finalize",hf);
    wr->Release();
    SelectObject(mem,old); DeleteObject(dib); DeleteDC(mem); ReleaseDC(NULL,scr);
    if(SUCCEEDED(hr)) hr=hf;
    g.hr.store((long)hr);
    g.fileOk.store(HasData(useWmv?wmv:mp4));
    { wchar_t b[96]; swprintf_s(b,L"frames=%u",frames); LOG(b); }
    PostMessageW(hMain,WM_REC_END,0,0);
    if(SUCCEEDED(hc)) CoUninitialize();
    LOG(L"RecThread exit");
}

/* ---------------- actions ---------------- */
static void StartRec()
{
    LOG(L"StartRec");
    if(g.recording.load()||g.selecting){ LOG(L"  busy -> ignored"); return; }
    if(!g.configured) SetFull();
    if(!mfReady){
        MessageBoxW(hMain,L"Windows Media Foundation unavailable.\nOn Windows 'N' install the Media Feature Pack.",
                    L"VS Recorder",MB_OK|MB_ICONERROR); return; }

    RECT s=g.rc;
    int w=(s.right-s.left)&~1, h=(s.bottom-s.top)&~1;
    if(w<32||h<32){ MessageBoxW(hMain,L"Area too small (min 32x32).",L"VS Recorder",MB_OK|MB_ICONWARNING); return; }
    s.right=s.left+w; s.bottom=s.top+h;

    g.outMp4=Stamp(L"mp4"); g.outWmv=Stamp(L"wmv");
    g.stopReq.store(false); g.paused.store(false);
    g.hr.store(0); g.fileOk.store(false); g.usedWmv.store(0);
    if(g.th.joinable()) g.th.join();
    g.recording.store(true);
    status=L"Starting encoder..."; InvalidateRect(hMain,NULL,FALSE);
    g.th=std::thread(RecThread,s,w,h,g.outMp4,g.outWmv);
}

static void StopRec(bool msg)
{
    if(!g.recording.load()) return;
    LOG(L"StopRec");
    g.stopReq.store(true);
    if(g.th.joinable()) g.th.join();
    g.recording.store(false); g.paused.store(false);
    UpdateStatus();
    if(msg){
        std::wstring f=g.usedWmv.load()?g.outWmv:g.outMp4;
        if(g.fileOk.load())
            MessageBoxW(hMain,(L"Saved:\n"+f).c_str(),L"VS Recorder",MB_OK|MB_ICONINFORMATION);
        else
            MessageBoxW(hMain,(L"No valid file produced.\nHRESULT: "+HrName((HRESULT)g.hr.load())+
                L"\n\nSee VSRecorder-log.txt next to the EXE.").c_str(),
                L"VS Recorder",MB_OK|MB_ICONERROR);
    }
}
static void TogglePause(){ if(!g.recording.load()) return;
    g.paused.store(!g.paused.load()); LOG(g.paused.load()?L"pause":L"resume"); UpdateStatus(); }

static void ToggleDraw()
{
    LOG(L"ToggleDraw");
    if(g.selecting) return;
    if(!g.configured) SetFull();
    g.drawMode=!g.drawMode;
    ShowOverlay();
    if(g.drawMode && hOvl){ SetForegroundWindow(hOvl); SetFocus(hOvl); }
    UpdateStatus();
}
static void ClearStrokes(){
    { std::lock_guard<std::mutex> lk(g.mtx); g.strokes.clear(); }
    LOG(L"strokes cleared"); OvlTouch(true);
}
static void CancelSelect(){ g.selecting=false; if(!g.configured) SetFull(); else ShowOverlay(); UpdateStatus(); }
static void FinishSelect(){
    RECT r=Norm(selA,selB);
    int sw=GetSystemMetrics(SM_CXSCREEN), sh=GetSystemMetrics(SM_CYSCREEN);
    r.left=std::max(0L,r.left); r.top=std::max(0L,r.top);
    r.right=std::min((LONG)sw,r.right); r.bottom=std::min((LONG)sh,r.bottom);
    int w=(r.right-r.left)&~1, h=(r.bottom-r.top)&~1;
    if(w<32||h<32){ CancelSelect(); return; }
    r.right=r.left+w; r.bottom=r.top+h;
    g.rc=r; g.mode=Mode::Region; g.configured=true; g.selecting=false;
    { wchar_t b[96]; swprintf_s(b,L"region %d,%d %dx%d",r.left,r.top,w,h); LOG(b); }
    ShowOverlay(); UpdateStatus();
}
static void SetFull(){
    if(g.recording.load()) return;
    g.rc={0,0,GetSystemMetrics(SM_CXSCREEN)&~1,GetSystemMetrics(SM_CYSCREEN)&~1};
    g.mode=Mode::Full; g.configured=true; LOG(L"mode full"); ShowOverlay(); UpdateStatus();
}
static void StartSelect(){
    if(g.recording.load()) return;
    g.selecting=true; g.drawMode=false; LOG(L"select region");
    ShowOverlay(); if(hOvl){ SetForegroundWindow(hOvl); SetFocus(hOvl); } UpdateStatus();
}

/* ---------------- overlay proc ---------------- */
LRESULT CALLBACK OvlProc(HWND h,UINT m,WPARAM wp,LPARAM lp)
{
    switch(m){
    case WM_NCHITTEST: return HTCLIENT;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h,&ps); OvlRender(); EndPaint(h,&ps); return 0; }
    case WM_LBUTTONDOWN: {
        int x=(short)LOWORD(lp), y=(short)HIWORD(lp);
        if(g.selecting){ selDrag=true; selA={x,y}; selB={x,y}; SetCapture(h); OvlTouch(true); }
        else if(g.drawMode){
            POINT p{x,y}; ClientToScreen(h,&p);
            Stroke s; s.pts.push_back(p);
            { std::lock_guard<std::mutex> lk(g.mtx); g.strokes.push_back(s); }
            SetCapture(h); OvlTouch(true);
            LOG(L"stroke begin");
        }
        return 0; }
    case WM_MOUSEMOVE: {
        int x=(short)LOWORD(lp), y=(short)HIWORD(lp);
        if(g.selecting&&selDrag){ selB={x,y}; OvlTouch(false); }
        else if(g.drawMode&&(wp&MK_LBUTTON)){
            POINT p{x,y}; ClientToScreen(h,&p); bool add=false;
            { std::lock_guard<std::mutex> lk(g.mtx);
              if(!g.strokes.empty()){ auto& v=g.strokes.back().pts;
                if(v.empty()||v.back().x!=p.x||v.back().y!=p.y){ v.push_back(p); add=true; } } }
            if(add) OvlTouch(false);
        }
        return 0; }
    case WM_LBUTTONUP:
        if(g.selecting&&selDrag){ selDrag=false; ReleaseCapture(); FinishSelect(); }
        else if(g.drawMode){ ReleaseCapture(); OvlTouch(true); LOG(L"stroke end"); }
        return 0;
    case WM_KEYDOWN:
        if(wp==VK_ESCAPE){ if(g.selecting) CancelSelect(); else ClearStrokes(); return 0; }
        break;
    case WM_DESTROY: return 0;
    }
    return DefWindowProcW(h,m,wp,lp);
}

static HWND MakeOverlay()
{
    WNDCLASSW wc{}; wc.lpfnWndProc=OvlProc; wc.hInstance=hInst;
    wc.lpszClassName=L"VSOvl2"; wc.hCursor=LoadCursorW(NULL,IDC_CROSS);
    RegisterClassW(&wc);
    /* NO LWA_COLORKEY: that makes the window click-through */
    return CreateWindowExW(WS_EX_LAYERED|WS_EX_TOPMOST|WS_EX_TOOLWINDOW,
        L"VSOvl2",L"",WS_POPUP,0,0,100,100,NULL,NULL,hInst,NULL);
}

/* ---------------- main UI ---------------- */
static void UpdateStatus()
{
    std::wstring st=g.recording.load()?(g.paused.load()?L"PAUSED":L"RECORDING"):L"READY";
    int w=g.rc.right-g.rc.left, h=g.rc.bottom-g.rc.top;
    status=L"State: "+st+L"   Mode: "+(g.mode==Mode::Full?L"Full":L"Region")+
        L"   "+std::to_wstring(w)+L"x"+std::to_wstring(h)+
        L"   Draw: "+(g.drawMode?L"ON":L"OFF")+L"   FPS: "+std::to_wstring(FPS)+
        L"\nCtrl+Shift+R Rec | P Pause | D Draw | S Stop | Esc clear"+
        L"\nHotkeys: "+(g.hkFail.empty()?L"all registered":g.hkFail)+
        L"   MF: "+(mfReady?L"ready":L"UNAVAILABLE");
    if(g.recording.load())
        status+=L"\nFile: "+(g.usedWmv.load()?g.outWmv:g.outMp4);
    if(hMain){
        SetDlgItemTextW(hMain,BTN_PAU,g.paused.load()?L"Resume":L"Pause");
        InvalidateRect(hMain,NULL,FALSE);
    }
}

static void DrawBtn(LPDRAWITEMSTRUCT di)
{
    int w=di->rcItem.right-di->rcItem.left, h=di->rcItem.bottom-di->rcItem.top;
    if(w<=0||h<=0) return;
    wchar_t tx[128]={}; GetWindowTextW(di->hwndItem,tx,127);
    HDC mem=CreateCompatibleDC(di->hDC);
    HBITMAP bm=CreateCompatibleBitmap(di->hDC,w,h);
    HGDIOBJ o=SelectObject(mem,bm);
    {
        Graphics gfx(mem); gfx.SetSmoothingMode(SmoothingModeAntiAlias);
        Color a,b;
        switch(di->CtlID){
        case BTN_REC: a=Color(255,244,87,87);  b=Color(255,185,28,28);  break;
        case BTN_PAU: a=Color(255,251,191,36); b=Color(255,217,119,6);  break;
        case BTN_DRW: a=Color(255,167,139,250);b=Color(255,124,58,237); break;
        case BTN_STP: a=Color(255,148,163,184);b=Color(255,71,85,105);  break;
        case BTN_FUL: a=Color(255,56,189,248); b=Color(255,2,132,199);  break;
        default:      a=Color(255,52,211,153); b=Color(255,5,150,105);  break; }
        if(di->itemState&ODS_SELECTED) std::swap(a,b);
        LinearGradientBrush lg(Rect(0,0,w,h),a,b,LinearGradientModeVertical);
        gfx.FillRectangle(&lg,0,0,w,h);
        Pen bd(Color(255,255,255,255),2.0f);
        gfx.DrawRectangle(&bd,1.0f,1.0f,w-2.0f,h-2.0f);
        FontFamily f(L"Segoe UI"); Font ft(&f,16.0f,FontStyleBold);
        SolidBrush wh(Color(255,255,255,255));
        StringFormat sf; sf.SetAlignment(StringAlignmentCenter); sf.SetLineAlignment(StringAlignmentCenter);
        RectF rr(0.0f,0.0f,(REAL)w,(REAL)h);
        gfx.DrawString(tx,-1,&ft,rr,&sf,&wh);
    }
    BitBlt(di->hDC,0,0,w,h,mem,0,0,SRCCOPY);
    SelectObject(mem,o); DeleteObject(bm); DeleteDC(mem);
}

static void DrawMain(HWND h)
{
    PAINTSTRUCT ps; BeginPaint(h,&ps);
    RECT cr; GetClientRect(h,&cr);
    int w=cr.right,hh=cr.bottom;
    HDC mem=CreateCompatibleDC(ps.hdc);
    HBITMAP bm=CreateCompatibleBitmap(ps.hdc,w,hh);
    HGDIOBJ o=SelectObject(mem,bm);
    {
        Graphics gfx(mem); gfx.SetSmoothingMode(SmoothingModeAntiAlias);
        LinearGradientBrush bg(Rect(0,0,w,hh),Color(255,25,28,50),Color(255,59,88,156),LinearGradientModeVertical);
        gfx.FillRectangle(&bg,0,0,w,hh);
        FontFamily f(L"Segoe UI"); Font t(&f,26.0f,FontStyleBold);
        SolidBrush wh(Color(255,255,255,255));
        gfx.DrawString(L"VS Recorder",-1,&t,PointF(16.0f,8.0f),&wh);
        Font s(&f,12.0f,FontStyleRegular); SolidBrush sb(Color(255,225,235,255));
        StringFormat fm; fm.SetTrimming(StringTrimmingEllipsisCharacter);
        RectF box(16.0f,148.0f,(REAL)(w-32),96.0f);
        gfx.DrawString(status.c_str(),-1,&s,box,&fm,&sb);
    }
    BitBlt(ps.hdc,0,0,w,hh,mem,0,0,SRCCOPY);
    SelectObject(mem,o); DeleteObject(bm); DeleteDC(mem);
    EndPaint(h,&ps);
}

static void MakeButtons(HWND h)
{
    const wchar_t* L[]={L"Record",L"Pause",L"Draw",L"Stop",L"Full Screen",L"Select Region"};
    int ids[]={BTN_REC,BTN_PAU,BTN_DRW,BTN_STP,BTN_FUL,BTN_REG};
    for(int i=0;i<6;++i){
        HWND b=CreateWindowExW(0,L"BUTTON",L[i],WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,
            12+i*(152+12),70,152,64,h,(HMENU)(INT_PTR)ids[i],hInst,NULL);
        SendMessageW(b,WM_SETFONT,(WPARAM)hFont,TRUE);
    }
}

static void RegHK(HWND h,int id,WCHAR k,const wchar_t* nm)
{
    if(!RegisterHotKey(h,id,MOD_CONTROL|MOD_SHIFT,k)){
        wchar_t b[96]; swprintf_s(b,L"RegisterHotKey %s FAILED gle=%u",nm,GetLastError());
        LOG(b);
        if(!g.hkFail.empty()) g.hkFail+=L", ";
        g.hkFail+=nm;
    } else {
        LOG(std::wstring(L"hotkey ok: ")+nm);
    }
}

LRESULT CALLBACK MainProc(HWND h,UINT m,WPARAM wp,LPARAM lp)
{
    switch(m){
    case WM_CREATE:
        hFont=CreateFontW(22,0,0,0,FW_BOLD,0,0,0,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH|FF_DONTCARE,L"Segoe UI");
        MakeButtons(h);
        RegHK(h,HK_REC,'R',L"Ctrl+Shift+R");
        RegHK(h,HK_PAU,'P',L"Ctrl+Shift+P");
        RegHK(h,HK_DRW,'D',L"Ctrl+Shift+D");
        RegHK(h,HK_STP,'S',L"Ctrl+Shift+S");
        UpdateStatus();
        return 0;
    case WM_COMMAND:
        switch(LOWORD(wp)){
        case BTN_REC: LOG(L"click Record"); StartRec(); return 0;
        case BTN_PAU: LOG(L"click Pause");  TogglePause(); return 0;
        case BTN_DRW: LOG(L"click Draw");   ToggleDraw(); return 0;
        case BTN_STP: LOG(L"click Stop");   StopRec(true); return 0;
        case BTN_FUL: LOG(L"click Full");   SetFull(); return 0;
        case BTN_REG: LOG(L"click Region"); StartSelect(); return 0; }
        break;
    case WM_HOTKEY:
        LOG(L"hotkey fired");
        switch(wp){
        case HK_REC: StartRec(); return 0;
        case HK_PAU: TogglePause(); return 0;
        case HK_DRW: ToggleDraw(); return 0;
        case HK_STP: StopRec(true); return 0; }
        break;
    case WM_MEASUREITEM: {
        LPMEASUREITEMSTRUCT mi=(LPMEASUREITEMSTRUCT)lp;
        mi->itemWidth=152; mi->itemHeight=64; return TRUE; }
    case WM_DRAWITEM: DrawBtn((LPDRAWITEMSTRUCT)lp); return TRUE;
    case WM_PAINT: DrawMain(h); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_REC_OK: LOG(L"recording started"); UpdateStatus(); return 0;
    case WM_REC_BAD:
        g.recording.store(false);
        if(g.th.joinable()) g.th.join();
        MessageBoxW(h,(L"Encoder failed to start.\nHRESULT: "+HrName((HRESULT)g.hr.load())+
            L"\n\nSee VSRecorder-log.txt.").c_str(),L"VS Recorder",MB_OK|MB_ICONERROR);
        UpdateStatus(); return 0;
    case WM_REC_END:
        if(g.th.joinable()) g.th.join();
        g.recording.store(false); UpdateStatus(); return 0;
    case WM_DESTROY:
        UnregisterHotKey(h,HK_REC); UnregisterHotKey(h,HK_PAU);
        UnregisterHotKey(h,HK_DRW); UnregisterHotKey(h,HK_STP);
        StopRec(false);
        if(ovlDib){ DeleteObject(ovlDib); ovlDib=NULL; }
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h,m,wp,lp);
}

int WINAPI WinMain(HINSTANCE hi,HINSTANCE,LPSTR,int show)
{
    hInst=hi;
    logPath=Dir()+L"\\VSRecorder-log.txt";
    LOG(L"==== VS Recorder start ====");
    SetProcessDPIAware();
    CoInitializeEx(NULL,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
    HRESULT hm=MFStartup(MF_VERSION,MFSTARTUP_FULL);
    mfReady=SUCCEEDED(hm); LOGH(L"MFStartup",hm);

    { wchar_t b[128]; swprintf_s(b,L"screen %dx%d",
        GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)); LOG(b); }

    if(mfReady){
        MFT_REGISTER_TYPE_INFO in{MFMediaType_Video,MFVideoFormat_NV12};
        MFT_REGISTER_TYPE_INFO out{MFMediaType_Video,MFVideoFormat_H264};
        IMFActivate** act=NULL; UINT32 n=0;
        HRESULT he=MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
            MFT_ENUM_FLAG_SYNCMFT|MFT_ENUM_FLAG_ASYNCMFT|MFT_ENUM_FLAG_HARDWARE|MFT_ENUM_FLAG_SORTANDFILTER,
            &in,&out,&act,&n);
        wchar_t b[128]; swprintf_s(b,L"H264 encoders=%u hr=0x%08X",n,(unsigned)he); LOG(b);
        if(act){ for(UINT32 i=0;i<n;++i) act[i]->Release(); CoTaskMemFree(act); }
    }

    GdiplusStartupInput gi; ULONG_PTR gt=0; GdiplusStartup(&gt,&gi,NULL);

    WNDCLASSW wc{}; wc.style=CS_HREDRAW|CS_VREDRAW; wc.lpfnWndProc=MainProc;
    wc.hInstance=hi; wc.hCursor=LoadCursorW(NULL,IDC_ARROW);
    wc.hIcon=LoadIconW(hi,MAKEINTRESOURCE(1)); wc.lpszClassName=L"VSMain2";
    RegisterClassW(&wc);

    DWORD sty=WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX;
    RECT want{0,0,1000,250}; AdjustWindowRectEx(&want,sty,FALSE,0);
    int ww=want.right-want.left, wh=want.bottom-want.top;
    hMain=CreateWindowExW(WS_EX_APPWINDOW,L"VSMain2",L"VS Recorder",sty,
        (GetSystemMetrics(SM_CXSCREEN)-ww)/2,(GetSystemMetrics(SM_CYSCREEN)-wh)/2,
        ww,wh,NULL,NULL,hi,NULL);
    if(!hMain){ LOG(L"CreateWindow main FAILED"); return 1; }
    ExclCapture(hMain);
    SetWindowPos(hMain,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE);
    hOvl=MakeOverlay();
    if(!hOvl) LOG(L"CreateWindow overlay FAILED");

    g.rc={0,0,GetSystemMetrics(SM_CXSCREEN)&~1,GetSystemMetrics(SM_CYSCREEN)&~1};
    g.mode=Mode::Full; g.configured=true;   /* no modal dialog blocking the loop */

    ShowWindow(hMain,show); UpdateWindow(hMain); UpdateStatus();
    SetForegroundWindow(hMain);
    LOG(L"entering message loop");

    MSG msg{};
    while(GetMessageW(&msg,NULL,0,0)){ TranslateMessage(&msg); DispatchMessageW(&msg); }

    StopRec(false);
    GdiplusShutdown(gt);
    if(mfReady) MFShutdown();
    CoUninitialize();
    LOG(L"==== exit ====");
    return (int)msg.wParam;
}
