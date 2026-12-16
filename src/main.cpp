
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <mmsystem.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <gdiplus.h>
#include <vector>
#include <deque>
#include <mutex>
#include <thread>
#include <atomic>
#include <condition_variable>
#include <string>
#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cmath>

#pragma comment(lib,"mf.lib")
#pragma comment(lib,"mfplat.lib")
#pragma comment(lib,"mfreadwrite.lib")
#pragma comment(lib,"mfuuid.lib")
#pragma comment(lib,"gdiplus.lib")
#pragma comment(lib,"user32.lib")
#pragma comment(lib,"gdi32.lib")
#pragma comment(lib,"ole32.lib")
#pragma comment(lib,"shell32.lib")
#pragma comment(lib,"winmm.lib")

using namespace Gdiplus;

/* ================= CONSTANTS ================= */
static const int UI_W=500, UI_H=125, PENW=5, FPS=20;
static const int SND_CLICK=0, SND_REC=1, SND_STOP=2, SND_TICK=3, SND_ERR=4;
static const int HK_REC=201, HK_PAU=202, HK_DRW=203, HK_STP=204, HK_ESC=205;
static const int BTN_REC=0, BTN_PAU=1, BTN_DRW=2, BTN_STP=3, BTN_FULL=4, BTN_REG=5;
static const int BTN_SND=8, BTN_MIN=9, BTN_CLOSE=10;

/* ================= TYPES ================= */
struct Stroke { std::vector<POINT> pts; };
struct ClickFx { POINT pos; DWORD t0; };

/* ================= GLOBALS ================= */
static HINSTANCE hInst=NULL;
static HWND hMain=NULL, hOvl=NULL;
static HFONT hFont=NULL;
static std::wstring logPath;

static struct {
    bool configured=false, selecting=false, drawMode=false;
    std::atomic<bool> recording{false}, paused{false}, stopReq{false};
    std::atomic<long> hr{0};
    std::atomic<unsigned> frames{0}, wallMs{0};
    bool modeFull=true;
    RECT rc{0,0,800,600};
    bool sound=true;
    std::vector<Stroke> strokes; std::mutex mtx;
    std::vector<ClickFx> clickFx; std::mutex fxMtx;
    std::mutex writerMtx;
    std::thread recTh, audioTh;
    std::wstring outFile;
    bool hasAudio=false;
} g;

static bool ovlShown=false, selDrag=false;
static POINT selA{0,0}, selB{0,0};
static int hoverId=-1, pressId=-1;
static RECT btn[6], rSnd, rMin, rClose;
static HBITMAP ovlDib=NULL; static void* ovlBits=NULL;
static HBITMAP uiDib=NULL; static void* uiBits=NULL;
static int ovlW=0, ovlH=0, ovlX=0, ovlY=0;
static float hovL[12]={0};
static DWORD flashT0=0, actT0[12]={0};
static HHOOK hMouseHook=NULL;
static bool trayOn=false;

/* ================= LOG ================= */
static void LOG(const std::wstring& s){
    SYSTEMTIME t; GetLocalTime(&t);
    wchar_t b[64]; swprintf_s(b,L"[%02d:%02d:%02d.%03d] ",t.wHour,t.wMinute,t.wSecond,t.wMilliseconds);
    FILE* f=NULL;
    if(_wfopen_s(&f,logPath.c_str(),L"a+, ccs=UTF-8")==0&&f){
        fwprintf(f,L"%s%s\n",b,s.c_str()); fclose(f);
    }
}
static void LOGH(const wchar_t* w,HRESULT hr){
    wchar_t b[160]; swprintf_s(b,L"%s -> 0x%08X",w,(unsigned)hr); LOG(b);
}

/* ================= HELPERS ================= */

/* forward declarations */
static void SavePos();
static void ShowOverlay();
static void RenderMain();
static void HidePanel();
static void ShowPanel();
static void OvlRender();

static BYTE C255(int v){ return (BYTE)(v<0?0:(v>255?255:v)); }
static std::wstring Dir(){
    wchar_t p[MAX_PATH]={}; GetModuleFileNameW(NULL,p,MAX_PATH);
    std::wstring s=p; size_t k=s.find_last_of(L"\\/");
    return k==std::wstring::npos?L".":s.substr(0,k);
}
static std::wstring SaveDir(){
    wchar_t prof[MAX_PATH]={};
    DWORD n=GetEnvironmentVariableW(L"USERPROFILE",prof,MAX_PATH);
    if(n>0&&n<MAX_PATH){
        std::wstring d=std::wstring(prof)+L"\\Videos\\VS Recorder";
        CreateDirectoryW((std::wstring(prof)+L"\\Videos").c_str(),NULL);
        if(CreateDirectoryW(d.c_str(),NULL)||GetLastError()==ERROR_ALREADY_EXISTS) return d;
    }
    return Dir();
}
static std::wstring OutPath(){
    SYSTEMTIME t; GetLocalTime(&t); wchar_t b[160];
    swprintf_s(b,L"VSRecorder_%04d%02d%02d_%02d%02d%02d.mp4",
        t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond);
    return SaveDir()+L"\\"+b;
}
static bool HasData(const std::wstring& p){
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if(!GetFileAttributesExW(p.c_str(),GetFileExInfoStandard,&a)) return false;
    return a.nFileSizeHigh>0||a.nFileSizeLow>1024;
}
static void ExclCapture(HWND h){
    typedef BOOL(WINAPI*F)(HWND,DWORD);
    HMODULE u=GetModuleHandleW(L"user32.dll"); if(!u) return;
    F f=(F)GetProcAddress(u,"SetWindowDisplayAffinity"); if(f) f(h,0x11);
}

/* ================= SOUND (Beep = guaranteed) ================= */
static void Play(int id){
    switch(id){
    case SND_CLICK: Beep(1400,35); break;
    case SND_REC:   Beep(700,60); Beep(1050,80); break;
    case SND_STOP:  Beep(1050,60); Beep(600,80); break;
    case SND_TICK:  Beep(1100,25); break;
    case SND_ERR:   Beep(250,150); break;
    }
}

