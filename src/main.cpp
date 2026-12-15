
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
#include <mutex>
#include <thread>
#include <atomic>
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

#define C_NONE   -1
#define C_DRAG   -2
#define C_MIN     6
#define C_CLOSE   7
#define C_SND     8
#define C_RES     9
#define C_FPS    10

#define HK_REC 201
#define HK_PAU 202
#define HK_DRW 203
#define HK_STP 204
#define HK_ESC 205

#define WM_REC_OK  (WM_APP+1)
#define WM_REC_BAD (WM_APP+2)
#define WM_REC_END (WM_APP+3)
#define WM_TRAY    (WM_APP+10)

#define IDM_SHOW  301
#define IDM_PAUSE 302
#define IDM_STOP  303
#define IDM_HIDE  304
#define IDM_EXIT  305

static const int UI_W = 500;
static const int UI_H = 125;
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
    int resMode=1;          /* 0 native, 1 = 1080p, 2 = 720p */
    int fps=20;             /* 20 or 30 */
    bool sound=true;
    std::vector<Stroke> strokes;
    std::mutex mtx;
    std::thread th;
    std::wstring outMp4, outWmv, hkFail, saveDir;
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
static RECT btn[6], rMin, rClose, rSnd, rRes, rFps;
static std::wstring logPath, iniPath;
static bool trayOn=false;
static HANDLE oneInstance=NULL;

static struct { bool on=false; int id=C_NONE; REAL x=0,y=0; DWORD t0=0; } rip;

/* ---------------- logging ---------------- */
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
static BYTE Clamp255(int v){ return (BYTE)(v<0?0:(v>255?255:v)); }

/* ---------------- settings ---------------- */
static void SettingsInit(){
    wchar_t app[MAX_PATH]={};
    if(SUCCEEDED(SHGetFolderPathW(NULL,CSIDL_APPDATA,NULL,0,app))){
        std::wstring d=std::wstring(app)+L"\\VSRecorder";
        CreateDirectoryW(d.c_str(),NULL);
        iniPath=d+L"\\settings.ini";
    } else iniPath=Dir()+L"\\VSRecorder.ini";
}
static int  GetSet(const wchar_t* k,int def){ return GetPrivateProfileIntW(L"ui",k,def,iniPath.c_str()); }
static void PutSet(const wchar_t* k,int v){
    wchar_t b[32]; swprintf_s(b,L"%d",v);
    WritePrivateProfileStringW(L"ui",k,b,iniPath.c_str());
}
static void SavePos(){
    if(!hMain) return;
    RECT r; GetWindowRect(hMain,&r);
    PutSet(L"x",r.left); PutSet(L"y",r.top);
}
static void LoadSettings(){
    g.sound   = GetSet(L"sound",1)!=0;
    g.resMode = std::max(0,std::min(2,GetSet(L"res",1)));
    int f     = GetSet(L"fps",20);
    g.fps     = (f==30)?30:20;
}

/* ---------------- sound (synthesised, no assets) ---------------- */
static std::vector<BYTE> wavClick, wavRec, wavStop, wavTick, wavErr;
static void GenTone(std::vector<BYTE>& out,double f0,double f1,double ms,double vol,int shape){
    const int rate=44100;
    int n=(int)(ms*0.001*rate);
    if(n<1) n=1;
    DWORD data=n*2, riff=36+data;
    out.clear(); out.resize(44+data);
    BYTE* p=out.data();
    memcpy(p,"RIFF",4); p+=4; memcpy(p,&riff,4); p+=4;
    memcpy(p,"WAVE",4); p+=4; memcpy(p,"fmt ",4); p+=4;
    DWORD fmt=16; memcpy(p,&fmt,4); p+=4;
    WORD pcm=1,ch=1; memcpy(p,&pcm,2); p+=2; memcpy(p,&ch,2); p+=2;
    DWORD sr=rate,br=rate*2; memcpy(p,&sr,4); p+=4; memcpy(p,&br,4); p+=4;
    WORD al=2,bits=16; memcpy(p,&al,2); p+=2; memcpy(p,&bits,2); p+=2;
    memcpy(p,"data",4); p+=4; memcpy(p,&data,4); p+=4;
    short* s=(short*)p;
    double ph=0.0;
    for(int i=0;i<n;++i){
        double t=(double)i/n;
        double f=f0+(f1-f0)*t;
        ph += 2.0*3.14159265358979*f/rate;
        double v=std::sin(ph);
        if(shape==1) v = v>=0 ? 0.6 : -0.6;
        double atk = std::min(1.0, i/(0.004*rate));
        double env = atk * std::pow(1.0-t, 2.2);
        int q=(int)(v*env*vol*32767.0);
        s[i]=(short)(q>32767?32767:(q<-32768?-32768:q));
    }
}
static void SoundInit(){
    GenTone(wavClick,1480,1180, 42,0.30,0);
    GenTone(wavRec,   620,1040,165,0.34,0);
    GenTone(wavStop,  980, 420,185,0.32,0);
    GenTone(wavTick,  900, 900, 30,0.22,0);
    GenTone(wavErr,   240, 180,210,0.28,1);
}
static void Play(std::vector<BYTE>& w){
    if(!g.sound || w.empty()) return;
    PlaySoundW((LPCWSTR)w.data(),NULL,SND_MEMORY|SND_ASYNC|SND_NODEFAULT);
}

/* ---------------- output paths ---------------- */
static std::wstring SaveDir(){
    if(!g.saveDir.empty()) return g.saveDir;
    wchar_t v[MAX_PATH]={};
    std::wstring base;
    if(SUCCEEDED(SHGetFolderPathW(NULL,CSIDL_MYVIDEO,NULL,0,v))) base=v;
    else{
        wchar_t u[MAX_PATH]={};
        if(SUCCEEDED(SHGetFolderPathW(NULL,CSIDL_PROFILE,NULL,0,u))) base=std::wstring(u)+L"\\Videos";
        else base=Dir();
    }
    CreateDirectoryW(base.c_str(),NULL);
    std::wstring d=base+L"\\VS Recorder";
    CreateDirectoryW(d.c_str(),NULL);
    DWORD a=GetFileAttributesW(d.c_str());
    g.saveDir = (a!=INVALID_FILE_ATTRIBUTES && (a&FILE_ATTRIBUTE_DIRECTORY)) ? d : Dir();
    return g.saveDir;
}
static std::wstring Stamp(const wchar_t* ext){
    SYSTEMTIME t; GetLocalTime(&t); wchar_t b[160];
    swprintf_s(b,L"VSRecorder_%04d%02d%02d_%02d%02d%02d.%s",
        t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,ext);
    return SaveDir()+L"\\"+b;
}
static void OutSize(int cw,int ch,int& tw,int& th){
    if(g.resMode==1){ tw=1920; th=1080; }
    else if(g.resMode==2){ tw=1280; th=720; }
    else { tw=cw&~1; th=ch&~1; }
}
static const wchar_t* ResLabel(){
    return g.resMode==1?L"1080p":(g.resMode==2?L"720p":L"NATIVE");
}

