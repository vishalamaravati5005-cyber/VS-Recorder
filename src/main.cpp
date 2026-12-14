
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

/* ---- control ids ---- */
#define C_NONE   -1
#define C_DRAG   -2
#define C_MIN     6
#define C_CLOSE   7
#define HK_REC 201
#define HK_PAU 202
#define HK_DRW 203
#define HK_STP 204
#define HK_ESC 205
#define WM_REC_OK  (WM_APP+1)
#define WM_REC_BAD (WM_APP+2)
#define WM_REC_END (WM_APP+3)

static const int UI_W = 500;
static const int UI_H = 125;
static const int FPS  = 20;
static const int PENW = 4;

enum class Mode { Full, Region };
struct Stroke { std::vector<POINT> pts; };

static struct {
    bool configured=false, selecting=false, drawMode=false;
    std::atomic<bool> recording{false}, paused{false}, stopReq{false};
    std::atomic<long> hr{0};
    std::atomic<int>  usedWmv{0};
    std::atomic<bool> fileOk{false};
    std::atomic<unsigned> frames{0};
    Mode mode=Mode::Full;
    RECT rc{0,0,800,600};
    std::vector<Stroke> strokes;
    std::mutex mtx;
    std::thread th;
    std::wstring outMp4, outWmv, hkFail;
} g;

static HINSTANCE hInst=NULL;
static HWND hMain=NULL, hOvl=NULL;
static std::wstring statusA, statusB;
static bool selDrag=false; static POINT selA{0,0}, selB{0,0};
static bool mfReady=false;
static bool ovlShown=false;
static int ovlW=0,ovlH=0,ovlX=0,ovlY=0;
static HBITMAP ovlDib=NULL; static void* ovlBits=NULL;
static HBITMAP uiDib=NULL;  static void* uiBits=NULL;
static DWORD lastPaint=0;
static int hoverId=C_NONE, pressId=C_NONE;
static RECT btn[6], rMin, rClose;
static std::wstring logPath;