/* ================= COLOR TABLES (BGRA->NV12) ================= */
static int tYR[256],tYG[256],tYB[256],tUR[256],tUG[256],tUB[256],tVR[256],tVG[256],tVB[256];
static void TablesInit(){
    for(int i=0;i<256;++i){
        tYR[i]=66*i; tYG[i]=129*i; tYB[i]=25*i;
        tUR[i]=-38*i; tUG[i]=-74*i; tUB[i]=112*i;
        tVR[i]=112*i; tVG[i]=-94*i; tVB[i]=-18*i;
    }
}
static void ToNV12(const BYTE* s,int stride,int w,int h,BYTE* nv){
    BYTE* Y=nv; BYTE* UV=nv+(size_t)w*h;
    for(int y=0;y<h;++y){
        const BYTE* p=s+(size_t)y*stride; BYTE* q=Y+(size_t)y*w;
        for(int x=0;x<w;++x){
            q[x]=(BYTE)(((tYR[p[2]]+tYG[p[1]]+tYB[p[0]]+128)>>8)+16);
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
            uv[x]=(BYTE)(((tUR[r]+tUG[gg]+tUB[b]+128)>>8)+128);
            uv[x+1]=(BYTE)(((tVR[r]+tVG[gg]+tVB[b]+128)>>8)+128);
            p0+=8; p1+=8;
        }
    }
}

/* ================= AUDIO CAPTURE THREAD ================= */
static void AudioThread(IMFSinkWriter* wr,DWORD stream,std::atomic<bool>* stop,WAVEFORMATEX* fmt){
    HRESULT hc=CoInitializeEx(NULL,COINIT_MULTITHREADED);
    IMMDeviceEnumerator* enu=NULL; IMMDevice* dev=NULL;
    IAudioClient* ac=NULL; IAudioCaptureClient* cap=NULL;
    HANDLE ev=NULL; bool ok=false;
    HRESULT hr=CoCreateInstance(__uuidof(MMDeviceEnumerator),NULL,CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator),(void**)&enu);
    if(SUCCEEDED(hr)) hr=enu->GetDefaultAudioEndpoint(eRender,eConsole,&dev);
    if(SUCCEEDED(hr)) hr=dev->Activate(__uuidof(IAudioClient),CLSCTX_ALL,NULL,(void**)&ac);
    if(SUCCEEDED(hr)) hr=ac->Initialize(AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK|AUDCLNT_STREAMFLAGS_EVENTCALLBACK,2000000,0,fmt,NULL);
    if(SUCCEEDED(hr)){
        ev=CreateEventW(NULL,FALSE,FALSE,NULL);
        ac->SetEventHandle(ev);
        hr=ac->GetService(__uuidof(IAudioCaptureClient),(void**)&cap);
    }
    if(SUCCEEDED(hr)){ hr=ac->Start(); ok=true; LOG(L"audio loopback OK"); }
    else LOGH(L"audio loopback FAILED",hr);
    const LONGLONG fd=10000000LL/(fmt->nSamplesPerSec?fmt->nSamplesPerSec:48000);
    LONGLONG at=0;
    while(ok&&!stop->load()){
        WaitForSingleObject(ev,200);
        BYTE* data=NULL; UINT32 frames=0; DWORD flags=0;
        hr=cap->GetBuffer(&data,&frames,&flags,NULL,NULL);
        if(SUCCEEDED(hr)&&frames>0){
            UINT32 ds=frames*fmt->nBlockAlign;
            IMFMediaBuffer* buf=NULL; IMFSample* smp=NULL;
            HRESULT h2=MFCreateMemoryBuffer(ds,&buf);
            if(SUCCEEDED(h2)){
                BYTE* dst=NULL; buf->Lock(&dst,NULL,NULL);
                if(flags&AUDCLNT_BUFFERFLAGS_SILENT) memset(dst,0,ds);
                else memcpy(dst,data,ds);
                buf->Unlock(); buf->SetCurrentLength(ds);
                h2=MFCreateSample(&smp);
                if(SUCCEEDED(h2)){
                    smp->AddBuffer(buf);
                    smp->SetSampleTime(at);
                    smp->SetSampleDuration(frames*fd);
                    { std::lock_guard<std::mutex> lk(g.writerMtx);
                      h2=wr->WriteSample(stream,smp); }
                    smp->Release();
                }
                buf->Release();
            }
            if(FAILED(h2)) break;
            at+=frames*fd;
        }
        if(cap) cap->ReleaseBuffer(frames);
    }
    if(ac) ac->Stop();
    if(cap) cap->Release();
    if(ac) ac->Release();
    if(dev) dev->Release();
    if(enu) enu->Release();
    if(ev) CloseHandle(ev);
    if(SUCCEEDED(hc)) CoUninitialize();
}

/* ================= STROKES & CLICK FX ================= */
static bool HaveStrokes(){ std::lock_guard<std::mutex> lk(g.mtx); return !g.strokes.empty(); }
static bool HaveFx(){ std::lock_guard<std::mutex> lk(g.fxMtx); return !g.clickFx.empty(); }

static void PaintStrokes(Graphics& gfx,int ox,int oy){
    Pen pen(Color(255,255,220,0),(REAL)PENW);
    pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound); pen.SetLineJoin(LineJoinRound);
    SolidBrush dot(Color(255,255,220,0));
    std::lock_guard<std::mutex> lk(g.mtx);
    for(const Stroke& s:g.strokes){
        if(s.pts.empty()) continue;
        if(s.pts.size()==1)
            gfx.FillEllipse(&dot,(REAL)(s.pts[0].x-ox)-PENW/2.0f,(REAL)(s.pts[0].y-oy)-PENW/2.0f,(REAL)PENW,(REAL)PENW);
        else
            for(size_t i=1;i<s.pts.size();++i)
                gfx.DrawLine(&pen,s.pts[i-1].x-ox,s.pts[i-1].y-oy,s.pts[i].x-ox,s.pts[i].y-oy);
    }
}
static void PaintClickFx(Graphics& gfx,int ox,int oy){
    DWORD now=GetTickCount();
    std::lock_guard<std::mutex> lk(g.fxMtx);
    for(const ClickFx& f:g.clickFx){
        DWORD age=now-f.t0; if(age>520) continue;
        REAL t=(REAL)age/520.0f;
        REAL x=(REAL)(f.pos.x-ox), y=(REAL)(f.pos.y-oy);
        REAL r=6.0f+t*42.0f;
        int a=(int)(230.0f*(1.0f-t));
        SolidBrush fill(Color(C255((int)(200*(1.0f-t))),255,255,0));
        gfx.FillEllipse(&fill,x-6.0f,y-6.0f,12.0f,12.0f);
        Pen ring(Color(C255(a),255,255,255),2.5f);
        gfx.DrawEllipse(&ring,x-r,y-r,r*2,r*2);
        Pen ring2(Color(C255(a/2),255,255,0),2.0f);
        gfx.DrawEllipse(&ring2,x-r*0.6f,y-r*0.6f,r*1.2f,r*1.2f);
    }
}