void UpdateStatus(); void RenderMain(); void ShowOverlay(); void SetFull();
void StartSelect(); void StopRec(bool); void ExitDraw(); void TogglePause();
static void EscHotkey(bool); static void SyncTray(); static void HidePanel(); static void ShowPanel();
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
            uv[x]  =(BYTE)(((-38*r-74*gg+112*b+128)>>8)+128);
            uv[x+1]=(BYTE)(((112*r-94*gg- 18*b+128)>>8)+128);
            p0+=8; p1+=8;
        }
    }
}

/* ---------------- strokes ---------------- */
static void PaintStrokes(Graphics& gfx,int ox,int oy,double sc,double dx,double dy){
    gfx.ScaleTransform((REAL)sc,(REAL)sc);
    gfx.TranslateTransform((REAL)-ox,(REAL)-oy);
    if(dx!=0.0||dy!=0.0) gfx.TranslateTransform((REAL)dx,(REAL)dy,MatrixOrderAppend);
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
        memset(ovlBits,0x01,(size_t)w*h*4);
        Bitmap bmp(w,h,w*4,PixelFormat32bppPARGB,(BYTE*)ovlBits);
        Graphics gfx(&bmp);
        gfx.SetSmoothingMode(SmoothingModeAntiAlias);
        gfx.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        if(g.selecting){
            FontFamily fam(L"Segoe UI");
            const FontFamily* fp = (fam.GetLastStatus()==Ok)?&fam:FontFamily::GenericSansSerif();
            Font f(fp,20.0f,FontStyleBold);
            SolidBrush sh(Color(160,0,0,0)); SolidBrush wh(Color(255,255,255,255));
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
            PaintStrokes(gfx,ovlX,ovlY,1.0,0.0,0.0);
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
        if(hMain && IsWindowVisible(hMain))
            SetWindowPos(hMain,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    } else { ovlShown=false; ShowWindow(hOvl,SW_HIDE); }
}

/* ---------------- tray ---------------- */
static void TrayTip(){
    if(!trayOn) return;
    NOTIFYICONDATAW n{}; n.cbSize=sizeof(n); n.hWnd=hMain; n.uID=1; n.uFlags=NIF_TIP;
    unsigned sec=g.frames.load()/(unsigned)(g.fps>0?g.fps:20);
    wchar_t tip[128];
    if(g.recording.load())
        swprintf_s(tip,L"VS Recorder — %s %02u:%02u\nCtrl+Shift+S stops",
                   g.paused.load()?L"Paused":L"Recording",sec/60,sec%60);
    else swprintf_s(tip,L"VS Recorder — idle\nClick to open");
    wcscpy_s(n.szTip,tip);
    Shell_NotifyIconW(NIM_MODIFY,&n);
}
static void TrayAdd(){
    if(trayOn) return;
    NOTIFYICONDATAW n{}; n.cbSize=sizeof(n);
    n.hWnd=hMain; n.uID=1;
    n.uFlags=NIF_MESSAGE|NIF_ICON|NIF_TIP;
    n.uCallbackMessage=WM_TRAY;
    n.hIcon=LoadIconW(hInst,MAKEINTRESOURCE(1));
    wcscpy_s(n.szTip,L"VS Recorder");
    Shell_NotifyIconW(NIM_ADD,&n);
    n.uVersion=NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION,&n);
    trayOn=true; TrayTip();
}
static void TrayRemove(){
    if(!trayOn) return;
    NOTIFYICONDATAW n{}; n.cbSize=sizeof(n); n.hWnd=hMain; n.uID=1;
    Shell_NotifyIconW(NIM_DELETE,&n);
    trayOn=false;
}
static void SyncTray(){
    bool need = g.recording.load() || (hMain && !IsWindowVisible(hMain));
    if(need) TrayAdd(); else TrayRemove();
}
static void HidePanel(){
    if(!hMain) return;
    SavePos();
    ShowWindow(hMain,SW_HIDE);
    TrayAdd();
    LOG(L"panel hidden to tray");
    if(g.drawMode && hOvl){ SetForegroundWindow(hOvl); SetFocus(hOvl); }
}
static void ShowPanel(){
    if(!hMain) return;
    ShowWindow(hMain,SW_SHOW);
    SetWindowPos(hMain,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE);
    RenderMain();
    SetForegroundWindow(hMain); SetFocus(hMain);
    SyncTray();
    LOG(L"panel restored");
}
static void TrayMenu(){
    POINT pt; GetCursorPos(&pt);
    HMENU m=CreatePopupMenu();
    AppendMenuW(m,MF_STRING,IDM_SHOW,L"Open VS Recorder");
    AppendMenuW(m,MF_STRING,IDM_HIDE,L"Hide panel");
    AppendMenuW(m,MF_SEPARATOR,0,NULL);
    AppendMenuW(m,g.recording.load()?MF_STRING:MF_STRING|MF_GRAYED,IDM_PAUSE,
                g.paused.load()?L"Resume recording":L"Pause recording");
    AppendMenuW(m,g.recording.load()?MF_STRING:MF_STRING|MF_GRAYED,IDM_STOP,L"Stop and save");
    AppendMenuW(m,MF_SEPARATOR,0,NULL);
    AppendMenuW(m,MF_STRING,IDM_EXIT,L"Exit");
    SetForegroundWindow(hMain);
    int cmd=TrackPopupMenu(m,TPM_RETURNCMD|TPM_RIGHTBUTTON|TPM_NONOTIFY,pt.x,pt.y,0,hMain,NULL);
    DestroyMenu(m);
    PostMessageW(hMain,WM_NULL,0,0);
    switch(cmd){
    case IDM_SHOW: ShowPanel(); break;
    case IDM_HIDE: HidePanel(); break;
    case IDM_PAUSE: TogglePause(); break;
    case IDM_STOP: StopRec(true); break;
    case IDM_EXIT: DestroyWindow(hMain); break;
    }
}

