#define UNICODE
#define _UNICODE
#include <windows.h>
#include <shellapi.h>
#include <mmdeviceapi.h>
#include <devicetopology.h>
#include <ks.h>
#include <ksproxy.h>
#include <strsafe.h>
#include <stdio.h>

constexpr GUID controlId = {STATIC_IID_IKsControl};
constexpr GUID btAudio = {0x7fa06c40,0xb8f6,0x4c7e,{0x85,0x56,0xe8,0xc3,0x3a,0x12,0xe5,0x4d}};
constexpr PROPERTYKEY friendly = {{0xa45c254e,0xdf1c,0x4efd,{0x80,0x20,0x67,0xd1,0x46,0xa8,0x50,0xe0}},14};
constexpr PROPERTYKEY enumerator = {friendly.fmtid,24};
constexpr PROPERTYKEY association = {{0xb3f8fa53,0x0004,0x438e,{0x90,0x03,0x51,0xa4,0x6e,0x13,0x9b,0xfc}},2};
constexpr wchar_t key[]=L"Software\\EarDot";
constexpr UINT tray=WM_APP+1, changed=WM_APP+2, done=WM_APP+3;

template<class T> struct Ptr {
    T* p=nullptr;
    ~Ptr(){ if(p) p->Release(); }
    T* operator->() const {return p;}
    void** out(){return reinterpret_cast<void**>(&p);}
};
HRESULT audio(Ptr<IMMDeviceEnumerator>& e){
    return CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,
                            __uuidof(IMMDeviceEnumerator),e.out());
}
struct Device { wchar_t id[512], name[128]; bool active; };
static Device target;
static HWND window;
static HICON icons[3];
static NOTIFYICONDATAW note;
static UINT recreated;
static bool busy, menuOpen;
static unsigned generation;
static Ptr<IMMDeviceEnumerator> devices;

template<size_t N>
void property(IPropertyStore* store,const PROPERTYKEY& k,wchar_t (&out)[N]){
    PROPVARIANT v{};
    if(SUCCEEDED(store->GetValue(k,&v)) && v.vt==VT_LPWSTR && v.pwszVal)
        StringCchCopyW(out,N,v.pwszVal);
    PropVariantClear(&v);
}
int list(Device* rows,int capacity){
    Ptr<IMMDeviceCollection> collection;
    UINT n=0;
    if(FAILED(devices->EnumAudioEndpoints(eRender,DEVICE_STATE_ACTIVE|DEVICE_STATE_UNPLUGGED,
               &collection.p)) || FAILED(collection->GetCount(&n))) return 0;
    int count=0;
    for(UINT i=0;i<n && count<capacity;++i){
        Ptr<IMMDevice> d;
        Ptr<IPropertyStore> s;
        DWORD state=0;
        if(FAILED(collection->Item(i,&d.p)) || FAILED(d->GetState(&state)) ||
           FAILED(d->OpenPropertyStore(STGM_READ,&s.p))) continue;
        wchar_t bus[64]{}, path[512]{};
        property(s.p,enumerator,bus);
        property(s.p,association,path);
        if(_wcsicmp(bus,L"BTHENUM") && _wcsicmp(bus,L"BTHLEDEVICE") &&
           !wcsstr(path,L"BTHENUM") && !wcsstr(path,L"BTHLE")) continue;
        Device row{};
        LPWSTR id=nullptr;
        if(FAILED(d->GetId(&id))) continue;
        HRESULT hr=StringCchCopyW(row.id,512,id);
        CoTaskMemFree(id);
        if(FAILED(hr)) continue;
        property(s.p,friendly,row.name);
        if(!row.name[0]) StringCchCopyW(row.name,128,L"蓝牙音频设备");
        row.active=(state==DEVICE_STATE_ACTIVE);
        rows[count++]=row;
    }
    return count;
}