/* ================= RECORDING THREAD ================= */
static void RecThread(RECT src){
    HRESULT hc=CoInitializeEx(NULL,COINIT_MULTITHREADED);
    LOG(L"RecThread start");
    const int cw=src.right-src.left, ch=src.bottom-src.top;
    const int inW=cw&~1, inH=ch&~1;
    const int outW=inW, outH=inH; /* native = no distortion */

    g.outFile=OutPath();

    /* create sink writer */
    IMFSinkWriter* wr=NULL; DWORD vStream=0;
    IMFAttributes* at=NULL; MFCreateAttributes(&at,3);
    at->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS,TRUE);
    at->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING,TRUE);
    HRESULT hr=MFCreateSinkWriterFromURL(g.outFile.c_str(),NULL,at,&wr);
    at->Release();
    if(FAILED(hr)){ LOGH(L"CreateSinkWriter",hr); g.hr.store((long)hr);
        PostMessageW(hMain,WM_APP+2,0,0); if(SUCCEEDED(hc)) CoUninitialize(); return; }

    /* video output: H264 */
    IMFMediaType* vOut=NULL; MFCreateMediaType(&vOut);
    vOut->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);
    vOut->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_H264);
    vOut->SetUINT32(MF_MT_AVG_BITRATE,(UINT32)((UINT64)outW*outH*FPS/5));
    vOut->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
    MFSetAttributeSize(vOut,MF_MT_FRAME_SIZE,(UINT32)outW,(UINT32)outH);
    MFSetAttributeRatio(vOut,MF_MT_FRAME_RATE,(UINT32)FPS,1);
    MFSetAttributeRatio(vOut,MF_MT_PIXEL_ASPECT_RATIO,1,1);
    hr=wr->AddStream(vOut,&vStream); vOut->Release();
    if(FAILED(hr)){ LOGH(L"AddStream video",hr); g.hr.store((long)hr);
        wr->Release(); PostMessageW(hMain,WM_APP+2,0,0); if(SUCCEEDED(hc)) CoUninitialize(); return; }

    /* video input: NV12 */
    IMFMediaType* vIn=NULL; MFCreateMediaType(&vIn);
    vIn->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);
    vIn->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_NV12);
    vIn->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
    MFSetAttributeSize(vIn,MF_MT_FRAME_SIZE,(UINT32)inW,(UINT32)inH);
    MFSetAttributeRatio(vIn,MF_MT_FRAME_RATE,(UINT32)FPS,1);
    MFSetAttributeRatio(vIn,MF_MT_PIXEL_ASPECT_RATIO,1,1);
    hr=wr->SetInputMediaType(vStream,vIn,NULL); vIn->Release();
    if(FAILED(hr)){ LOGH(L"SetInputMediaType video",hr); g.hr.store((long)hr);
        wr->Release(); PostMessageW(hMain,WM_APP+2,0,0); if(SUCCEEDED(hc)) CoUninitialize(); return; }

    /* audio: try WASAPI loopback -> AAC */
    DWORD aStream=0; g.hasAudio=false;
    WAVEFORMATEX* mixFmt=NULL;
    {
        IMMDeviceEnumerator* ae=NULL;
        if(SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator),NULL,CLSCTX_ALL,
                                      __uuidof(IMMDeviceEnumerator),(void**)&ae))){
            IMMDevice* ad=NULL;
            if(SUCCEEDED(ae->GetDefaultAudioEndpoint(eRender,eConsole,&ad))){
                IAudioClient* aa=NULL;
                if(SUCCEEDED(ad->Activate(__uuidof(IAudioClient),CLSCTX_ALL,NULL,(void**)&aa))){
                    aa->GetMixFormat(&mixFmt); aa->Release();
                }
                ad->Release();
            }
            ae->Release();
        }
    }
    if(mixFmt){
        IMFMediaType* aOut=NULL; MFCreateMediaType(&aOut);
        aOut->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio);
        aOut->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_AAC);
        aOut->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,mixFmt->nSamplesPerSec);
        aOut->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,mixFmt->nChannels);
        aOut->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,192000);
        aOut->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT,TRUE);
        HRESULT ha=wr->AddStream(aOut,&aStream); aOut->Release();
        if(SUCCEEDED(ha)){
            IMFMediaType* aIn=NULL; MFCreateMediaType(&aIn);
            aIn->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio);
            aIn->SetGUID(MF_MT_SUBTYPE,
                (mixFmt->wFormatTag==WAVE_FORMAT_IEEE_FLOAT)?MFAudioFormat_Float:MFAudioFormat_PCM);
            aIn->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,mixFmt->nSamplesPerSec);
            aIn->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,mixFmt->nChannels);
            aIn->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,mixFmt->wBitsPerSample);
            aIn->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,mixFmt->nBlockAlign);
            aIn->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,mixFmt->nAvgBytesPerSec);
            aIn->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT,TRUE);
            ha=wr->SetInputMediaType(aStream,aIn,NULL); aIn->Release();
        }
        if(SUCCEEDED(ha)) g.hasAudio=true;
        else{ LOGH(L"audio setup failed, video only",ha); CoTaskMemFree(mixFmt); mixFmt=NULL; }
    }

    hr=wr->BeginWriting();
    if(FAILED(hr)){
        if(g.hasAudio){
            LOG(L"BeginWriting failed with audio, retry video-only");
            wr->Release(); wr=NULL; g.hasAudio=false;
            if(mixFmt){ CoTaskMemFree(mixFmt); mixFmt=NULL; }
            /* recreate without audio */
            MFCreateAttributes(&at,3);
            at->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS,TRUE);
            at->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING,TRUE);
            hr=MFCreateSinkWriterFromURL(g.outFile.c_str(),NULL,at,&wr);
            at->Release();
            if(SUCCEEDED(hr)){
                MFCreateMediaType(&vOut);
                vOut->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);
                vOut->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_H264);
                vOut->SetUINT32(MF_MT_AVG_BITRATE,(UINT32)((UINT64)outW*outH*FPS/5));
                vOut->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
                MFSetAttributeSize(vOut,MF_MT_FRAME_SIZE,(UINT32)outW,(UINT32)outH);
                MFSetAttributeRatio(vOut,MF_MT_FRAME_RATE,(UINT32)FPS,1);
                MFSetAttributeRatio(vOut,MF_MT_PIXEL_ASPECT_RATIO,1,1);
                hr=wr->AddStream(vOut,&vStream); vOut->Release();
                if(SUCCEEDED(hr)){
                    MFCreateMediaType(&vIn);
                    vIn->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);
                    vIn->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_NV12);
                    vIn->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
                    MFSetAttributeSize(vIn,MF_MT_FRAME_SIZE,(UINT32)inW,(UINT32)inH);
                    MFSetAttributeRatio(vIn,MF_MT_FRAME_RATE,(UINT32)FPS,1);
                    MFSetAttributeRatio(vIn,MF_MT_PIXEL_ASPECT_RATIO,1,1);
                    hr=wr->SetInputMediaType(vStream,vIn,NULL); vIn->Release();
                }
                if(SUCCEEDED(hr)) hr=wr->BeginWriting();
            }
        }
        if(FAILED(hr)){
            LOGH(L"BeginWriting FINAL FAIL",hr); g.hr.store((long)hr);
            if(wr) wr->Release();
            PostMessageW(hMain,WM_APP+2,0,0);
            if(SUCCEEDED(hc)) CoUninitialize(); return;
        }
    }

    /* start audio thread */
    if(g.hasAudio&&mixFmt){
        g.audioTh=std::thread(AudioThread,wr,aStream,&g.stopReq,mixFmt);
        LOG(L"recording WITH system audio (clicks will be in video)");
    } else {
        LOG(L"recording video only");
    }

    /* capture setup */
    HDC scr=GetDC(NULL), mem=CreateCompatibleDC(scr);
    BITMAPINFO bi{}; bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth=inW; bi.bmiHeader.biHeight=-inH;
    bi.bmiHeader.biPlanes=1; bi.bmiHeader.biBitCount=32; bi.bmiHeader.biCompression=BI_RGB;
    void* bits=NULL;
    HBITMAP dib=CreateDIBSection(scr,&bi,DIB_RGB_COLORS,&bits,NULL,0);
    HGDIOBJ old=SelectObject(mem,dib);
    const size_t ns=(size_t)inW*inH*3/2;
    std::vector<BYTE> nv(ns);
    const LONGLONG nominal=10000000LL/FPS;

    LARGE_INTEGER fq,base; QueryPerformanceFrequency(&fq); QueryPerformanceCounter(&base);
    LONGLONG t0=-1,lastPts=-1,pauseAcc=0,pauseStart=0; bool wasPaused=false;

    PostMessageW(hMain,WM_APP+1,0,0);

    while(!g.stopReq.load()){
        LARGE_INTEGER c; QueryPerformanceCounter(&c);
        LONGLONG nowE=(c.QuadPart-base.QuadPart)*10000000LL/fq.QuadPart;
        bool pz=g.paused.load();
        if(pz&&!wasPaused) pauseStart=nowE;
        if(!pz&&wasPaused) pauseAcc+=nowE-pauseStart;
        wasPaused=pz;
        if(!pz){
            QueryPerformanceCounter(&c);
            LONGLONG frameE=(c.QuadPart-base.QuadPart)*10000000LL/fq.QuadPart-pauseAcc;
            if(t0<0) t0=frameE;
            LONGLONG pts=frameE-t0; if(pts<0) pts=0;
            LONGLONG dur=(lastPts<0)?nominal:(pts-lastPts);
            if(dur<=0) dur=nominal;
            lastPts=pts;

            /* hide overlay during capture */
            bool ovlWas=(hOvl&&IsWindowVisible(hOvl));
            if(ovlWas) ShowWindow(hOvl,SW_HIDE);
            BitBlt(mem,0,0,inW,inH,scr,src.left,src.top,SRCCOPY);
            if(ovlWas) ShowWindow(hOvl,SW_SHOWNA);

            /* draw strokes + click fx into frame */
            if(HaveStrokes()){
                Graphics gfx(mem); gfx.SetSmoothingMode(SmoothingModeAntiAlias);
                PaintStrokes(gfx,src.left,src.top);
            }
            if(HaveFx()){
                Graphics gfx(mem); gfx.SetSmoothingMode(SmoothingModeAntiAlias);
                PaintClickFx(gfx,src.left,src.top);
            }

            ToNV12((const BYTE*)bits,inW*4,inW,inH,nv.data());
            IMFMediaBuffer* buf=NULL; IMFSample* smp=NULL; BYTE* d=NULL;
            hr=MFCreateMemoryBuffer((DWORD)ns,&buf);
            if(SUCCEEDED(hr)) hr=buf->Lock(&d,NULL,NULL);
            if(SUCCEEDED(hr)){ memcpy(d,nv.data(),ns); buf->Unlock(); hr=buf->SetCurrentLength((DWORD)ns); }
            if(SUCCEEDED(hr)) hr=MFCreateSample(&smp);
            if(SUCCEEDED(hr)) hr=smp->AddBuffer(buf);
            if(SUCCEEDED(hr)) hr=smp->SetSampleTime(pts);
            if(SUCCEEDED(hr)) hr=smp->SetSampleDuration(dur);
            if(SUCCEEDED(hr)){
                std::lock_guard<std::mutex> lk(g.writerMtx);
                hr=wr->WriteSample(vStream,smp);
            }
            if(smp) smp->Release();
            if(buf) buf->Release();
            if(FAILED(hr)){ LOGH(L"WriteSample video",hr); break; }
            g.frames.fetch_add(1);
        }
        Sleep(1000/FPS);
    }

    /* stop audio */
    if(g.hasAudio&&g.audioTh.joinable()){ g.stopReq.store(true); g.audioTh.join(); }
    if(mixFmt) CoTaskMemFree(mixFmt);

    LARGE_INTEGER end; QueryPerformanceCounter(&end);
    g.wallMs.store((unsigned)((end.QuadPart-base.QuadPart)*1000/fq.QuadPart));

    HRESULT hf=wr->Finalize(); LOGH(L"Finalize",hf);
    wr->Release();
    SelectObject(mem,old); DeleteObject(dib); DeleteDC(mem); ReleaseDC(NULL,scr);
    if(SUCCEEDED(hr)) hr=hf;
    g.hr.store((long)hr);
    { wchar_t b[256]; swprintf_s(b,L"frames=%u wall=%ums file_ok=%d",
        g.frames.load(),g.wallMs.load(),HasData(g.outFile)?1:0); LOG(b); }
    PostMessageW(hMain,WM_APP+3,0,0);
    if(SUCCEEDED(hc)) CoUninitialize();
    LOG(L"RecThread exit");
}