/* ---------------- encoder ---------------- */
static HRESULT OpenWriter(int w,int h,int fps,const std::wstring& f,IMFSinkWriter** pw,DWORD* ps,bool wmv){
    IMFSinkWriter* wr=NULL; IMFAttributes* at=NULL;
    IMFMediaType* ot=NULL; IMFMediaType* it=NULL; HRESULT hr;
    hr=MFCreateAttributes(&at,2); if(FAILED(hr)) return hr;
    at->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS,TRUE);
    at->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING,TRUE);
    hr=MFCreateSinkWriterFromURL(f.c_str(),NULL,at,&wr);
    at->Release();
    if(FAILED(hr)){ LOGH(L"MFCreateSinkWriterFromURL",hr); return hr; }
    UINT32 br=(UINT32)std::min<UINT64>(24000000ULL,std::max<UINT64>(2000000ULL,(UINT64)w*h*fps/6));
    hr=MFCreateMediaType(&ot); if(FAILED(hr)) goto bad;
    ot->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);
    ot->SetGUID(MF_MT_SUBTYPE,wmv?MFVideoFormat_WMV3:MFVideoFormat_H264);
    ot->SetUINT32(MF_MT_AVG_BITRATE,br);
    ot->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
    MFSetAttributeSize(ot,MF_MT_FRAME_SIZE,(UINT32)w,(UINT32)h);
    MFSetAttributeRatio(ot,MF_MT_FRAME_RATE,(UINT32)fps,1);
    MFSetAttributeRatio(ot,MF_MT_PIXEL_ASPECT_RATIO,1,1);
    hr=wr->AddStream(ot,ps); if(FAILED(hr)){ LOGH(L"AddStream",hr); goto bad; }
    hr=MFCreateMediaType(&it); if(FAILED(hr)) goto bad;
    it->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);
    it->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_NV12);
    it->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
    MFSetAttributeSize(it,MF_MT_FRAME_SIZE,(UINT32)w,(UINT32)h);
    MFSetAttributeRatio(it,MF_MT_FRAME_RATE,(UINT32)fps,1);
    MFSetAttributeRatio(it,MF_MT_PIXEL_ASPECT_RATIO,1,1);
    hr=wr->SetInputMediaType(*ps,it,NULL);
    if(FAILED(hr)){ LOGH(L"SetInputMediaType(NV12)",hr); goto bad; }
    /* --- try to add system audio (WASAPI loopback -> AAC) --- */
    DWORD audioStream=0; bool hasAudio=false;
    std::thread audioTh; WAVEFORMATEX* mixFmt=NULL;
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
        IMFMediaType* ao=NULL; MFCreateMediaType(&ao);
        ao->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio);
        ao->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_AAC);
        ao->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,mixFmt->nSamplesPerSec);
        ao->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,mixFmt->nChannels);
        ao->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,192000);
        ao->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT,TRUE);
        HRESULT ha=wr->AddStream(ao,&audioStream);
        ao->Release();
        if(SUCCEEDED(ha)){
            IMFMediaType* ai=NULL; MFCreateMediaType(&ai);
            ai->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio);
            ai->SetGUID(MF_MT_SUBTYPE,
                (mixFmt->wFormatTag==WAVE_FORMAT_IEEE_FLOAT)?MFAudioFormat_Float:MFAudioFormat_PCM);
            ai->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,mixFmt->nSamplesPerSec);
            ai->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,mixFmt->nChannels);
            ai->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,mixFmt->wBitsPerSample);
            ai->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,mixFmt->nBlockAlign);
            ai->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,mixFmt->nAvgBytesPerSec);
            ai->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT,TRUE);
            ha=wr->SetInputMediaType(audioStream,ai,NULL);
            ai->Release();
        }
        if(SUCCEEDED(ha)){
            hasAudio=true;
            LOG(L"audio stream configured");
        } else {
            LOGH(L"audio stream FAILED, video only",ha);
            CoTaskMemFree(mixFmt); mixFmt=NULL;
        }
    }
    /* --- try to add system audio (WASAPI loopback -> AAC) --- */
    DWORD audioStream=0; bool hasAudio=false;
    std::thread audioTh; WAVEFORMATEX* mixFmt=NULL;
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
        IMFMediaType* ao=NULL; MFCreateMediaType(&ao);
        ao->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio);
        ao->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_AAC);
        ao->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,mixFmt->nSamplesPerSec);
        ao->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,mixFmt->nChannels);
        ao->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,192000);
        ao->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT,TRUE);
        HRESULT ha=wr->AddStream(ao,&audioStream);
        ao->Release();
        if(SUCCEEDED(ha)){
            IMFMediaType* ai=NULL; MFCreateMediaType(&ai);
            ai->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio);
            ai->SetGUID(MF_MT_SUBTYPE,
                (mixFmt->wFormatTag==WAVE_FORMAT_IEEE_FLOAT)?MFAudioFormat_Float:MFAudioFormat_PCM);
            ai->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,mixFmt->nSamplesPerSec);
            ai->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,mixFmt->nChannels);
            ai->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,mixFmt->wBitsPerSample);
            ai->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,mixFmt->nBlockAlign);
            ai->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,mixFmt->nAvgBytesPerSec);
            ai->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT,TRUE);
            ha=wr->SetInputMediaType(audioStream,ai,NULL);
            ai->Release();
        }
        if(SUCCEEDED(ha)){
            hasAudio=true;
            LOG(L"audio stream configured");
        } else {
            LOGH(L"audio stream FAILED, video only",ha);
            CoTaskMemFree(mixFmt); mixFmt=NULL;
        }
    }
    hr=wr->BeginWriting();
    if(FAILED(hr) && hasAudio){
        LOG(L"BeginWriting failed with audio, retrying video-only");
        /* destroy and recreate without audio */
        wr->Release(); wr=NULL;
        CoTaskMemFree(mixFmt); mixFmt=NULL; hasAudio=false;
        hr=OpenWriter(inW,inH,inW,inH,mp4,&wr,&st,false);
        if(SUCCEEDED(hr)) hr=wr->BeginWriting();
    }
    if(FAILED(hr)){
        LOGH(L"BeginWriting FAILED",hr);
        g.hr.store((long)hr);
        if(wr) wr->Release();
        PostMessageW(hMain,WM_REC_BAD,0,0);
        if(SUCCEEDED(hc)) CoUninitialize(); return;
    }
    if(hasAudio){
        audioTh=std::thread(AudioCaptureThread,wr,audioStream,&g.stopReq,mixFmt);
        LOG(L"recording WITH system audio");
    } else {
        LOG(L"recording video only");
    }
    if(FAILED(hr) && hasAudio){
        LOG(L"BeginWriting failed with audio, retrying video-only");
        /* destroy and recreate without audio */
        wr->Release(); wr=NULL;
        CoTaskMemFree(mixFmt); mixFmt=NULL; hasAudio=false;
        hr=OpenWriter(inW,inH,inW,inH,mp4,&wr,&st,false);
        if(SUCCEEDED(hr)) hr=wr->BeginWriting();
    }
    if(FAILED(hr)){
        LOGH(L"BeginWriting FAILED",hr);
        g.hr.store((long)hr);
        if(wr) wr->Release();
        PostMessageW(hMain,WM_REC_BAD,0,0);
        if(SUCCEEDED(hc)) CoUninitialize(); return;
    }
    if(hasAudio){
        audioTh=std::thread(AudioCaptureThread,wr,audioStream,&g.stopReq,mixFmt);
        LOG(L"recording WITH system audio");
    } else {
        LOG(L"recording video only");
    } if(FAILED(hr)){ LOGH(L"BeginWriting",hr); goto bad; }
    ot->Release(); it->Release(); *pw=wr; return S_OK;