// The endpoint connects to a KS filter. Send the one-shot request to that filter.
HRESULT request(IMMDeviceEnumerator* e,LPCWSTR id,bool probe){
    Ptr<IMMDevice> endpoint,filter;
    Ptr<IDeviceTopology> topology;
    Ptr<IConnector> connector;
    Ptr<IKsControl> control;
    LPWSTR filterId=nullptr;
    HRESULT hr=e->GetDevice(id,&endpoint.p);
    if(FAILED(hr)) return hr;
    DWORD state=0;
    if(!probe && SUCCEEDED(endpoint->GetState(&state)) && state==DEVICE_STATE_ACTIVE) return S_FALSE;
    hr=endpoint->Activate(__uuidof(IDeviceTopology),CLSCTX_ALL,nullptr,topology.out());
    if(SUCCEEDED(hr)) hr=topology->GetConnector(0,&connector.p);
    if(SUCCEEDED(hr)) hr=connector->GetDeviceIdConnectedTo(&filterId);
    if(SUCCEEDED(hr)) hr=e->GetDevice(filterId,&filter.p);
    CoTaskMemFree(filterId);
    if(SUCCEEDED(hr)) hr=filter->Activate(controlId,CLSCTX_ALL,nullptr,control.out());
    if(FAILED(hr)) return hr;
    KSPROPERTY prop{};
    prop.Set=btAudio;
    prop.Id=0; // KSPROPERTY_ONESHOT_RECONNECT
    prop.Flags=KSPROPERTY_TYPE_BASICSUPPORT;
    ULONG bytes=0,access=0;
    hr=control->KsProperty(&prop,sizeof(prop),&access,sizeof(access),&bytes);
    if(probe){ printf("KS access=%lu ",access); return hr; }
    // Some Windows Bluetooth drivers expose this action as a GET property.
    prop.Flags=(access & KSPROPERTY_TYPE_GET)?KSPROPERTY_TYPE_GET:KSPROPERTY_TYPE_SET;
    hr=control->KsProperty(&prop,sizeof(prop),nullptr,0,&bytes);
    if(FAILED(hr) && prop.Flags==KSPROPERTY_TYPE_GET){
        ULONG value=0;
        hr=control->KsProperty(&prop,sizeof(prop),&value,sizeof(value),&bytes);
    }
    if(FAILED(hr) && !access){
        prop.Flags=KSPROPERTY_TYPE_GET;
        hr=control->KsProperty(&prop,sizeof(prop),nullptr,0,&bytes);
    }
    return hr;
}

struct Events : IMMNotificationClient {
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID i,void** p) override {
        if(!p) return E_POINTER;
        *p=nullptr;
        if(i!=__uuidof(IUnknown) && i!=__uuidof(IMMNotificationClient)) return E_NOINTERFACE;
        *p=this; AddRef(); return S_OK;
    }
    // Static lifetime, kept alive through callback unregistration.
    ULONG STDMETHODCALLTYPE AddRef() override {return 2;}
    ULONG STDMETHODCALLTYPE Release() override {return 1;}
    HRESULT notify(){PostMessageW(window,changed,0,0);return S_OK;}
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR,DWORD) override {return notify();}
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override {return notify();}
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override {return notify();}
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow,ERole,LPCWSTR) override {return S_OK;}
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR,const PROPERTYKEY) override {return S_OK;}
} events;

void tip(LPCWSTR body){
    note.uFlags=NIF_INFO;
    StringCchCopyW(note.szInfoTitle,64,L"EarDot");
    StringCchCopyW(note.szInfo,256,body);
    note.dwInfoFlags=NIIF_INFO|NIIF_NOSOUND;
    Shell_NotifyIconW(NIM_MODIFY,&note);
}
#include <endpointvolume.h>
#include <roapi.h>
#include <winstring.h>
#include <asyncinfo.h>

constexpr wchar_t runKey[]=L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t approvalKey[]=L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
enum Action : DWORD {Nothing,Pause,Mute};
static DWORD action;
static bool ready;
static int retries;
static LONG epoch;
constexpr UINT pauseFailed=WM_APP+5;