/* ================= MOUSE HOOK (click sounds + fx) ================= */
static LRESULT CALLBACK MouseHook(int nCode,WPARAM wp,LPARAM lp){
    if(nCode==HC_ACTION&&g.recording.load()&&!g.paused.load()){
        if(wp==WM_LBUTTONDOWN||wp==WM_RBUTTONDOWN||wp==WM_MBUTTONDOWN){
            MSLLHOOKSTRUCT* ms=(MSLLHOOKSTRUCT*)lp;
            { std::lock_guard<std::mutex> lk(g.fxMtx);
              g.clickFx.push_back({ms->pt,GetTickCount()});
              if(g.clickFx.size()>30) g.clickFx.erase(g.clickFx.begin()); }
            Play(SND_CLICK);
        }
    }
    return CallNextHookEx(hMouseHook,nCode,wp,lp);
}

/* ================= TRAY ================= */
static void TrayAdd(){
    if(trayOn) return;
    NOTIFYICONDATAW n{}; n.cbSize=sizeof(n); n.hWnd=hMain; n.uID=1;
    n.uFlags=NIF_MESSAGE|NIF_ICON|NIF_TIP; n.uCallbackMessage=WM_APP+10;
    n.hIcon=LoadIconW(hInst,MAKEINTRESOURCE(1));
    wcscpy_s(n.szTip,L"VS Recorder");
    Shell_NotifyIconW(NIM_ADD,&n); trayOn=true;
}
static void TrayRemove(){
    if(!trayOn) return;
    NOTIFYICONDATAW n{}; n.cbSize=sizeof(n); n.hWnd=hMain; n.uID=1;
    Shell_NotifyIconW(NIM_DELETE,&n); trayOn=false;
}
static void HidePanel(){
    SavePos(); ShowWindow(hMain,SW_HIDE); TrayAdd(); LOG(L"hidden to tray");
}
static void ShowPanel(){
    ShowWindow(hMain,SW_SHOW);
    SetWindowPos(hMain,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE);
    SetForegroundWindow(hMain); TrayRemove();
}
static void SavePos(){
    RECT r; GetWindowRect(hMain,&r);
    wchar_t ini[MAX_PATH]; swprintf_s(ini,L"%s\\settings.ini",Dir().c_str());
    wchar_t b[64]; swprintf_s(b,L"%d",r.left);
    WritePrivateProfileStringW(L"ui",L"x",b,ini);
    swprintf_s(b,L"%d",r.top);
    WritePrivateProfileStringW(L"ui",L"y",b,ini);
}