bad:
    if(ot) ot->Release();
    if(it) it->Release();
    wr->Release(); return hr;
}


static void AudioCaptureThread(IMFSinkWriter* wr, DWORD audioStream,
                                std::atomic<bool>* stopFlag, WAVEFORMATEX* fmt){
    HRESULT hc=CoInitializeEx(NULL,COINIT_MULTITHREADED);
    IMMDeviceEnumerator* enu=NULL; IMMDevice* dev=NULL;
    IAudioClient* ac=NULL; IAudioCaptureClient* cap=NULL;
    HANDLE aEvt=NULL; bool ok=false;
    HRESULT hr=CoCreateInstance(__uuidof(MMDeviceEnumerator),NULL,CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator),(void**)&enu);
    if(SUCCEEDED(hr)) hr=enu->GetDefaultAudioEndpoint(eRender,eConsole,&dev);
    if(SUCCEEDED(hr)) hr=dev->Activate(__uuidof(IAudioClient),CLSCTX_ALL,NULL,(void**)&ac);
    if(SUCCEEDED(hr)) hr=ac->Initialize(AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK|AUDCLNT_STREAMFLAGS_EVENTCALLBACK,2000000,0,fmt,NULL);
    if(SUCCEEDED(hr)){
        aEvt=CreateEventW(NULL,FALSE,FALSE,NULL);
        ac->SetEventHandle(aEvt);
        hr=ac->GetService(__uuidof(IAudioCaptureClient),(void**)&cap);
    }
    if(SUCCEEDED(hr)){ hr=ac->Start(); ok=true; LOG(L"audio loopback started"); }
    else{ LOGH(L"audio loopback FAILED",hr); }
    const LONGLONG fd=10000000LL/(fmt->nSamplesPerSec?fmt->nSamplesPerSec:48000);
    LONGLONG at=0;
    while(ok&&!stopFlag->load()){
        WaitForSingleObject(aEvt,200);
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
                    { std::lock_guard<std::mutex> lk(gWriterMtx);
                      h2=wr->WriteSample(audioStream,smp); }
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
    if(aEvt) CloseHandle(aEvt);
    if(SUCCEEDED(hc)) CoUninitialize();
    LOG(L"audio thread exit");
}