bool registered(){
    wchar_t cmd[1024]{};
    DWORD size=sizeof(cmd);
    return RegGetValueW(HKEY_CURRENT_USER,runKey,L"EarDot",RRF_RT_REG_SZ,
                         nullptr,cmd,&size)==ERROR_SUCCESS && cmd[0];
}
bool startupDisabled(){
    BYTE data[64]{};
    DWORD size=sizeof(data);
    return RegGetValueW(HKEY_CURRENT_USER,approvalKey,L"EarDot",RRF_RT_REG_BINARY,
                         nullptr,data,&size)==ERROR_SUCCESS && (data[0]==3 || data[0]==7);
}
bool startupCommand(wchar_t (&cmd)[264]){
    wchar_t path[MAX_PATH]{};
    DWORD len=GetModuleFileNameW(nullptr,path,MAX_PATH);
    return len && len<MAX_PATH && SUCCEEDED(StringCchPrintfW(cmd,264,L"\"%s\"",path))
           && wcslen(cmd)<260;
}
void toggleStartup(){
    LONG result;
    if(registered()){
        result=RegDeleteKeyValueW(HKEY_CURRENT_USER,runKey,L"EarDot");
    } else {
        wchar_t cmd[264]{};
        if(!startupCommand(cmd)){tip(L"程序路径太长，请移至较短的路径再试。");return;}
        result=RegSetKeyValueW(HKEY_CURRENT_USER,runKey,L"EarDot",REG_SZ,cmd,
                               (DWORD)((wcslen(cmd)+1)*sizeof(wchar_t)));
        if(!result && startupDisabled()) tip(L"请在任务管理器的“启动应用”中启用 EarDot。");
    }
    if(result) tip(L"无法更新当前用户的启动项。");
}

// Minimal Windows.Media.Control ABI for SDKs without the generated WinRT headers.
template<class T> struct Operation : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE put_Completed(IUnknown*)=0;
    virtual HRESULT STDMETHODCALLTYPE get_Completed(IUnknown**)=0;
    virtual HRESULT STDMETHODCALLTYPE GetResults(T*)=0;
};
struct Session : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_SourceAppUserModelId(HSTRING*)=0;
    virtual HRESULT STDMETHODCALLTYPE TryGetMediaPropertiesAsync(IInspectable**)=0;
    virtual HRESULT STDMETHODCALLTYPE GetTimelineProperties(IInspectable**)=0;
    virtual HRESULT STDMETHODCALLTYPE GetPlaybackInfo(IInspectable**)=0;
    virtual HRESULT STDMETHODCALLTYPE TryPlayAsync(Operation<boolean>**)=0;
    virtual HRESULT STDMETHODCALLTYPE TryPauseAsync(Operation<boolean>**)=0;
};
struct Manager : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetCurrentSession(Session**)=0;
};
struct Factory : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE RequestAsync(Operation<Manager*>**)=0;
};
template<class T> bool finish(Operation<T>* op,T* out){
    Ptr<IAsyncInfo> info;
    if(!op || FAILED(op->QueryInterface(__uuidof(IAsyncInfo),info.out()))) return false;
    for(int i=0;i<150;i++){
        AsyncStatus state=Started;
        if(FAILED(info->get_Status(&state))) return false;
        if(state==Completed) return SUCCEEDED(op->GetResults(out));
        if(state!=Started) return false;
        Sleep(20);
    }
    info->Cancel();
    return false;
}
bool pauseCurrent(bool probe,ULONG token){
    constexpr GUID iid={0x2050c4ee,0x11a0,0x57de,{0xae,0xd7,0xc9,0x7c,0x70,0x33,0x82,0x45}};
    constexpr wchar_t name[]=L"Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager";
    HSTRING str=nullptr;
    if(FAILED(WindowsCreateString(name,ARRAYSIZE(name)-1,&str))) return false;
    Ptr<Factory> factory;
    HRESULT hr=RoGetActivationFactory(str,iid,factory.out());
    WindowsDeleteString(str);
    Ptr<Operation<Manager*>> request;
    Ptr<Manager> manager;
    Ptr<Session> session;
    if(FAILED(hr) || FAILED(factory->RequestAsync(&request.p)) ||
       !finish(request.p,&manager.p) || !manager.p ||
       FAILED(manager->GetCurrentSession(&session.p))) return false;
    if(probe){printf("current session=%d ",session.p!=nullptr);return true;}
    if(!session.p || token!=(ULONG)InterlockedCompareExchange(&epoch,0,0)) return true;
    Ptr<Operation<boolean>> pause;
    boolean accepted=false;
    return SUCCEEDED(session->TryPauseAsync(&pause.p)) && finish(pause.p,&accepted) && accepted;
}
DWORD WINAPI pauseWorker(void* param){
    ULONG token=(ULONG)(ULONG_PTR)param;
    HRESULT hr=RoInitialize(RO_INIT_MULTITHREADED);
    bool ok=SUCCEEDED(hr) && pauseCurrent(false,token);
    if(SUCCEEDED(hr)) RoUninitialize();
    if(!ok) PostMessageW(window,pauseFailed,token,0);
    return 0;
}
bool muteOutput(bool probe){
    Ptr<IMMDevice> out;
    Ptr<IAudioEndpointVolume> vol;
    if(FAILED(devices->GetDefaultAudioEndpoint(eRender,eMultimedia,&out.p))) return false;
    LPWSTR id=nullptr;
    if(FAILED(out->GetId(&id))) return false;
    bool same=!_wcsicmp(id,target.id);
    CoTaskMemFree(id);
    if(!probe && same) return false;
    if(FAILED(out->Activate(__uuidof(IAudioEndpointVolume),CLSCTX_ALL,nullptr,vol.out()))) return false;
    BOOL muted=FALSE;
    return probe ? SUCCEEDED(vol->GetMute(&muted)) : SUCCEEDED(vol->SetMute(TRUE,nullptr));
}
void cancelAction(){
    InterlockedIncrement(&epoch);
    KillTimer(window,5);
    retries=0;
}
void tryMute(){
    if(muteOutput(false)){retries=0;return;}
    if(++retries<12) SetTimer(window,5,120,nullptr);
    else {retries=0;tip(L"无法将默认播放设备静音。");}
}
void disconnected(){
    if(action==Mute) tryMute();
    if(action==Pause){
        HANDLE t=CreateThread(nullptr,0,pauseWorker,(void*)(ULONG_PTR)epoch,0,nullptr);
        if(t) CloseHandle(t);
        else tip(L"无法启动暂停操作。");
    }
}