/* ================= ACTIONS ================= */
static void StartRec(){
    if(g.recording.load()||g.selecting) return;
    RECT s=g.rc;
    if(s.right-s.left<32||s.bottom-s.top<32) return;
    g.stopReq.store(false); g.paused.store(false);
    g.frames.store(0); g.wallMs.store(0); g.hr.store(0);
    g.recording.store(true);
    Play(SND_REC);
    if(g.recTh.joinable()) g.recTh.join();
    g.recTh=std::thread(RecThread,s);
    SetTimer(hMain,3,300,NULL); /* hide panel after 300ms */
}
static void StopRec(bool msg){
    if(!g.recording.load()) return;
    g.stopReq.store(true);
    if(g.recTh.joinable()) g.recTh.join();
    g.recording.store(false); g.paused.store(false);
    Play(SND_STOP);
    ShowPanel();
    if(msg&&HasData(g.outFile)){
        MessageBoxW(hMain,(L"Saved:\n"+g.outFile).c_str(),L"VS Recorder",MB_OK|MB_ICONINFORMATION);
    } else if(msg){
        Play(SND_ERR);
        MessageBoxW(hMain,L"Recording failed. Check VSRecorder-log.txt",L"VS Recorder",MB_OK|MB_ICONERROR);
    }
}
static void TogglePause(){
    if(!g.recording.load()) return;
    g.paused.store(!g.paused.load());
    Play(SND_TICK);
}
static void ToggleDraw(){
    if(g.selecting) return;
    g.drawMode=!g.drawMode;
    Play(SND_TICK);
    ShowOverlay();
}
static void ExitDraw(){
    { std::lock_guard<std::mutex> lk(g.mtx); g.strokes.clear(); }
    g.drawMode=false;
    Play(SND_TICK);
    ShowOverlay();
}