/* ---------------- log ---------------- */
static void LOG(const std::wstring& s){
    SYSTEMTIME t; GetLocalTime(&t);
    wchar_t b[64]; swprintf_s(b,L"[%02d:%02d:%02d.%03d] ",t.wHour,t.wMinute,t.wSecond,t.wMilliseconds);
    FILE* f=NULL;
    if(_wfopen_s(&f,logPath.c_str(),L"a+, ccs=UTF-8")==0 && f){ fwprintf(f,L"%s%s\n",b,s.c_str()); fclose(f); }
}
static void LOGH(const wchar_t* w,HRESULT hr){
    wchar_t b[160]; swprintf_s(b,L"%s -> 0x%08X",w,(unsigned)hr); LOG(b);
}
static std::wstring HrName(HRESULT hr){
    wchar_t b[64]; swprintf_s(b,L"0x%08X",(unsigned)hr); std::wstring s=b;
    if(hr==MF_E_INVALIDMEDIATYPE) s+=L" MF_E_INVALIDMEDIATYPE";
    else if(hr==MF_E_TOPO_CODEC_NOT_FOUND) s+=L" codec not found";
    else if(hr==MF_E_NOT_INITIALIZED) s+=L" MF not initialized";
    else if(hr==E_OUTOFMEMORY) s+=L" out of memory";
    return s;
}
static std::wstring Dir(){
    wchar_t p[MAX_PATH]={}; GetModuleFileNameW(NULL,p,MAX_PATH);
    std::wstring s=p; size_t k=s.find_last_of(L"\\/");
    return k==std::wstring::npos?L".":s.substr(0,k);
}
static std::wstring Stamp(const wchar_t* ext){
    SYSTEMTIME t; GetLocalTime(&t); wchar_t b[160];
    swprintf_s(b,L"VSRecorder_%04d%02d%02d_%02d%02d%02d.%s",
        t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,ext);
    return Dir()+L"\\"+b;
}
static std::wstring BaseName(const std::wstring& p){
    size_t k=p.find_last_of(L"\\/"); return k==std::wstring::npos?p:p.substr(k+1);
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

void UpdateStatus(); void RenderMain(); void ShowOverlay(); void SetFull();
void StartSelect(); void StopRec(bool); void ExitDraw();
static void EscHotkey(bool);
LRESULT CALLBACK OvlProc(HWND,UINT,WPARAM,LPARAM);

/* ---------------- colour conversion ---------------- */
static void ToNV12(const BYTE* s,int stride,int w,int h,BYTE* nv){
    BYTE* Y=nv; BYTE* UV=nv+(size_t)w*h;
    for(int y=0;y<h;++y){
        const BYTE* p=s+(size_t)y*stride; BYTE* q=Y+(size_t)y*w;
        for(int x=0;x<w;++x){
            int b=p[0],gg=p[1],r=p[2];
            q[x]=(BYTE)(((66*r+129*gg+25*b+128)>>8)+16); p+=4;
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

/* ---------------- strokes ---------------- */
static void PaintStrokes(Graphics& gfx,int ox,int oy){
    gfx.TranslateTransform((REAL)-ox,(REAL)-oy);
    Pen pen(Color(255,225,29,42),(REAL)PENW);
    pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound); pen.SetLineJoin(LineJoinRound);
    SolidBrush dot(Color(255,225,29,42));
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

/* ---------------- draw overlay ---------------- */
static void OvlResize(int w,int h){
    if(ovlDib && ovlW==w && ovlH==h) return;
    if(ovlDib){ DeleteObject(ovlDib); ovlDib=NULL; ovlBits=NULL; }
    BITMAPINFO bi{}; bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth=w; bi.bmiHeader.biHeight=-h;
    bi.bmiHeader.biPlanes=1; bi.bmiHeader.biBitCount=32; bi.bmiHeader.biCompression=BI_RGB;
    HDC scr=GetDC(NULL);
    ovlDib=CreateDIBSection(scr,&bi,DIB_RGB_COLORS,&ovlBits,NULL,0);
    ReleaseDC(NULL,scr); ovlW=w; ovlH=h;
}
static void OvlRender(){
    if(!hOvl||!ovlShown||!ovlDib||!ovlBits||ovlW<=0||ovlH<=0) return;
    int w=ovlW,h=ovlH;
    {
        /* outright reset: alpha-1 blend would never erase old strokes.
           0x01010101 = premultiplied alpha 1 -> hit-testable, visually neutral */
        memset(ovlBits,0x01,(size_t)w*h*4);
        Bitmap bmp(w,h,w*4,PixelFormat32bppPARGB,(BYTE*)ovlBits);
        Graphics gfx(&bmp);
        gfx.SetSmoothingMode(SmoothingModeAntiAlias);
        gfx.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        if(g.selecting){
            FontFamily fam(L"Segoe UI"); Font f(&fam,20.0f,FontStyleBold);
            SolidBrush sh(Color(150,0,0,0)); SolidBrush wh(Color(255,255,255,255));
            gfx.DrawString(L"Drag to select capture area   ·   Esc cancels",-1,&f,PointF(25.0f,25.0f),&sh);
            gfx.DrawString(L"Drag to select capture area   ·   Esc cancels",-1,&f,PointF(24.0f,24.0f),&wh);
            if(selDrag){
                RECT r=Norm(selA,selB);
                SolidBrush fill(Color(28,225,29,42));
                gfx.FillRectangle(&fill,r.left,r.top,r.right-r.left,r.bottom-r.top);
                Pen p(Color(255,225,29,42),2.0f);
                gfx.DrawRectangle(&p,r.left,r.top,r.right-r.left,r.bottom-r.top);
            }
        } else if(g.drawMode){
            PaintStrokes(gfx,ovlX,ovlY);
        }
    }
    HDC scr=GetDC(NULL), mem=CreateCompatibleDC(scr);
    HGDIOBJ o=SelectObject(mem,ovlDib);
    POINT src{0,0}, dst{ovlX,ovlY}; SIZE sz{w,h};
    BLENDFUNCTION bf; bf.BlendOp=AC_SRC_OVER; bf.BlendFlags=0;
    bf.SourceConstantAlpha=255; bf.AlphaFormat=AC_SRC_ALPHA;
    UpdateLayeredWindow(hOvl,scr,&dst,&sz,mem,&src,0,&bf,ULW_ALPHA);
    SelectObject(mem,o); DeleteDC(mem); ReleaseDC(NULL,scr);
}
static void OvlTouch(bool now){
    DWORD t=GetTickCount();
    if(!now && t-lastPaint<15) return;
    lastPaint=t; OvlRender();
}
static void ShowOverlay(){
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
        SetWindowPos(hMain,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    } else { ovlShown=false; ShowWindow(hOvl,SW_HIDE); }
}

/* ---------------- encoder ---------------- */
static HRESULT OpenWriter(int w,int h,const std::wstring& f,IMFSinkWriter** pw,DWORD* ps,bool wmv){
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
    it->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_NV12);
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

static void RecThread(RECT src,int w,int h,std::wstring mp4,std::wstring wmv){
    HRESULT hc=CoInitializeEx(NULL,COINIT_MULTITHREADED);
    LOG(L"RecThread start");
    IMFSinkWriter* wr=NULL; DWORD st=0; HRESULT hr=S_OK; bool useWmv=false;
    if(!mfReady) hr=MF_E_NOT_INITIALIZED;
    if(SUCCEEDED(hr)){
        hr=OpenWriter(w,h,mp4,&wr,&st,false);
        if(FAILED(hr)){
            LOG(L"H264 unavailable, falling back to WMV3");
            HRESULT h2=OpenWriter(w,h,wmv,&wr,&st,true);
            if(SUCCEEDED(h2)){ hr=S_OK; useWmv=true; } else hr=h2;
        }
    }
    g.usedWmv.store(useWmv?1:0);
    if(FAILED(hr)){
        g.hr.store((long)hr); LOGH(L"writer open FAILED",hr);
        PostMessageW(hMain,WM_REC_BAD,0,0);
        if(SUCCEEDED(hc)) CoUninitialize(); return;
    }
    LOG(useWmv?L"encoder: WMV3":L"encoder: H264");
    HDC scr=GetDC(NULL), mem=CreateCompatibleDC(scr);
    BITMAPINFO bi{}; bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth=w; bi.bmiHeader.biHeight=-h;
    bi.bmiHeader.biPlanes=1; bi.bmiHeader.biBitCount=32; bi.bmiHeader.biCompression=BI_RGB;
    void* bits=NULL;
    HBITMAP dib=CreateDIBSection(scr,&bi,DIB_RGB_COLORS,&bits,NULL,0);
    HGDIOBJ old=SelectObject(mem,dib);
    if(!dib||!bits){
        LOG(L"CreateDIBSection failed"); g.hr.store((long)E_OUTOFMEMORY);
        wr->Release(); DeleteDC(mem); ReleaseDC(NULL,scr);
        PostMessageW(hMain,WM_REC_BAD,0,0);
        if(SUCCEEDED(hc)) CoUninitialize(); return;
    }
    const size_t ns=(size_t)w*h*3/2;
    std::vector<BYTE> nv(ns);
    const LONGLONG dur=10000000LL/FPS;
    LONGLONG t=0;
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
            t+=dur; g.frames.fetch_add(1);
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
    { wchar_t b[96]; swprintf_s(b,L"frames=%u",g.frames.load()); LOG(b); }
    PostMessageW(hMain,WM_REC_END,0,0);
    if(SUCCEEDED(hc)) CoUninitialize();
    LOG(L"RecThread exit");
}

/* ---------------- actions ---------------- */
static void StartRec(){
    LOG(L"StartRec");
    if(g.recording.load()||g.selecting){ LOG(L"  busy -> ignored"); return; }
    if(!g.configured) SetFull();
    if(!mfReady){
        MessageBoxW(hMain,L"Windows Media Foundation is unavailable.\nOn Windows 'N' editions install the Media Feature Pack.",
                    L"VS Recorder",MB_OK|MB_ICONERROR); return;
    }
    RECT s=g.rc;
    int w=(s.right-s.left)&~1, h=(s.bottom-s.top)&~1;
    if(w<32||h<32){ MessageBoxW(hMain,L"Capture area is too small (min 32x32).",L"VS Recorder",MB_OK|MB_ICONWARNING); return; }
    s.right=s.left+w; s.bottom=s.top+h;
    g.outMp4=Stamp(L"mp4"); g.outWmv=Stamp(L"wmv");
    g.stopReq.store(false); g.paused.store(false);
    g.hr.store(0); g.fileOk.store(false); g.usedWmv.store(0); g.frames.store(0);
    if(g.th.joinable()) g.th.join();
    g.recording.store(true);
    UpdateStatus();
    g.th=std::thread(RecThread,s,w,h,g.outMp4,g.outWmv);
}
static void StopRec(bool msg){
    if(!g.recording.load()) return;
    LOG(L"StopRec");
    g.stopReq.store(true);
    if(g.th.joinable()) g.th.join();
    g.recording.store(false); g.paused.store(false);
    KillTimer(hMain,1);
    UpdateStatus();
    if(msg){
        std::wstring f=g.usedWmv.load()?g.outWmv:g.outMp4;
        if(g.fileOk.load())
            MessageBoxW(hMain,(L"Saved\n\n"+f).c_str(),L"VS Recorder",MB_OK|MB_ICONINFORMATION);
        else
            MessageBoxW(hMain,(L"No valid file was produced.\nHRESULT: "+HrName((HRESULT)g.hr.load())+
                L"\n\nSee VSRecorder-log.txt beside the EXE.").c_str(),
                L"VS Recorder",MB_OK|MB_ICONERROR);
    }
}
static void TogglePause(){
    if(!g.recording.load()) return;
    g.paused.store(!g.paused.load());
    LOG(g.paused.load()?L"pause":L"resume");
    UpdateStatus();
}
static void EscHotkey(bool on){
    if(!hMain) return;
    if(on){
        if(!RegisterHotKey(hMain,HK_ESC,0,VK_ESCAPE))
            LOG(L"Esc hotkey register failed - window handler still active");
        else LOG(L"Esc hotkey ON");
    } else UnregisterHotKey(hMain,HK_ESC);
}
static void ToggleDraw(){
    LOG(L"ToggleDraw");
    if(g.selecting) return;
    if(!g.configured) SetFull();
    g.drawMode=!g.drawMode;
    EscHotkey(g.drawMode);
    ShowOverlay();
    if(g.drawMode){ if(hOvl){ SetForegroundWindow(hOvl); SetFocus(hOvl); } }
    else if(hMain){ SetForegroundWindow(hMain); SetFocus(hMain); }
    UpdateStatus();
}
static void ClearStrokes(){
    { std::lock_guard<std::mutex> lk(g.mtx); g.strokes.clear(); }
    LOG(L"strokes cleared"); OvlTouch(true);
}
void ExitDraw(){
    { std::lock_guard<std::mutex> lk(g.mtx); g.strokes.clear(); }
    g.drawMode=false;
    EscHotkey(false);
    ShowOverlay();
    if(hMain){ SetForegroundWindow(hMain); SetFocus(hMain); }
    LOG(L"Esc: strokes cleared + Draw OFF");
    UpdateStatus();
}
static void CancelSelect(){
    g.selecting=false;
    if(!g.configured) SetFull(); else ShowOverlay();
    UpdateStatus();
}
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
    g.mode=Mode::Full; g.configured=true;
    LOG(L"mode full"); ShowOverlay(); UpdateStatus();
}
static void StartSelect(){
    if(g.recording.load()) return;
    g.selecting=true; g.drawMode=false; EscHotkey(false);
    LOG(L"select region"); ShowOverlay();
    if(hOvl){ SetForegroundWindow(hOvl); SetFocus(hOvl); }
    UpdateStatus();
}

/* ---------------- overlay proc ---------------- */
LRESULT CALLBACK OvlProc(HWND h,UINT m,WPARAM wp,LPARAM lp){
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
            SetCapture(h); OvlTouch(true); LOG(L"stroke begin");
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
        if(wp==VK_ESCAPE){ if(g.selecting) CancelSelect(); else ExitDraw(); return 0; }
        break;
    }
    return DefWindowProcW(h,m,wp,lp);
}
static HWND MakeOverlay(){
    WNDCLASSW wc{}; wc.lpfnWndProc=OvlProc; wc.hInstance=hInst;
    wc.lpszClassName=L"VSOvlGlass"; wc.hCursor=LoadCursorW(NULL,IDC_CROSS);
    RegisterClassW(&wc);
    return CreateWindowExW(WS_EX_LAYERED|WS_EX_TOPMOST|WS_EX_TOOLWINDOW,
        L"VSOvlGlass",L"",WS_POPUP,0,0,100,100,NULL,NULL,hInst,NULL);
}

/* ================= GLASS UI ================= */
static void Layout(){
    const int pad=12,gap=6,bw=74,bh=34,by=42;
    for(int i=0;i<6;++i){ int x=pad+i*(bw+gap); btn[i]={x,by,x+bw,by+bh}; }
    rClose={UI_W-12-18,10,UI_W-12,28};
    rMin={rClose.left-24,10,rClose.left-6,28};
}
static bool ControlEnabled(int id){
    switch(id){
    case 0: return !g.recording.load() && !g.selecting;
    case 1: return g.recording.load();
    case 2: return !g.selecting;
    case 3: return g.recording.load();
    case 4: case 5: return !g.recording.load();
    case C_MIN: case C_CLOSE: return true;
    }
    return false;
}
static bool ControlActive(int id){
    switch(id){
    case 1: return g.paused.load();
    case 2: return g.drawMode;
    case 4: return g.mode==Mode::Full;
    case 5: return g.mode==Mode::Region;
    }
    return false;
}
static const wchar_t* ControlLabel(int id){
    switch(id){
    case 0: return L"Record";
    case 1: return g.paused.load()?L"Resume":L"Pause";
    case 2: return L"Draw";
    case 3: return L"Stop";
    case 4: return L"Full";
    case 5: return L"Region";
    }
    return L"";
}
static int Hit(int x,int y){
    POINT p{x,y};
    for(int i=0;i<6;++i) if(PtInRect(&btn[i],p)) return i;
    if(PtInRect(&rMin,p)) return C_MIN;
    if(PtInRect(&rClose,p)) return C_CLOSE;
    return C_DRAG;
}
static void RoundPath(GraphicsPath& p,REAL x,REAL y,REAL w,REAL h,REAL r){
    REAL d=r*2.0f;
    p.AddArc(x,y,d,d,180,90);
    p.AddArc(x+w-d,y,d,d,270,90);
    p.AddArc(x+w-d,y+h-d,d,d,0,90);
    p.AddArc(x,y+h-d,d,d,90,90);
    p.CloseFigure();
}
static void UiEnsure(){
    if(uiDib) return;
    BITMAPINFO bi{}; bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth=UI_W; bi.bmiHeader.biHeight=-UI_H;
    bi.bmiHeader.biPlanes=1; bi.bmiHeader.biBitCount=32; bi.bmiHeader.biCompression=BI_RGB;
    HDC scr=GetDC(NULL);
    uiDib=CreateDIBSection(scr,&bi,DIB_RGB_COLORS,&uiBits,NULL,0);
    ReleaseDC(NULL,scr);
}
static void BuildStatus(){
    std::wstring st=g.recording.load()?(g.paused.load()?L"PAUSED":L"RECORDING"):L"READY";
    int w=g.rc.right-g.rc.left, h=g.rc.bottom-g.rc.top;
    statusA = st + L"   ·   " + (g.mode==Mode::Full?L"FULL":L"REGION") + L"   ·   " +
              std::to_wstring(w) + L"x" + std::to_wstring(h) + L"   ·   " +
              (g.drawMode?L"DRAW ON":L"DRAW OFF") + L"   ·   " + std::to_wstring(FPS) + L" FPS";
    if(!g.hkFail.empty())      statusB = L"Hotkey conflict: " + g.hkFail;
    else if(g.recording.load())statusB = L"Saving  " + BaseName(g.usedWmv.load()?g.outWmv:g.outMp4);
    else                       statusB = L"Ctrl+Shift+R / P / D / S   ·   Esc clears + Draw off   ·   drag to move";
}
static void RenderMain(){
    if(!hMain || IsIconic(hMain)) return;
    UiEnsure(); if(!uiDib||!uiBits) return;
    BuildStatus();
    memset(uiBits,0,(size_t)UI_W*UI_H*4);
    {
        Bitmap bmp(UI_W,UI_H,UI_W*4,PixelFormat32bppPARGB,(BYTE*)uiBits);
        Graphics gfx(&bmp);
        gfx.SetSmoothingMode(SmoothingModeAntiAlias);
        gfx.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);

        FontFamily famSegoe(L"Segoe UI");
        const FontFamily* fam = (famSegoe.GetLastStatus()==Ok)
                              ? &famSegoe : FontFamily::GenericSansSerif();
        Font fTitle(fam,11.5f,FontStyleBold);
        Font fBtn(fam,11.0f,FontStyleBold);
        Font fS1(fam,9.5f,FontStyleBold);
        Font fS2(fam,9.0f,FontStyleRegular);
        Font fTime(fam,10.0f,FontStyleBold);

        StringFormat ctr; ctr.SetAlignment(StringAlignmentCenter); ctr.SetLineAlignment(StringAlignmentCenter);
        StringFormat lft; lft.SetLineAlignment(StringAlignmentCenter); lft.SetTrimming(StringTrimmingEllipsisCharacter);
        lft.SetFormatFlags(StringFormatFlagsNoWrap);

        /* ---- glass panel ---- */
        GraphicsPath panel;
        RoundPath(panel,0.5f,0.5f,(REAL)UI_W-1.0f,(REAL)UI_H-1.0f,18.0f);
        {
            LinearGradientBrush glass(Rect(0,0,UI_W,UI_H),
                Color(208,10,10,14), Color(186,26,10,16), LinearGradientModeVertical);
            gfx.FillPath(&glass,&panel);
        }
        gfx.SetClip(&panel);
        { SolidBrush a(Color(52,225,29,42));  gfx.FillEllipse(&a,-100.0f,-80.0f,320.0f,190.0f); }
        { SolidBrush b(Color(34,255,70,80));  gfx.FillEllipse(&b,(REAL)UI_W-170.0f,(REAL)UI_H-100.0f,280.0f,180.0f); }
        { SolidBrush c(Color(26,255,255,255));gfx.FillRectangle(&c,0.0f,0.0f,(REAL)UI_W,1.0f); }
        { SolidBrush d(Color(150,225,29,42)); gfx.FillRectangle(&d,14.0f,34.0f,52.0f,2.0f); }
        gfx.ResetClip();
        { Pen bd(Color(66,255,255,255),1.0f); gfx.DrawPath(&bd,&panel); }

        /* ---- header ---- */
        { SolidBrush wh(Color(255,255,255,255));
          gfx.DrawString(L"VS RECORDER",-1,&fTitle,PointF(14.0f,9.0f),&wh); }

        if(g.recording.load()){
            DWORD t=GetTickCount()%1200;
            int a = t<600 ? 150+(int)(105*t/600) : 255-(int)(105*(t-600)/600);
            SolidBrush dot(Color((BYTE)a,225,29,42));
            gfx.FillEllipse(&dot,116.0f,14.0f,9.0f,9.0f);
            unsigned sec=g.frames.load()/FPS;
            wchar_t tb[32]; swprintf_s(tb,L"%02u:%02u",sec/60,sec%60);
            SolidBrush tm(Color(255,255,255,255));
            gfx.DrawString(tb,-1,&fTime,PointF(131.0f,10.0f),&tm);
        } else {
            SolidBrush idle(Color(120,255,255,255));
            gfx.DrawString(L"native windows capture",-1,&fS2,PointF(116.0f,11.0f),&idle);
        }

        /* ---- window buttons ---- */
        if(hoverId==C_MIN){ SolidBrush h(Color(46,255,255,255));
            gfx.FillEllipse(&h,(REAL)rMin.left,(REAL)rMin.top,18.0f,18.0f); }
        { Pen p(Color(220,255,255,255),1.6f);
          gfx.DrawLine(&p,(REAL)rMin.left+5.0f,(REAL)rMin.top+9.5f,(REAL)rMin.left+13.0f,(REAL)rMin.top+9.5f); }
        if(hoverId==C_CLOSE){ SolidBrush h(Color(235,225,29,42));
            gfx.FillEllipse(&h,(REAL)rClose.left,(REAL)rClose.top,18.0f,18.0f); }
        { Pen p(Color(235,255,255,255),1.6f);
          REAL x=(REAL)rClose.left+5.5f,y=(REAL)rClose.top+5.5f,s=7.0f;
          gfx.DrawLine(&p,x,y,x+s,y+s); gfx.DrawLine(&p,x+s,y,x,y+s); }

        /* ---- control buttons ---- */
        for(int i=0;i<6;++i){
            REAL x=(REAL)btn[i].left, y=(REAL)btn[i].top;
            REAL w=(REAL)(btn[i].right-btn[i].left), h=(REAL)(btn[i].bottom-btn[i].top);
            bool en=ControlEnabled(i), ac=ControlActive(i);
            bool hv=(hoverId==i && en), pr=(pressId==i && en);
            GraphicsPath bp; RoundPath(bp,x,y,w,h,10.0f);
            Rect ir(btn[i].left,btn[i].top,(INT)w,(INT)h);

            if(i==0 && en){
                LinearGradientBrush g(ir,
                    Color(255,pr?200:255,pr?30:59,pr?40:71),
                    Color(255,pr?150:190,pr?10:14,pr?20:28), LinearGradientModeVertical);
                gfx.FillPath(&g,&bp);
                if(hv){ SolidBrush gl(Color(40,255,255,255)); gfx.FillPath(&gl,&bp); }
                Pen bd(Color(120,255,255,255),1.0f); gfx.DrawPath(&bd,&bp);
            } else if(ac && en){
                SolidBrush f(Color(pr?235:210,190,16,30)); gfx.FillPath(&f,&bp);
                if(hv){ SolidBrush gl(Color(34,255,255,255)); gfx.FillPath(&gl,&bp); }
                Pen bd(Color(200,255,90,100),1.0f); gfx.DrawPath(&bd,&bp);
            } else {
                SolidBrush f(Color(en?(pr?58:(hv?46:28)):14,255,255,255)); gfx.FillPath(&f,&bp);
                Pen bd(Color(en?(hv?96:44):20,255,255,255),1.0f); gfx.DrawPath(&bd,&bp);
            }
            if(i==0 && !en){ SolidBrush veil(Color(120,10,10,14)); gfx.FillPath(&veil,&bp); }

            SolidBrush tx(Color(en?255:96,255,255,255));
            RectF tr(x,y+(pr?1.0f:0.0f),w,h);
            gfx.DrawString(ControlLabel(i),-1,&fBtn,tr,&ctr,&tx);

            if(ac && i>=4){ SolidBrush d(Color(255,225,29,42));
                gfx.FillEllipse(&d,x+w/2.0f-2.0f,y+h-6.0f,4.0f,4.0f); }
        }

        /* ---- status ---- */
        { SolidBrush s1(Color(240,255,255,255));
          RectF r1(14.0f,84.0f,(REAL)UI_W-28.0f,15.0f);
          gfx.DrawString(statusA.c_str(),-1,&fS1,r1,&lft,&s1); }
        { SolidBrush s2(Color(146,255,255,255));
          RectF r2(14.0f,100.0f,(REAL)UI_W-28.0f,15.0f);
          gfx.DrawString(statusB.c_str(),-1,&fS2,r2,&lft,&s2); }
    }
    HDC scr=GetDC(NULL), mem=CreateCompatibleDC(scr);
    HGDIOBJ o=SelectObject(mem,uiDib);
    RECT wr; GetWindowRect(hMain,&wr);
    POINT dst{wr.left,wr.top}, src{0,0}; SIZE sz{UI_W,UI_H};
    BLENDFUNCTION bf; bf.BlendOp=AC_SRC_OVER; bf.BlendFlags=0;
    bf.SourceConstantAlpha=255; bf.AlphaFormat=AC_SRC_ALPHA;
    UpdateLayeredWindow(hMain,scr,&dst,&sz,mem,&src,0,&bf,ULW_ALPHA);
    SelectObject(mem,o); DeleteDC(mem); ReleaseDC(NULL,scr);
}
static void UpdateStatus(){ RenderMain(); }

static void Activate(int id){
    if(!ControlEnabled(id)){ LOG(L"control disabled -> ignored"); return; }
    switch(id){
    case 0: LOG(L"click Record"); StartRec(); break;
    case 1: LOG(L"click Pause");  TogglePause(); break;
    case 2: LOG(L"click Draw");   ToggleDraw(); break;
    case 3: LOG(L"click Stop");   StopRec(true); break;
    case 4: LOG(L"click Full");   SetFull(); break;
    case 5: LOG(L"click Region"); StartSelect(); break;
    case C_MIN: ShowWindow(hMain,SW_MINIMIZE); break;
    case C_CLOSE: DestroyWindow(hMain); break;
    }
}
static void RegHK(HWND h,int id,WCHAR k,const wchar_t* nm){
    if(!RegisterHotKey(h,id,MOD_CONTROL|MOD_SHIFT,k)){
        wchar_t b[96]; swprintf_s(b,L"RegisterHotKey %s FAILED gle=%u",nm,GetLastError()); LOG(b);
        if(!g.hkFail.empty()) g.hkFail+=L", ";
        g.hkFail+=nm;
    } else LOG(std::wstring(L"hotkey ok: ")+nm);
}

LRESULT CALLBACK MainProc(HWND h,UINT m,WPARAM wp,LPARAM lp){
    switch(m){
    case WM_CREATE:
        Layout();
        RegHK(h,HK_REC,'R',L"Ctrl+Shift+R");
        RegHK(h,HK_PAU,'P',L"Ctrl+Shift+P");
        RegHK(h,HK_DRW,'D',L"Ctrl+Shift+D");
        RegHK(h,HK_STP,'S',L"Ctrl+Shift+S");
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h,&ps); RenderMain(); EndPaint(h,&ps); return 0; }
    case WM_SIZE: RenderMain(); return 0;
    case WM_TIMER: RenderMain(); return 0;
    case WM_SETCURSOR:
        if(LOWORD(lp)==HTCLIENT){
            POINT pt; GetCursorPos(&pt); ScreenToClient(h,&pt);
            int c=Hit(pt.x,pt.y);
            SetCursor(LoadCursorW(NULL,(c>=0&&ControlEnabled(c))?IDC_HAND:IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE: {
        int x=(short)LOWORD(lp), y=(short)HIWORD(lp);
        int c=Hit(x,y);
        if(c!=hoverId){ hoverId=c; RenderMain(); }
        TRACKMOUSEEVENT tme{sizeof(tme),TME_LEAVE,h,0}; TrackMouseEvent(&tme);
        return 0; }
    case WM_MOUSELEAVE:
        if(hoverId!=C_NONE){ hoverId=C_NONE; RenderMain(); }
        return 0;
    case WM_LBUTTONDOWN: {
        int x=(short)LOWORD(lp), y=(short)HIWORD(lp);
        int c=Hit(x,y);
        if(c>=0){ pressId=c; RenderMain(); SetCapture(h); }
        else { ReleaseCapture(); SendMessageW(h,WM_NCLBUTTONDOWN,HTCAPTION,lp); }
        return 0; }
    case WM_LBUTTONUP: {
        int x=(short)LOWORD(lp), y=(short)HIWORD(lp);
        int c=Hit(x,y), p=pressId;
        if(GetCapture()==h) ReleaseCapture();
        pressId=C_NONE; RenderMain();
        if(p>=0 && p==c) Activate(p);
        return 0; }
    case WM_CAPTURECHANGED:
        if(pressId!=C_NONE){ pressId=C_NONE; RenderMain(); }
        return 0;
    case WM_KEYDOWN:
        if(wp==VK_ESCAPE){ if(g.selecting) CancelSelect(); else if(g.drawMode) ExitDraw(); return 0; }
        break;
    case WM_HOTKEY:
        LOG(L"hotkey fired");
        switch(wp){
        case HK_REC: StartRec(); return 0;
        case HK_PAU: TogglePause(); return 0;
        case HK_DRW: ToggleDraw(); return 0;
        case HK_STP: StopRec(true); return 0;
        case HK_ESC: ExitDraw(); return 0; }
        break;
    case WM_REC_OK:
        LOG(L"recording started"); SetTimer(h,1,400,NULL); UpdateStatus(); return 0;
    case WM_REC_BAD:
        g.recording.store(false); KillTimer(h,1);
        if(g.th.joinable()) g.th.join();
        MessageBoxW(h,(L"Encoder failed to start.\nHRESULT: "+HrName((HRESULT)g.hr.load())+
            L"\n\nSee VSRecorder-log.txt.").c_str(),L"VS Recorder",MB_OK|MB_ICONERROR);
        UpdateStatus(); return 0;
    case WM_REC_END:
        if(g.th.joinable()) g.th.join();
        g.recording.store(false); KillTimer(h,1); UpdateStatus(); return 0;
    case WM_DESTROY:
        UnregisterHotKey(h,HK_REC); UnregisterHotKey(h,HK_PAU);
        UnregisterHotKey(h,HK_DRW); UnregisterHotKey(h,HK_STP);
        UnregisterHotKey(h,HK_ESC);
        KillTimer(h,1);
        StopRec(false);
        if(ovlDib){ DeleteObject(ovlDib); ovlDib=NULL; }
        if(uiDib){ DeleteObject(uiDib); uiDib=NULL; }
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h,m,wp,lp);
}

int WINAPI WinMain(HINSTANCE hi,HINSTANCE,LPSTR,int show){
    hInst=hi;
    logPath=Dir()+L"\\VSRecorder-log.txt";
    LOG(L"==== VS Recorder start (glass ui) ====");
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
    wc.hIcon=LoadIconW(hi,MAKEINTRESOURCE(1)); wc.lpszClassName=L"VSMainGlass";
    RegisterClassW(&wc);

    int sw=GetSystemMetrics(SM_CXSCREEN), sh=GetSystemMetrics(SM_CYSCREEN);
    hMain=CreateWindowExW(WS_EX_LAYERED|WS_EX_APPWINDOW,
        L"VSMainGlass",L"VS Recorder",WS_POPUP,
        (sw-UI_W)/2, sh-UI_H-28, UI_W,UI_H, NULL,NULL,hi,NULL);
    if(!hMain){ LOG(L"CreateWindow main FAILED"); return 1; }
    ExclCapture(hMain);
    SetWindowPos(hMain,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE);
    hOvl=MakeOverlay();
    if(!hOvl) LOG(L"CreateWindow overlay FAILED");

    g.rc={0,0,sw&~1,sh&~1};
    g.mode=Mode::Full; g.configured=true;

    ShowWindow(hMain,show);
    RenderMain();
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