void refresh(bool add=false){
    Ptr<IMMDevice> d;
    DWORD state=0;
    if(target.id[0] && SUCCEEDED(devices->GetDevice(target.id,&d.p))) d->GetState(&state);
    bool previous=target.active;
    target.active=state==DEVICE_STATE_ACTIVE;
    if(ready && previous!=target.active){
        cancelAction();
        if(!target.active) disconnected();
    }
    ready=true;
    if(target.active && busy){busy=false; KillTimer(window,1);}
    note.uFlags=NIF_ICON|NIF_MESSAGE|NIF_TIP;
    note.hIcon=icons[target.active?1:busy?2:0];
    StringCchPrintfW(note.szTip,128,L"EarDot · %s\n%.88s",
        target.active?L"已连接":busy?L"正在连接":target.id[0]?L"未连接":L"选择耳机",
        target.id[0]?target.name:L"右键设置常用耳机");
    if(!Shell_NotifyIconW(add?NIM_ADD:NIM_MODIFY,&note) && add) SetTimer(window,3,3000,nullptr);
}
struct Job {Device device; unsigned token;};
DWORD WINAPI worker(void* arg){
    Job job=*static_cast<Job*>(arg);
    HeapFree(GetProcessHeap(),0,arg);
    HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    if(SUCCEEDED(hr)){
        Ptr<IMMDeviceEnumerator> e;
        hr=audio(e);
        if(SUCCEEDED(hr)) hr=request(e.p,job.device.id,false);
    } else {PostMessageW(window,done,job.token,hr);return 0;}
    CoUninitialize();
    PostMessageW(window,done,job.token,hr);
    return 0;
}
void connectNow(){
    refresh();
    if(target.active || busy || !target.id[0]) return;
    Job* job=(Job*)HeapAlloc(GetProcessHeap(),0,sizeof(Job));
    if(job) *job={target,++generation};
    HANDLE thread=job?CreateThread(nullptr,0,worker,job,0,nullptr):nullptr;
    if(!thread){
        if(job) HeapFree(GetProcessHeap(),0,job);
        tip(L"无法启动连接，请重试。");return;
    }
    CloseHandle(thread);
    busy=true;
    SetTimer(window,1,18000,nullptr);
    refresh();
}
void menu(){
    if(menuOpen) return;
    menuOpen=true;
    Device rows[64]{};
    int n=list(rows,64);
    HMENU m=CreatePopupMenu();
    AppendMenuW(m,MF_GRAYED,0,n?L"选择常用耳机":L"未找到耳机，请先在系统中配对");
    for(int i=0;i<n;++i){
        wchar_t label[300]{};
        int j=0;
        for(auto c:rows[i].name){
            if(!c) break;
            if(c=='&') label[j++]=c;
            label[j++]=c;
        }
        if(rows[i].active) StringCchCatW(label,300,L"    已连接");
        AppendMenuW(m,MF_STRING|(!_wcsicmp(rows[i].id,target.id)?MF_CHECKED:0),100+i,label);
    }
    AppendMenuW(m,MF_SEPARATOR,0,nullptr);
    HMENU actions=CreatePopupMenu();
    AppendMenuW(actions,MF_STRING,10,L"不处理");
    AppendMenuW(actions,MF_STRING,11,L"暂停当前媒体");
    AppendMenuW(actions,MF_STRING,12,L"静音默认输出");
    CheckMenuRadioItem(actions,10,12,10+action,MF_BYCOMMAND);
    AppendMenuW(m,MF_POPUP,(UINT_PTR)actions,L"耳机断开后");
    bool enabled=registered();
    AppendMenuW(m,MF_STRING|(enabled?MF_CHECKED:0),3,
        enabled && startupDisabled()?L"开机自启动（已被系统禁用）":L"开机自启动");
    AppendMenuW(m,MF_SEPARATOR,0,nullptr);
    AppendMenuW(m,MF_STRING,1,L"打开蓝牙设置");
    AppendMenuW(m,MF_STRING,2,L"退出 EarDot");
    POINT pos; GetCursorPos(&pos);
    SetForegroundWindow(window);
    int cmd=TrackPopupMenu(m,TPM_RETURNCMD|TPM_RIGHTBUTTON|TPM_BOTTOMALIGN,
                           pos.x,pos.y,0,window,nullptr);
    DestroyMenu(m);
    PostMessageW(window,WM_NULL,0,0);
    menuOpen=false;
    if(cmd==2) DestroyWindow(window);
    else if(cmd==1) ShellExecuteW(nullptr,L"open",L"ms-settings:bluetooth",nullptr,nullptr,SW_SHOW);
    else if(cmd==3) toggleStartup();
    else if(cmd>=10 && cmd<=12){
        cancelAction();
        action=cmd-10;
        if(RegSetKeyValueW(HKEY_CURRENT_USER,key,L"Action",REG_DWORD,&action,sizeof(action)))
            tip(L"无法保存断开偏好，本次运行仍可使用。");
    }
    else if(cmd>=100 && cmd<100+n){
        ++generation; busy=false; KillTimer(window,1);
        cancelAction(); ready=false;
        target=rows[cmd-100];
        if(RegSetKeyValueW(HKEY_CURRENT_USER,key,L"Device",REG_SZ,target.id,
            (DWORD)((wcslen(target.id)+1)*sizeof(wchar_t)))!=ERROR_SUCCESS)
            tip(L"无法保存耳机选择，本次运行仍可使用。");
        refresh();
    }
}