/* ================= OVERLAY ================= */
static void ShowOverlay(){
    if(!hOvl) return;
    if(g.drawMode||g.selecting){
        RECT r=g.rc;
        ovlX=r.left; ovlY=r.top; ovlW=r.right-r.left; ovlH=r.bottom-r.top;
        if(!ovlDib||ovlW!=ovlW){
            if(ovlDib) DeleteObject(ovlDib);
            BITMAPINFO bi{}; bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth=ovlW; bi.bmiHeader.biHeight=-ovlH;
            bi.bmiHeader.biPlanes=1; bi.bmiHeader.biBitCount=32; bi.bmiHeader.biCompression=BI_RGB;
            HDC sc=GetDC(NULL);
            ovlDib=CreateDIBSection(sc,&bi,DIB_RGB_COLORS,&ovlBits,NULL,0);
            ReleaseDC(NULL,sc);
        }
        ovlShown=true;
        SetWindowPos(hOvl,HWND_TOPMOST,ovlX,ovlY,ovlW,ovlH,SWP_SHOWWINDOW|SWP_NOACTIVATE);
    } else {
        ovlShown=false;
        ShowWindow(hOvl,SW_HIDE);
    }
}
static void OvlRender(){
    if(!hOvl||!ovlShown||!ovlDib||!ovlBits||ovlW<=0||ovlH<=0) return;
    memset(ovlBits,0x01,(size_t)ovlW*ovlH*4);
    {
        Bitmap bmp(ovlW,ovlH,ovlW*4,PixelFormat32bppPARGB,(BYTE*)ovlBits);
        Graphics gfx(&bmp);
        gfx.SetSmoothingMode(SmoothingModeAntiAlias);
        if(g.selecting){
            FontFamily fam(L"Segoe UI"); Font f(&fam,20.0f,FontStyleBold);
            SolidBrush wh(Color(255,255,255,255));
            gfx.DrawString(L"Drag to select - Esc cancels",-1,&f,PointF(20,20),&wh);
            if(selDrag){
                RECT r; r.left=std::min(selA.x,selB.x); r.top=std::min(selA.y,selB.y);
                r.right=std::max(selA.x,selB.x); r.bottom=std::max(selA.y,selB.y);
                Pen p(Color(255,255,220,0),3.0f);
                gfx.DrawRectangle(&p,r.left,r.top,r.right-r.left,r.bottom-r.top);
            }
        } else if(g.drawMode){
            PaintStrokes(gfx,ovlX,ovlY);
        }
    }
    HDC sc=GetDC(NULL), mm=CreateCompatibleDC(sc);
    HGDIOBJ o=SelectObject(mm,ovlDib);
    POINT p0{0,0}, dst{ovlX,ovlY}; SIZE sz{ovlW,ovlH};
    BLENDFUNCTION bf; bf.BlendOp=AC_SRC_OVER; bf.BlendFlags=0;
    bf.SourceConstantAlpha=255; bf.AlphaFormat=AC_SRC_ALPHA;
    UpdateLayeredWindow(hOvl,sc,&dst,&sz,mm,&p0,0,&bf,ULW_ALPHA);
    SelectObject(mm,o); DeleteDC(mm); ReleaseDC(NULL,sc);
}

/* ================= UI RENDER ================= */
static void RoundPath(GraphicsPath& p,REAL x,REAL y,REAL w,REAL h,REAL r){
    REAL d=r*2; if(d>w)d=w; if(d>h)d=h;
    p.AddArc(x,y,d,d,180,90); p.AddArc(x+w-d,y,d,d,270,90);
    p.AddArc(x+w-d,y+h-d,d,d,0,90); p.AddArc(x,y+h-d,d,d,90,90);
    p.CloseFigure();
}
static void RenderMain(){
    if(!hMain||!IsWindowVisible(hMain)) return;
    if(!uiDib){
        BITMAPINFO bi{}; bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth=UI_W; bi.bmiHeader.biHeight=-UI_H;
        bi.bmiHeader.biPlanes=1; bi.bmiHeader.biBitCount=32; bi.bmiHeader.biCompression=BI_RGB;
        HDC sc=GetDC(NULL);
        uiDib=CreateDIBSection(sc,&bi,DIB_RGB_COLORS,&uiBits,NULL,0);
        ReleaseDC(NULL,sc);
    }
    if(!uiDib||!uiBits) return;
    memset(uiBits,0,(size_t)UI_W*UI_H*4);
    {
        Bitmap bmp(UI_W,UI_H,UI_W*4,PixelFormat32bppPARGB,(BYTE*)uiBits);
        Graphics gfx(&bmp);
        gfx.SetSmoothingMode(SmoothingModeAntiAlias);
        gfx.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);

        /* glass background */
        GraphicsPath panel;
        RoundPath(panel,0.5f,0.5f,(REAL)UI_W-1,(REAL)UI_H-1,18.0f);
        LinearGradientBrush bg(Rect(0,0,UI_W,UI_H),Color(214,10,10,14),Color(192,26,10,16),LinearGradientModeVertical);
        gfx.FillPath(&bg,&panel);
        Pen bd(Color(66,255,255,255),1.0f); gfx.DrawPath(&bd,&panel);

        /* title */
        FontFamily fam(L"Segoe UI");
        Font ft(&fam,11.5f,FontStyleBold);
        SolidBrush wh(Color(255,255,255,255));
        gfx.DrawString(L"VS RECORDER",-1,&ft,PointF(14,9),&wh);

        /* REC indicator */
        if(g.recording.load()){
            DWORD t=GetTickCount()%1200;
            int a=t<600?150+(int)(105*t/600):255-(int)(105*(t-600)/600);
            SolidBrush dot(Color(C255(a),225,29,42));
            gfx.FillEllipse(&dot,116.0f,14.0f,9.0f,9.0f);
            unsigned sec=g.frames.load()/(unsigned)FPS;
            wchar_t tb[32]; swprintf_s(tb,L"%02u:%02u",sec/60,sec%60);
            Font ftm(&fam,10.0f,FontStyleBold);
            gfx.DrawString(tb,-1,&ftm,PointF(131,10),&wh);
        }

        /* buttons */
        const wchar_t* labels[]={L"Record",L"Pause",L"Draw",L"Stop",L"Full",L"Region"};
        for(int i=0;i<6;++i){
            REAL x=(REAL)btn[i].left, y=(REAL)btn[i].top;
            REAL w=(REAL)(btn[i].right-btn[i].left), h=(REAL)(btn[i].bottom-btn[i].top);
            bool en=true, ac=false;
            if(i==BTN_REC) en=!g.recording.load();
            if(i==BTN_PAU) en=g.recording.load();
            if(i==BTN_DRW) en=!g.selecting;
            if(i==BTN_STP) en=g.recording.load();
            if(i==BTN_FULL) en=!g.recording.load(); ac=g.modeFull;
            if(i==BTN_REG) en=!g.recording.load(); ac=!g.modeFull;

            GraphicsPath bp; RoundPath(bp,x,y,w,h,10.0f);
            if(i==BTN_REC&&en){
                LinearGradientBrush lg(Rect((INT)x,(INT)y,(INT)w,(INT)h),
                    Color(255,255,59,71),Color(255,190,14,28),LinearGradientModeVertical);
                gfx.FillPath(&lg,&bp);
            } else if(ac&&en){
                SolidBrush f(Color(210,190,16,30)); gfx.FillPath(&f,&bp);
                Pen p(Color(200,255,90,100),1.0f); gfx.DrawPath(&p,&bp);
            } else {
                SolidBrush f(Color(en?(28+(int)(30*hovL[i])):14,255,255,255)); gfx.FillPath(&f,&bp);
                Pen p(Color(en?44:20,255,255,255),1.0f); gfx.DrawPath(&p,&bp);
            }
            /* action glow */
            if(actT0[i]){
                DWORD e=GetTickCount()-actT0[i];
                if(e<340){
                    int a=(int)(170*(1.0f-(REAL)e/340));
                    SolidBrush gl(Color(C255(a),225,29,42)); gfx.FillPath(&gl,&bp);
                }
            }
            SolidBrush tx(Color(en?255:96,255,255,255));
            Font fb(&fam,11.0f,FontStyleBold);
            StringFormat sf; sf.SetAlignment(StringAlignmentCenter); sf.SetLineAlignment(StringAlignmentCenter);
            RectF tr(x,y,w,h);
            gfx.DrawString(labels[i],-1,&fb,tr,&sf,&tx);
        }

        /* status */
        Font fs(&fam,9.0f,FontStyleRegular);
        SolidBrush sb(Color(180,255,255,255));
        std::wstring st=g.recording.load()?(g.paused.load()?L"PAUSED":L"RECORDING"):L"READY";
        st+=L"  ·  "+std::wstring(g.modeFull?L"FULL":L"REGION");
        st+=L"  ·  "+std::to_wstring(g.rc.right-g.rc.left)+L"x"+std::to_wstring(g.rc.bottom-g.rc.top);
        st+=L"  ·  "+std::wstring(g.drawMode?L"DRAW ON":L"DRAW OFF");
        RectF r1(14,84,(REAL)UI_W-28,15);
        StringFormat lf; lf.SetTrimming(StringTrimmingEllipsisCharacter);
        gfx.DrawString(st.c_str(),-1,&fs,r1,&lf,&sb);
        std::wstring s2=L"Ctrl+Shift+R/P/D/S  ·  Esc=clear+off  ·  clicks+audio recorded";
        SolidBrush sb2(Color(130,255,255,255));
        RectF r2(14,100,(REAL)UI_W-28,15);
        gfx.DrawString(s2.c_str(),-1,&fs,r2,&lf,&sb2);
    }
    HDC sc=GetDC(NULL), mm=CreateCompatibleDC(sc);
    HGDIOBJ o=SelectObject(mm,uiDib);
    RECT wr; GetWindowRect(hMain,&wr);
    POINT dst{wr.left,wr.top}, p0{0,0}; SIZE sz{UI_W,UI_H};
    BLENDFUNCTION bf; bf.BlendOp=AC_SRC_OVER; bf.BlendFlags=0;
    bf.SourceConstantAlpha=255; bf.AlphaFormat=AC_SRC_ALPHA;
    UpdateLayeredWindow(hMain,sc,&dst,&sz,mm,&p0,0,&bf,ULW_ALPHA);
    SelectObject(mm,o); DeleteDC(mm); ReleaseDC(NULL,sc);
}