static void RecThread(RECT src,int tw,int th,int fps,std::wstring mp4,std::wstring wmv){
    HRESULT hc=CoInitializeEx(NULL,COINIT_MULTITHREADED);
    LOG(L"RecThread start");
    IMFSinkWriter* wr=NULL; DWORD st=0; HRESULT hr=S_OK; bool useWmv=false;
    if(!mfReady) hr=MF_E_NOT_INITIALIZED;
    if(SUCCEEDED(hr)){
        hr=OpenWriter(tw,th,fps,mp4,&wr,&st,false);
        if(FAILED(hr)){
            LOG(L"H264 unavailable, falling back to WMV3");
            HRESULT h2=OpenWriter(tw,th,fps,wmv,&wr,&st,true);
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

    const int sw=src.right-src.left, sh=src.bottom-src.top;
    const double sc=std::min((double)tw/sw,(double)th/sh);
    int dw=(int)(sw*sc)&~1, dh=(int)(sh*sc)&~1;
    if(dw<2) dw=2; if(dh<2) dh=2;
    const int dx=((tw-dw)/2)&~1, dy=((th-dh)/2)&~1;
    const bool exact=(dw==sw && dh==sh);
    { wchar_t b[192]; swprintf_s(b,L"capture %dx%d -> out %dx%d  fit %dx%d @%d,%d fps=%d",
        sw,sh,tw,th,dw,dh,dx,dy,fps); LOG(b); }

    HDC scr=GetDC(NULL), mem=CreateCompatibleDC(scr);
    BITMAPINFO bi{}; bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth=tw; bi.bmiHeader.biHeight=-th;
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
    SetStretchBltMode(mem,HALFTONE);
    SetBrushOrgEx(mem,0,0,NULL);

    const size_t ns=(size_t)tw*th*3/2;
    std::vector<BYTE> nv(ns);
    const LONGLONG dur=10000000LL/fps;
    LONGLONG t=0;
    PostMessageW(hMain,WM_REC_OK,0,0);

    LARGE_INTEGER fq,nx; QueryPerformanceFrequency(&fq); QueryPerformanceCounter(&nx);
    const LONGLONG step=fq.QuadPart/fps;
    const int curW=GetSystemMetrics(SM_CXCURSOR), curH=GetSystemMetrics(SM_CYCURSOR);

    while(!g.stopReq.load()){
        if(!g.paused.load()){
            if(dx||dy) PatBlt(mem,0,0,tw,th,BLACKNESS);
            bool ovlWasShown=(hOvl&&IsWindowVisible(hOvl));
            if(ovlWasShown) ShowWindow(hOvl,SW_HIDE);
            if(exact) BitBlt(mem,dx,dy,sw,sh,scr,src.left,src.top,SRCCOPY);
            if(ovlWasShown) ShowWindow(hOvl,SW_SHOWNA);
            else StretchBlt(mem,dx,dy,dw,dh,scr,src.left,src.top,sw,sh,SRCCOPY);

            CURSORINFO ci{}; ci.cbSize=sizeof(ci);
            if(GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING)){
                ICONINFO ii{};
                int hx=0,hy=0;
                if(GetIconInfo(ci.hCursor,&ii)){
                    hx=(int)ii.xHotspot; hy=(int)ii.yHotspot;
                    if(ii.hbmMask)  DeleteObject(ii.hbmMask);
                    if(ii.hbmColor) DeleteObject(ii.hbmColor);
                }
                int px=dx+(int)((ci.ptScreenPos.x-src.left)*sc)-(int)(hx*sc);
                int py=dy+(int)((ci.ptScreenPos.y-src.top )*sc)-(int)(hy*sc);
                DrawIconEx(mem,px,py,ci.hCursor,(int)(curW*sc),(int)(curH*sc),0,NULL,DI_NORMAL);
            }

            { Graphics gfx(mem); gfx.SetSmoothingMode(SmoothingModeAntiAlias);
              PaintStrokes(gfx,src.left,src.top,sc,(double)dx,(double)dy); }

            ToNV12((const BYTE*)bits,tw*4,tw,th,nv.data());

            IMFMediaBuffer* buf=NULL; IMFSample* smp=NULL; BYTE* d=NULL;
            hr=MFCreateMemoryBuffer((DWORD)ns,&buf);
            if(SUCCEEDED(hr)) hr=buf->Lock(&d,NULL,NULL);
            if(SUCCEEDED(hr)){ memcpy(d,nv.data(),ns); buf->Unlock(); hr=buf->SetCurrentLength((DWORD)ns); }
            if(SUCCEEDED(hr)) hr=MFCreateSample(&smp);
            if(SUCCEEDED(hr)) hr=smp->AddBuffer(buf);
            if(SUCCEEDED(hr)) hr=smp->SetSampleTime(t);
            if(SUCCEEDED(hr)) hr=smp->SetSampleDuration(dur);
            if(SUCCEEDED(hr)) { std::lock_guard<std::mutex> lk(gWriterMtx); hr=wr->WriteSample(st,smp); }
            if(smp) smp->Release();
            if(buf) buf->Release();
            if(FAILED(hr)){ LOGH(L"WriteSample",hr); g.hr.store((long)hr); break; }
            t+=dur; g.frames.fetch_add(1);
        }
        nx.QuadPart+=step;
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        LONGLONG ms=(nx.QuadPart-now.QuadPart)*1000/fq.QuadPart;
        if(ms>0) Sleep((DWORD)std::min<LONGLONG>(ms,1000/fps));
        else { QueryPerformanceCounter(&nx); Sleep(1); }
    }
    if(hasAudio){ g.stopReq.store(true); if(audioTh.joinable()) audioTh.join(); }
    if(mixFmt) CoTaskMemFree(mixFmt);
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
        Play(wavErr);
        MessageBoxW(hMain,L"Windows Media Foundation is unavailable.\nOn Windows 'N' editions install the Media Feature Pack.",
                    L"VS Recorder",MB_OK|MB_ICONERROR); return;
    }
    RECT s=g.rc;
    int cw=(s.right-s.left)&~1, ch=(s.bottom-s.top)&~1;
    if(cw<32||ch<32){
        Play(wavErr);
        MessageBoxW(hMain,L"Capture area is too small (min 32x32).",L"VS Recorder",MB_OK|MB_ICONWARNING); return;
    }
    s.right=s.left+cw; s.bottom=s.top+ch;
    int tw,th; OutSize(cw,ch,tw,th);
    g.outMp4=Stamp(L"mp4"); g.outWmv=Stamp(L"mp4");
    g.stopReq.store(false); g.paused.store(false);
    g.hr.store(0); g.fileOk.store(false); g.usedWmv.store(0); g.frames.store(0);
    if(g.th.joinable()) g.th.join();
    g.recording.store(true);
    Play(wavRec);
    HidePanel();
    UpdateStatus();
    g.th=std::thread(RecThread,s,tw,th,g.fps,g.outMp4,g.outWmv);
}
static void StopRec(bool msg){
    if(!g.recording.load()) return;
    LOG(L"StopRec");
    g.stopReq.store(true);
    if(g.th.joinable()) g.th.join();
    g.recording.store(false); g.paused.store(false);
    KillTimer(hMain,1);
    Play(wavStop);
    ShowPanel();
    SyncTray();
    UpdateStatus();
    if(msg){
        std::wstring f=g.usedWmv.load()?g.outWmv:g.outMp4;
        if(g.fileOk.load()){
            MessageBoxW(hMain,(L"Saved\n\n"+f).c_str(),L"VS Recorder",MB_OK|MB_ICONINFORMATION);
        } else {
            Play(wavErr);
            MessageBoxW(hMain,(L"No valid file was produced.\nHRESULT: "+HrName((HRESULT)g.hr.load())+
                L"\n\nSee VSRecorder-log.txt beside the EXE.").c_str(),
                L"VS Recorder",MB_OK|MB_ICONERROR);
        }
    }
}
static void TogglePause(){
    if(!g.recording.load()) return;
    g.paused.store(!g.paused.load());
    LOG(g.paused.load()?L"pause":L"resume");
    Play(wavTick); TrayTip(); UpdateStatus();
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
    Play(wavTick);
    if(g.drawMode){ if(hOvl){ SetForegroundWindow(hOvl); SetFocus(hOvl); } }
    else if(hMain && IsWindowVisible(hMain)){ SetForegroundWindow(hMain); SetFocus(hMain); }
    UpdateStatus();
}
void ExitDraw(){
    { std::lock_guard<std::mutex> lk(g.mtx); g.strokes.clear(); }
    g.drawMode=false;
    EscHotkey(false);
    ShowOverlay();
    Play(wavTick);
    if(hMain && IsWindowVisible(hMain)){ SetForegroundWindow(hMain); SetFocus(hMain); }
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
    Play(wavTick); ShowOverlay(); UpdateStatus();
}
static void SetFull(){
    if(g.recording.load()) return;
    g.rc={0,0,GetSystemMetrics(SM_CXSCREEN)&~1,GetSystemMetrics(SM_CYSCREEN)&~1};
    g.mode=Mode::Full; g.configured=true;
    LOG(L"mode full"); Play(wavTick); ShowOverlay(); UpdateStatus();
}
static void StartSelect(){
    if(g.recording.load()) return;
    g.selecting=true; g.drawMode=false; EscHotkey(false);
    LOG(L"select region"); Play(wavTick); ShowOverlay();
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
    wc.lpszClassName=L"VSOvlProd"; wc.hCursor=LoadCursorW(NULL,IDC_CROSS);
    RegisterClassW(&wc);
    return CreateWindowExW(WS_EX_LAYERED|WS_EX_TOPMOST|WS_EX_TOOLWINDOW,
        L"VSOvlProd",L"",WS_POPUP,0,0,100,100,NULL,NULL,hInst,NULL);
}