LRESULT CALLBACK proc(HWND h,UINT msg,WPARAM w,LPARAM l){
    if(recreated && msg==recreated){refresh(true);return 0;}
    switch(msg){
    case tray:
        if(l==WM_RBUTTONUP || (l==WM_LBUTTONUP && !target.id[0])) menu();
        else if(l==WM_LBUTTONUP) connectNow();
        return 0;
    case pauseFailed:
        if(w==(ULONG)epoch) tip(L"当前播放器未接受 Windows 暂停指令。");
        return 0;
    case changed: refresh();return 0;
    case done:
        if(busy && w==generation){
            refresh();
            if(busy && FAILED((HRESULT)l)) SetTimer(h,1,3500,nullptr);
        }
        return 0;
    case WM_TIMER:
        if(w!=4) KillTimer(h,w);
        if(w==5){
            if(retries && action==Mute){refresh(); if(retries) tryMute();}
            return 0;
        }
        if(w==1 && busy){
            busy=false;refresh();
            if(!target.active) tip(L"未能连接。请确认蓝牙与耳机已开启，或右键打开蓝牙设置。");
        } else refresh(w==3);
        return 0;
    case WM_DESTROY:
        cancelAction();
        Shell_NotifyIconW(NIM_DELETE,&note);
        PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(h,msg,w,l);
}
int run(HINSTANCE instance,bool probe){
    if(FAILED(audio(devices))) return 2;
    Device rows[64]{};
    int n=list(rows,64);
    if(probe){
        wchar_t cmd[264]{};
        printf("startup path=%d volume=%d media=%d\n",startupCommand(cmd),muteOutput(true),pauseCurrent(true,0));
        printf("Bluetooth outputs=%d\n",n);
        for(int i=0;i<n;++i){
            HRESULT hr=request(devices.p,rows[i].id,true);
            printf("active=%d nameChars=%zu probe=0x%08lx\n",rows[i].active,wcslen(rows[i].name),(ULONG)hr);
        }
        return 0;
    }
    HANDLE single=CreateMutexW(nullptr,FALSE,L"Local\\EarDot.Singleton");
    if(!single || GetLastError()==ERROR_ALREADY_EXISTS) return 0;
    DWORD bytes=sizeof(action);
    if(RegGetValueW(HKEY_CURRENT_USER,key,L"Action",RRF_RT_REG_DWORD,nullptr,&action,&bytes) || action>Mute)
        action=Nothing;
    DWORD size=sizeof(target.id);
    if(RegGetValueW(HKEY_CURRENT_USER,key,L"Device",RRF_RT_REG_SZ|0x20000000,
                    nullptr,target.id,&size)==ERROR_SUCCESS){
        StringCchCopyW(target.name,128,L"如已重新配对，请右键重选耳机");
        for(int i=0;i<n;++i) if(!_wcsicmp(rows[i].id,target.id)) target=rows[i];
    }
    WNDCLASSW wc{};
    wc.lpfnWndProc=proc;wc.hInstance=instance;wc.lpszClassName=L"EarDot.Tray";
    if(!RegisterClassW(&wc)) return 3;
    window=CreateWindowW(wc.lpszClassName,L"EarDot",WS_POPUP,0,0,0,0,nullptr,nullptr,instance,nullptr);
    if(!window) return 4;
    recreated=RegisterWindowMessageW(L"TaskbarCreated");
    for(int i=0;i<3;i++){
        icons[i]=(HICON)LoadImageW(instance,MAKEINTRESOURCEW(101+i),IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON),GetSystemMetrics(SM_CYSMICON),0);
        if(!icons[i]) return 5;
    }
    note.cbSize=sizeof(note);note.hWnd=window;note.uID=1;note.uCallbackMessage=tray;
    bool subscribed=SUCCEEDED(devices->RegisterEndpointNotificationCallback(&events));
    if(!subscribed) SetTimer(window,4,10000,nullptr);
    refresh(true);
    if(!target.id[0]) tip(L"右键点击托盘小球选择耳机。以后左键点一下就能连接。");
    MSG msg;
    while(GetMessageW(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);}
    if(subscribed) devices->UnregisterEndpointNotificationCallback(&events);
    for(auto icon:icons) DestroyIcon(icon);
    CloseHandle(single);
    return 0;
}
int WINAPI WinMain(HINSTANCE h,HINSTANCE,LPSTR args,int){
    if(FAILED(RoInitialize(RO_INIT_MULTITHREADED))) return 1;
    int result=run(h,!strcmp(args,"--probe"));
    if(devices.p){devices->Release();devices.p=nullptr;}
    RoUninitialize();
    return result;
}