/* ================= OVERLAY WNDPROC ================= */
static LRESULT CALLBACK OvlProc(HWND h,UINT m,WPARAM wp,LPARAM lp){
    switch(m){
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h,&ps); OvlRender(); EndPaint(h,&ps); return 0; }
    case WM_LBUTTONDOWN: {
        int x=(short)LOWORD(lp), y=(short)HIWORD(lp);
        if(g.selecting){ selDrag=true; selA={x,y}; selB={x,y}; SetCapture(h); OvlRender(); }
        else if(g.drawMode){
            POINT p{x,y}; ClientToScreen(h,&p);
            Stroke s; s.pts.push_back(p);
            { std::lock_guard<std::mutex> lk(g.mtx); g.strokes.push_back(s); }
            SetCapture(h); OvlRender();
        }
        return 0; }
    case WM_MOUSEMOVE: {
        int x=(short)LOWORD(lp), y=(short)HIWORD(lp);
        if(g.selecting&&selDrag){ selB={x,y}; OvlRender(); }
        else if(g.drawMode&&(wp&MK_LBUTTON)){
            POINT p{x,y}; ClientToScreen(h,&p);
            std::lock_guard<std::mutex> lk(g.mtx);
            if(!g.strokes.empty()){
                auto& v=g.strokes.back().pts;
                if(v.empty()||v.back().x!=p.x||v.back().y!=p.y){ v.push_back(p); OvlRender(); }
            }
        }
        return 0; }
    case WM_LBUTTONUP:
        if(g.selecting&&selDrag){
            selDrag=false; ReleaseCapture();
            RECT r; r.left=std::min(selA.x,selB.x); r.top=std::min(selA.y,selB.y);
            r.right=std::max(selA.x,selB.x); r.bottom=std::max(selA.y,selB.y);
            if(r.right-r.left>=32&&r.bottom-r.top>=32){
                g.rc=r; g.modeFull=false; g.configured=true; g.selecting=false;
                Play(SND_TICK);
            } else { g.selecting=false; }
            ShowOverlay(); RenderMain();
        } else if(g.drawMode) ReleaseCapture();
        return 0;
    case WM_KEYDOWN:
        if(wp==VK_ESCAPE){
            if(g.selecting){ g.selecting=false; ShowOverlay(); RenderMain(); }
            else ExitDraw();
            return 0;
        }
        break;
    }
    return DefWindowProcW(h,m,wp,lp);
}