/* ================= GLASS UI ================= */
static void Layout(){
    const int pad=12,gap=6,bw=74,bh=34,by=42;
    for(int i=0;i<6;++i){ int x=pad+i*(bw+gap); btn[i]={x,by,x+bw,by+bh}; }
    rRes  ={104,10,180,28};
    rFps  ={186,10,238,28};
    rSnd  ={422,10,440,28};
    rMin  ={446,10,464,28};
    rClose={470,10,488,28};
}
static bool CtrlVisible(int id){
    if(id==C_RES||id==C_FPS) return !g.recording.load();
    return true;
}
static bool CtrlEnabled(int id){
    switch(id){
    case 0: return !g.recording.load() && !g.selecting;
    case 1: return g.recording.load();
    case 2: return !g.selecting;
    case 3: return g.recording.load();
    case 4: case 5: return !g.recording.load();
    case C_RES: case C_FPS: return !g.recording.load() && !g.selecting;
    default: return true;
    }
}
static bool CtrlActive(int id){
    switch(id){
    case 1: return g.paused.load();
    case 2: return g.drawMode;
    case 4: return g.mode==Mode::Full;
    case 5: return g.mode==Mode::Region;
    case C_RES: return g.resMode!=0;
    }
    return false;
}
static const wchar_t* CtrlLabel(int id){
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
static RECT CtrlRect(int id){
    if(id>=0&&id<6) return btn[id];
    switch(id){
    case C_SND: return rSnd; case C_MIN: return rMin; case C_CLOSE: return rClose;
    case C_RES: return rRes; case C_FPS: return rFps;
    }
    RECT z{0,0,0,0}; return z;
}
static int Hit(int x,int y){
    POINT p{x,y};
    for(int i=0;i<6;++i) if(PtInRect(&btn[i],p)) return i;
    const int ids[]={C_SND,C_MIN,C_CLOSE,C_RES,C_FPS};
    for(int k=0;k<5;++k){
        int id=ids[k];
        if(CtrlVisible(id) && PtInRect(&CtrlRect(id),p)) return id;
    }
    return C_DRAG;
}
static void RoundPath(GraphicsPath& p,REAL x,REAL y,REAL w,REAL h,REAL r){
    REAL d=r*2.0f;
    if(d>w) d=w; if(d>h) d=h;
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
    int cw=g.rc.right-g.rc.left, ch=g.rc.bottom-g.rc.top, tw,th;
    OutSize(cw&~1,ch&~1,tw,th);
    wchar_t sz[96];
    if(tw==(cw&~1) && th==(ch&~1)) swprintf_s(sz,L"%dx%d",tw,th);
    else swprintf_s(sz,L"%dx%d → %dx%d",cw&~1,ch&~1,tw,th);
    statusA = st + L"  ·  " + (g.mode==Mode::Full?L"FULL":L"REGION") + L"  ·  " + sz +
              L"  ·  " + (g.drawMode?L"DRAW ON":L"DRAW OFF");
    if(!g.hkFail.empty())       statusB=L"Hotkey conflict: "+g.hkFail;
    else if(g.recording.load()) statusB=L"Saving  "+BaseName(g.usedWmv.load()?g.outWmv:g.outMp4);
    else                        statusB=L"Ctrl+Shift+R / P / D / S  ·  Esc clears + Draw off  ·  drag to move";
}
static void Ripple(Graphics& gfx,int id){
    if(!rip.on || rip.id!=id) return;
    DWORD e=GetTickCount()-rip.t0;
    if(e>320) return;
    REAL t=(REAL)e/320.0f;
    REAL r=6.0f+t*54.0f;
    int a=(int)(120.0f*(1.0f-t));
    if(a<=0) return;
    RECT cr=CtrlRect(id);
    GraphicsPath cp;
    RoundPath(cp,(REAL)cr.left,(REAL)cr.top,(REAL)(cr.right-cr.left),(REAL)(cr.bottom-cr.top),
              id<6?10.0f:9.0f);
    gfx.SetClip(&cp);
    SolidBrush rp(Color(Clamp255(a),255,255,255));
    gfx.FillEllipse(&rp,rip.x-r,rip.y-r,r*2.0f,r*2.0f);
    gfx.ResetClip();
}
static void RenderMain(){
    if(!hMain || IsIconic(hMain) || !IsWindowVisible(hMain)) return;
    UiEnsure(); if(!uiDib||!uiBits) return;
    BuildStatus();
    memset(uiBits,0,(size_t)UI_W*UI_H*4);
    {
        Bitmap bmp(UI_W,UI_H,UI_W*4,PixelFormat32bppPARGB,(BYTE*)uiBits);
        Graphics gfx(&bmp);
        gfx.SetSmoothingMode(SmoothingModeAntiAlias);
        gfx.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);

        FontFamily famSegoe(L"Segoe UI");
        const FontFamily* fam=(famSegoe.GetLastStatus()==Ok)?&famSegoe:FontFamily::GenericSansSerif();
        Font fTitle(fam,11.5f,FontStyleBold);
        Font fBtn  (fam,11.0f,FontStyleBold);
        Font fChip (fam, 9.0f,FontStyleBold);
        Font fS1   (fam, 9.5f,FontStyleBold);
        Font fS2   (fam, 9.0f,FontStyleRegular);
        Font fTime (fam,10.0f,FontStyleBold);

        StringFormat ctr; ctr.SetAlignment(StringAlignmentCenter); ctr.SetLineAlignment(StringAlignmentCenter);
        StringFormat lft; lft.SetLineAlignment(StringAlignmentCenter);
        lft.SetTrimming(StringTrimmingEllipsisCharacter);
        lft.SetFormatFlags(StringFormatFlagsNoWrap);

        GraphicsPath panel;
        RoundPath(panel,0.5f,0.5f,(REAL)UI_W-1.0f,(REAL)UI_H-1.0f,18.0f);
        { LinearGradientBrush glass(Rect(0,0,UI_W,UI_H),
              Color(210,10,10,14),Color(188,26,10,16),LinearGradientModeVertical);
          gfx.FillPath(&glass,&panel); }
        gfx.SetClip(&panel);
        { SolidBrush a(Color(54,225,29,42));   gfx.FillEllipse(&a,-100.0f,-80.0f,320.0f,190.0f); }
        { SolidBrush b(Color(34,255,70,80));   gfx.FillEllipse(&b,(REAL)UI_W-170.0f,(REAL)UI_H-100.0f,280.0f,180.0f); }
        { SolidBrush c(Color(26,255,255,255)); gfx.FillRectangle(&c,0.0f,0.0f,(REAL)UI_W,1.0f); }
        { SolidBrush d(Color(150,225,29,42));  gfx.FillRectangle(&d,14.0f,34.0f,52.0f,2.0f); }
        gfx.ResetClip();
        { Pen bd(Color(66,255,255,255),1.0f); gfx.DrawPath(&bd,&panel); }

        { SolidBrush wh(Color(255,255,255,255));
          gfx.DrawString(L"VS RECORDER",-1,&fTitle,PointF(14.0f,9.0f),&wh); }

        if(g.recording.load()){
            DWORD t=GetTickCount()%1200;
            int a = t<600 ? 150+(int)(105*t/600) : 255-(int)(105*(t-600)/600);
            SolidBrush dot(Color(Clamp255(a),225,29,42));
            gfx.FillEllipse(&dot,116.0f,14.0f,9.0f,9.0f);
            unsigned sec=g.frames.load()/(unsigned)(g.fps>0?g.fps:20);
            wchar_t tb[32]; swprintf_s(tb,L"%02u:%02u",sec/60,sec%60);
            SolidBrush tm(Color(255,255,255,255));
            gfx.DrawString(tb,-1,&fTime,PointF(131.0f,10.0f),&tm);
        } else {
            const int chips[]={C_RES,C_FPS};
            for(int k=0;k<2;++k){
                int id=chips[k];
                RECT cr=CtrlRect(id);
                REAL x=(REAL)cr.left,y=(REAL)cr.top,w=(REAL)(cr.right-cr.left),h=(REAL)(cr.bottom-cr.top);
                bool en=CtrlEnabled(id), ac=CtrlActive(id), hv=(hoverId==id&&en), pr=(pressId==id&&en);
                GraphicsPath cp; RoundPath(cp,x,y,w,h,9.0f);
                SolidBrush f(Color(en?(pr?60:(hv?46:26)):14,255,255,255));
                gfx.FillPath(&f,&cp);
                Pen bd(Color(ac?200:(en?(hv?96:44):20),ac?255:255,ac?90:255,ac?100:255),1.0f);
                gfx.DrawPath(&bd,&cp);
                Ripple(gfx,id);
                wchar_t lb[32];
                if(id==C_RES) wcscpy_s(lb,ResLabel());
                else swprintf_s(lb,L"%d FPS",g.fps);
                SolidBrush tx(Color(en?255:96,255,255,255));
                RectF tr(x,y+(pr?1.0f:0.0f),w,h);
                gfx.DrawString(lb,-1,&fChip,tr,&ctr,&tx);
            }
        }

        /* sound toggle */
        {
            REAL x=(REAL)rSnd.left,y=(REAL)rSnd.top;
            bool hv=(hoverId==C_SND), pr=(pressId==C_SND);
            GraphicsPath cp; RoundPath(cp,x,y,18.0f,18.0f,9.0f);
            SolidBrush f(Color(pr?60:(hv?46:22),255,255,255)); gfx.FillPath(&f,&cp);
            Ripple(gfx,C_SND);
            SolidBrush ic(Color(g.sound?240:130,255,255,255));
            POINT tri[3]={{(LONG)(x+5),(LONG)(y+7)},{(LONG)(x+8),(LONG)(y+7)},{(LONG)(x+11),(LONG)(y+4)}};
            
            gfx.FillRectangle(&ic,x+4.0f,y+7.0f,3.0f,4.0f);
            Pen wv(Color(g.sound?230:90,255,255,255),1.3f);
            if(g.sound){
                gfx.DrawArc(&wv,x+10.0f,y+5.0f,5.0f,8.0f,-60,120);
                gfx.DrawArc(&wv,x+12.0f,y+3.0f,6.0f,12.0f,-60,120);
            } else {
                Pen x2(Color(230,225,29,42),1.5f);
                gfx.DrawLine(&x2,x+12.0f,y+6.0f,x+16.0f,y+12.0f);
                gfx.DrawLine(&x2,x+16.0f,y+6.0f,x+12.0f,y+12.0f);
            }
        }
        /* minimise to tray */
        {
            REAL x=(REAL)rMin.left,y=(REAL)rMin.top;
            if(hoverId==C_MIN){ SolidBrush h(Color(46,255,255,255));
                GraphicsPath cp; RoundPath(cp,x,y,18.0f,18.0f,9.0f); gfx.FillPath(&h,&cp); }
            Ripple(gfx,C_MIN);
            Pen p(Color(225,255,255,255),1.6f);
            gfx.DrawLine(&p,x+5.0f,y+12.0f,x+13.0f,y+12.0f);
        }
        /* close */
        {
            REAL x=(REAL)rClose.left,y=(REAL)rClose.top;
            if(hoverId==C_CLOSE){ SolidBrush h(Color(235,225,29,42));
                GraphicsPath cp; RoundPath(cp,x,y,18.0f,18.0f,9.0f); gfx.FillPath(&h,&cp); }
            Ripple(gfx,C_CLOSE);
            Pen p(Color(238,255,255,255),1.6f);
            gfx.DrawLine(&p,x+5.5f,y+5.5f,x+12.5f,y+12.5f);
            gfx.DrawLine(&p,x+12.5f,y+5.5f,x+5.5f,y+12.5f);
        }

        for(int i=0;i<6;++i){
            REAL x=(REAL)btn[i].left, y=(REAL)btn[i].top;
            REAL w=(REAL)(btn[i].right-btn[i].left), h=(REAL)(btn[i].bottom-btn[i].top);
            bool en=CtrlEnabled(i), ac=CtrlActive(i);
            bool hv=(hoverId==i&&en), pr=(pressId==i&&en);
            GraphicsPath bp; RoundPath(bp,x,y,w,h,10.0f);
            Rect ir(btn[i].left,btn[i].top,(INT)w,(INT)h);
            if(i==0 && en){
                LinearGradientBrush lg(ir,
                    Color(255,Clamp255(pr?200:255),Clamp255(pr?30:59),Clamp255(pr?40:71)),
                    Color(255,Clamp255(pr?150:190),Clamp255(pr?10:14),Clamp255(pr?20:28)),
                    LinearGradientModeVertical);
                gfx.FillPath(&lg,&bp);
                if(hv){ SolidBrush gl(Color(40,255,255,255)); gfx.FillPath(&gl,&bp); }
                Pen bd(Color(120,255,255,255),1.0f); gfx.DrawPath(&bd,&bp);
            } else if(ac && en){
                SolidBrush f(Color(Clamp255(pr?235:210),190,16,30)); gfx.FillPath(&f,&bp);
                if(hv){ SolidBrush gl(Color(34,255,255,255)); gfx.FillPath(&gl,&bp); }
                Pen bd(Color(200,255,90,100),1.0f); gfx.DrawPath(&bd,&bp);
            } else {
                SolidBrush f(Color(Clamp255(en?(pr?58:(hv?46:28)):14),255,255,255)); gfx.FillPath(&f,&bp);
                Pen bd(Color(Clamp255(en?(hv?96:44):20),255,255,255),1.0f); gfx.DrawPath(&bd,&bp);
            }
            if(i==0 && !en){ SolidBrush veil(Color(120,10,10,14)); gfx.FillPath(&veil,&bp); }
            Ripple(gfx,i);
            SolidBrush tx(Color(en?255:96,255,255,255));
            RectF tr(x,y+(pr?1.0f:0.0f),w,h);
            gfx.DrawString(CtrlLabel(i),-1,&fBtn,tr,&ctr,&tx);
            if(ac && i>=4){ SolidBrush d(Color(255,225,29,42));
                gfx.FillEllipse(&d,x+w/2.0f-2.0f,y+h-6.0f,4.0f,4.0f); }
        }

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
static void UpdateStatus(){ RenderMain(); TrayTip(); }

static void StartRipple(int id,int x,int y){
    rip.on=true; rip.id=id; rip.x=(REAL)x; rip.y=(REAL)y; rip.t0=GetTickCount();
    SetTimer(hMain,2,16,NULL);
}
static void Activate(int id){
    if(!CtrlEnabled(id)){ LOG(L"control disabled -> ignored"); Play(wavErr); return; }
    switch(id){
    case 0: LOG(L"click Record"); StartRec(); break;
    case 1: LOG(L"click Pause");  TogglePause(); break;
    case 2: LOG(L"click Draw");   ToggleDraw(); break;
    case 3: LOG(L"click Stop");   StopRec(true); break;
    case 4: LOG(L"click Full");   SetFull(); break;
    case 5: LOG(L"click Region"); StartSelect(); break;
    case C_SND:
        g.sound=!g.sound; PutSet(L"sound",g.sound?1:0);
        LOG(g.sound?L"sound ON":L"sound OFF");
        if(g.sound) Play(wavTick);
        UpdateStatus(); break;
    case C_RES:
        g.resMode=(g.resMode+1)%3; PutSet(L"res",g.resMode);
        LOG(std::wstring(L"output ")+ResLabel()); Play(wavClick); UpdateStatus(); break;
    case C_FPS:
        g.fps=(g.fps==20)?30:20; PutSet(L"fps",g.fps);
        LOG(L"fps changed"); Play(wavClick); UpdateStatus(); break;
    case C_MIN: Play(wavClick); HidePanel(); break;
    case C_CLOSE: Play(wavClick); DestroyWindow(hMain); break;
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
    case WM_EXITSIZEMOVE: SavePos(); RenderMain(); return 0;
    case WM_TIMER:
        if(wp==1){ TrayTip(); RenderMain(); }
        else if(wp==2){
            if(GetTickCount()-rip.t0>320){ rip.on=false; KillTimer(h,2); }
            RenderMain();
        }
        return 0;
    case WM_SETCURSOR:
        if(LOWORD(lp)==HTCLIENT){
            POINT pt; GetCursorPos(&pt); ScreenToClient(h,&pt);
            int c=Hit(pt.x,pt.y);
            SetCursor(LoadCursorW(NULL,(c>=0&&CtrlEnabled(c))?IDC_HAND:IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE: {
        int x=(short)LOWORD(lp), y=(short)HIWORD(lp);
        int c=Hit(x,y);
        if(c!=hoverId){ hoverId=c; RenderMain(); }
        TRACKMOUSEEVENT tme; tme.cbSize=sizeof(tme); tme.dwFlags=TME_LEAVE;
        tme.hwndTrack=h; tme.dwHoverTime=0; TrackMouseEvent(&tme);
        return 0; }
    case WM_MOUSELEAVE:
        if(hoverId!=C_NONE){ hoverId=C_NONE; RenderMain(); }
        return 0;
    case WM_LBUTTONDOWN: {
        int x=(short)LOWORD(lp), y=(short)HIWORD(lp);
        int c=Hit(x,y);
        if(c>=0){
            pressId=c; StartRipple(c,x,y);
            if(CtrlEnabled(c)) Play(wavClick);
            RenderMain(); SetCapture(h);
        } else { ReleaseCapture(); SendMessageW(h,WM_NCLBUTTONDOWN,HTCAPTION,lp); }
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
    case WM_TRAY: {
        WORD ev=LOWORD(lp);
        if(ev==WM_LBUTTONUP || ev==NIN_SELECT || ev==WM_LBUTTONDBLCLK) ShowPanel();
        else if(ev==WM_RBUTTONUP || ev==WM_CONTEXTMENU) TrayMenu();
        return 0; }
    case WM_REC_OK:
        LOG(L"recording started"); SetTimer(h,1,400,NULL); SyncTray(); UpdateStatus(); return 0;
    case WM_REC_BAD:
        g.recording.store(false); KillTimer(h,1);
        if(g.th.joinable()) g.th.join();
        Play(wavErr); ShowPanel(); SyncTray();
        MessageBoxW(h,(L"Encoder failed to start.\nHRESULT: "+HrName((HRESULT)g.hr.load())+
            L"\n\nSee VSRecorder-log.txt.").c_str(),L"VS Recorder",MB_OK|MB_ICONERROR);
        UpdateStatus(); return 0;
    case WM_REC_END:
        if(g.th.joinable()) g.th.join();
        g.recording.store(false); KillTimer(h,1); SyncTray(); UpdateStatus(); return 0;
    case WM_QUERYENDSESSION:
        StopRec(false); return TRUE;
    case WM_DESTROY:
        UnregisterHotKey(h,HK_REC); UnregisterHotKey(h,HK_PAU);
        UnregisterHotKey(h,HK_DRW); UnregisterHotKey(h,HK_STP);
        UnregisterHotKey(h,HK_ESC);
        KillTimer(h,1); KillTimer(h,2);
        StopRec(false);
        SavePos();
        TrayRemove();
        if(ovlDib){ DeleteObject(ovlDib); ovlDib=NULL; }
        if(uiDib){ DeleteObject(uiDib);  uiDib=NULL; }
        PlaySoundW(NULL,NULL,0);
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h,m,wp,lp);
}

int WINAPI WinMain(HINSTANCE hi,HINSTANCE,LPSTR,int show){
    hInst=hi;
    logPath=Dir()+L"\\VSRecorder-log.txt";
    LOG(L"==== VS Recorder start (tray + hd + sound) ====");

    oneInstance=CreateMutexW(NULL,TRUE,L"VSRecorder.SingleInstance");
    if(oneInstance && GetLastError()==ERROR_ALREADY_EXISTS){
        MessageBoxW(NULL,L"VS Recorder is already running.\nCheck the system tray.",
                    L"VS Recorder",MB_OK|MB_ICONINFORMATION);
        return 0;
    }
    SetProcessDPIAware();
    SettingsInit(); LoadSettings(); SoundInit();
    CoInitializeEx(NULL,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
    HRESULT hm=MFStartup(MF_VERSION,MFSTARTUP_FULL);
    mfReady=SUCCEEDED(hm); LOGH(L"MFStartup",hm);
    { wchar_t b[160]; swprintf_s(b,L"screen %dx%d  save=%s",
        GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN),SaveDir().c_str()); LOG(b); }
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
    wc.hIcon=LoadIconW(hi,MAKEINTRESOURCE(1)); wc.lpszClassName=L"VSMainProd";
    RegisterClassW(&wc);

    int sw=GetSystemMetrics(SM_CXSCREEN), sh=GetSystemMetrics(SM_CYSCREEN);
    int px=GetSet(L"x",(sw-UI_W)/2), py=GetSet(L"y",sh-UI_H-28);
    if(px<0||px>sw-UI_W) px=(sw-UI_W)/2;
    if(py<0||py>sh-UI_H) py=sh-UI_H-28;

    hMain=CreateWindowExW(WS_EX_LAYERED|WS_EX_APPWINDOW,
        L"VSMainProd",L"VS Recorder",WS_POPUP,px,py,UI_W,UI_H,NULL,NULL,hi,NULL);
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
    TrayRemove();
    GdiplusShutdown(gt);
    if(mfReady) MFShutdown();
    CoUninitialize();
    if(oneInstance){ ReleaseMutex(oneInstance); CloseHandle(oneInstance); }
    LOG(L"==== exit ====");
    return (int)msg.wParam;
}