/* ================= MAIN WNDPROC ================= */
static LRESULT CALLBACK MainProc(HWND h,UINT m,WPARAM wp,LPARAM lp){
    switch(m){
    case WM_CREATE: {
        /* layout */
        int x=12,y=42,gap=6,bw=74,bh=34;
        for(int i=0;i<6;++i){ btn[i]={x+i*(bw+gap),y,x+i*(bw+gap)+bw,y+bh}; }
        rSnd={422,10,440,28}; rMin={446,10,464,28}; rClose={470,10,488,28};
        hFont=CreateFontW(22,0,0,0,FW_BOLD,0,0,0,DEFAULT_CHARSET,0,0,ANTIALIASED_QUALITY,0,L"Segoe UI");
        RegisterHotKey(h,HK_REC,MOD_CONTROL|MOD_SHIFT,'R');
        RegisterHotKey(h,HK_PAU,MOD_CONTROL|MOD_SHIFT,'P');
        RegisterHotKey(h,HK_DRW,MOD_CONTROL|MOD_SHIFT,'D');
        RegisterHotKey(h,HK_STP,MOD_CONTROL|MOD_SHIFT,'S');
        return 0; }
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h,&ps); RenderMain(); EndPaint(h,&ps); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_COMMAND:
        switch(LOWORD(wp)){
        case 100: StartRec(); return 0;
        case 101: TogglePause(); return 0;
        case 102: ToggleDraw(); return 0;
        case 103: StopRec(true); return 0;
        case 104: g.modeFull=true; g.rc={0,0,GetSystemMetrics(SM_CXSCREEN)&~1,GetSystemMetrics(SM_CYSCREEN)&~1}; Play(SND_TICK); RenderMain(); return 0;
        case 105: g.selecting=true; g.drawMode=false; ShowOverlay(); RenderMain(); return 0;
        }
        break;
    case WM_HOTKEY:
        switch(wp){
        case HK_REC: StartRec(); return 0;
        case HK_PAU: TogglePause(); return 0;
        case HK_DRW: ToggleDraw(); return 0;
        case HK_STP: StopRec(true); return 0;
        case HK_ESC: ExitDraw(); return 0;
        }
        break;
    case WM_TIMER:
        if(wp==1) RenderMain();
        else if(wp==3){ KillTimer(h,3); if(g.recording.load()) HidePanel(); }
        return 0;
    case WM_APP+1: /* recording started */
        SetTimer(h,1,400,NULL); RenderMain(); return 0;
    case WM_APP+2: /* recording failed */
        g.recording.store(false); KillTimer(h,1); ShowPanel(); RenderMain();
        MessageBoxW(h,L"Encoder failed. See log.",L"VS Recorder",MB_OK|MB_ICONERROR);
        return 0;
    case WM_APP+3: /* recording ended */
        g.recording.store(false); KillTimer(h,1); RenderMain(); return 0;
    case WM_APP+10: { /* tray */
        WORD ev=LOWORD(lp);
        if(ev==WM_LBUTTONUP||ev==WM_LBUTTONDBLCLK) ShowPanel();
        else if(ev==WM_RBUTTONUP){
            POINT pt; GetCursorPos(&pt);
            HMENU mnu=CreatePopupMenu();
            AppendMenuW(mnu,MF_STRING,1,L"Open");
            AppendMenuW(mnu,MF_STRING,2,L"Stop");
            AppendMenuW(mnu,MF_STRING,3,L"Exit");
            SetForegroundWindow(h);
            int cmd=TrackPopupMenu(mnu,TPM_RETURNCMD,pt.x,pt.y,0,h,NULL);
            DestroyMenu(mnu);
            if(cmd==1) ShowPanel();
            else if(cmd==2) StopRec(true);
            else if(cmd==3) DestroyWindow(h);
        }
        return 0; }
    case WM_DESTROY:
        UnregisterHotKey(h,HK_REC); UnregisterHotKey(h,HK_PAU);
        UnregisterHotKey(h,HK_DRW); UnregisterHotKey(h,HK_STP);
        StopRec(false); TrayRemove(); KillTimer(h,1);
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h,m,wp,lp);
}

/* ================= WINMAIN ================= */
int WINAPI WinMain(HINSTANCE hi,HINSTANCE,LPSTR,int show){
    hInst=hi;
    logPath=Dir()+L"\\VSRecorder-log.txt";
    LOG(L"==== VS Recorder FINAL ====");

    /* single instance */
    HANDLE mtx=CreateMutexW(NULL,TRUE,L"VSRecorder.Single");
    if(mtx&&GetLastError()==ERROR_ALREADY_EXISTS){
        MessageBoxW(NULL,L"Already running (check tray)",L"VS Recorder",MB_OK); return 0;
    }
    SetProcessDPIAware();
    TablesInit();
    CoInitializeEx(NULL,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
    HRESULT hm=MFStartup(MF_VERSION,MFSTARTUP_FULL);
    LOGH(L"MFStartup",hm);
    if(FAILED(hm)){ MessageBoxW(NULL,L"Media Foundation unavailable",L"VS Recorder",MB_OK); return 1; }

    GdiplusStartupInput gi; ULONG_PTR gt=0; GdiplusStartup(&gt,&gi,NULL);

    /* register classes */
    WNDCLASSW wc{}; wc.style=CS_HREDRAW|CS_VREDRAW; wc.lpfnWndProc=MainProc;
    wc.hInstance=hi; wc.hCursor=LoadCursorW(NULL,IDC_ARROW);
    wc.hIcon=LoadIconW(hi,MAKEINTRESOURCE(1)); wc.lpszClassName=L"VSMainF";
    RegisterClassW(&wc);
    WNDCLASSW wc2{}; wc2.lpfnWndProc=OvlProc; wc2.hInstance=hi;
    wc2.hCursor=LoadCursorW(NULL,IDC_CROSS); wc2.lpszClassName=L"VSOvlF";
    RegisterClassW(&wc2);

    int sw=GetSystemMetrics(SM_CXSCREEN), sh=GetSystemMetrics(SM_CYSCREEN);
    hMain=CreateWindowExW(WS_EX_LAYERED|WS_EX_TOPMOST|WS_EX_APPWINDOW,
        L"VSMainF",L"VS Recorder",WS_POPUP,(sw-UI_W)/2,sh-UI_H-30,UI_W,UI_H,NULL,NULL,hi,NULL);
    ExclCapture(hMain);
    hOvl=CreateWindowExW(WS_EX_LAYERED|WS_EX_TOPMOST|WS_EX_TOOLWINDOW,
        L"VSOvlF",L"",WS_POPUP,0,0,100,100,NULL,NULL,hi,NULL);

    g.rc={0,0,sw&~1,sh&~1}; g.modeFull=true; g.configured=true;

    /* mouse hook for click fx + sounds */
    hMouseHook=SetWindowsHookExW(WH_MOUSE_LL,MouseHook,GetModuleHandleW(NULL),0);
    LOG(hMouseHook?L"mouse hook OK":L"mouse hook FAILED");

    ShowWindow(hMain,show);
    RenderMain();
    Play(SND_TICK);
    LOG(L"ready");

    MSG msg{};
    while(GetMessageW(&msg,NULL,0,0)){ TranslateMessage(&msg); DispatchMessageW(&msg); }

    StopRec(false);
    if(hMouseHook) UnhookWindowsHookEx(hMouseHook);
    GdiplusShutdown(gt);
    MFShutdown(); CoUninitialize();
    ReleaseMutex(mtx); CloseHandle(mtx);
    LOG(L"==== exit ====");
    return 0;
}
