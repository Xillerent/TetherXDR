#include "transport/usbmux_client.h"
#include "files/usb_files.h"
#include "core/usb_link_diagnostic.h"
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <shobjidl.h>
#include <wincred.h>
#include <bcrypt.h>
#include <wrl/client.h>
#include <filesystem>
#include <mutex>
#include <thread>
#include <algorithm>
#include <array>
#include <map>
#include <vector>
#include <cmath>
#include <chrono>
#pragma comment(lib,"windowsapp.lib")
#pragma comment(lib,"bcrypt.lib")
#pragma comment(lib,"credui.lib")
#pragma comment(lib,"advapi32.lib")
#pragma comment(lib,"ole32.lib")
#pragma comment(lib,"shell32.lib")
#pragma comment(lib,"ws2_32.lib")

namespace tetherxdr {
namespace {
namespace fs = std::filesystem;
using namespace winrt::Windows::Data::Json;
using namespace std::chrono_literals;
using Bytes = std::vector<uint8_t>;
using Str = std::wstring;
constexpr size_t Chunk = 1048576;
constexpr wchar_t ConfigKey[] = L"Software\\TetherXDR\\USBFiles";
constexpr wchar_t Credential[] = L"TetherXDR.USBFiles.v1";
struct Root { Str id, name; fs::path path; bool write, sync; bool file=false; };
struct Config { bool enabled = false; std::vector<Root> roots; };
struct Issue { const wchar_t* code; };
void require(bool success, const wchar_t* err = L"io") { if (!success) throw Issue{err}; }
Str text(const JsonObject& o, const wchar_t* k) { auto v=o.GetNamedString(k); return Str(v.data(), v.size()); }
void field(const JsonObject& o,const wchar_t* k,const Str& v) {o.Insert(k,JsonValue::CreateStringValue(v));}
void flag(const JsonObject& o,const wchar_t* k,bool v) {o.Insert(k,JsonValue::CreateBooleanValue(v));}
void number(const JsonObject& o,const wchar_t* k,double v) {o.Insert(k,JsonValue::CreateNumberValue(v));}
uint64_t integer(const JsonObject& o,const wchar_t* k) {
    double n=o.GetNamedNumber(k);
    require(n>=0 && n<=9007199254740991.0 && n==std::floor(n),L"invalid");
    return static_cast<uint64_t>(n);
}
Str guid() {
    GUID id{}; require(SUCCEEDED(CoCreateGuid(&id)));
    wchar_t s[40]{}; StringFromGUID2(id,s,40); return s;
}
bool eq(const Str& a,const Str& b) {return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;}
bool valid(const Str& part) {
    if (part.empty() || part.size()>255 || part.back()==L'.' || part.back()==L' ' ||
        part.find_first_of(L"\\/:\"*?<>|")!=Str::npos || part.starts_with(L".txdr-")) return false;
    for(auto c:part) if(c<32) return false;
    auto stem=part.substr(0,part.find(L'.'));
    while(!stem.empty() && stem.back()==L' ') stem.pop_back();
    if(eq(stem,L"CON")||eq(stem,L"AUX")||eq(stem,L"NUL")||eq(stem,L"PRN")||eq(stem,L"CONIN$")||eq(stem,L"CONOUT$")) return false;
    if(stem.size()==4 && (eq(stem.substr(0,3),L"COM")||eq(stem.substr(0,3),L"LPT")) &&
       wcschr(L"0123456789鹿虏鲁",stem[3])) return false;
    return true;
}
struct Handle {
    HANDLE value=INVALID_HANDLE_VALUE;
    ~Handle(){close();}
    Handle()=default;
    Handle(const Handle&)=delete;
    void close(){ if(value!=INVALID_HANDLE_VALUE) { CloseHandle(value); value=INVALID_HANDLE_VALUE; } }
};
void ordinary(const fs::path& p,bool allowMissing=false) {
    DWORD a=GetFileAttributesW(p.c_str());
    if(a==INVALID_FILE_ATTRIBUTES) {
        auto e=GetLastError();
        if(allowMissing && e==ERROR_FILE_NOT_FOUND) return;
        throw Issue{L"missing"};
    }
    require(!(a & (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_SYSTEM)),L"readonly");
}
bool localDirectory(const fs::path& p) {
    auto drive=p.root_name().wstring();
    if(drive.size()!=2 || drive[1]!=L':' || !p.is_absolute()) return false;
    auto type=GetDriveTypeW(p.root_path().c_str());
    if(type!=DRIVE_FIXED && type!=DRIVE_REMOVABLE) return false;
    auto here=p.root_path();
    for(auto& component:p.relative_path()) {
        if(component.empty()) continue;
        here/=component;
        auto a=GetFileAttributesW(here.c_str());
        if(a==INVALID_FILE_ATTRIBUTES || (a&FILE_ATTRIBUTE_REPARSE_POINT) || !(a&FILE_ATTRIBUTE_DIRECTORY)) return false;
    }
    return true;
}
bool accessible(const Root& r) {
    if(!r.file) return localDirectory(r.path);
    if(!localDirectory(r.path.parent_path())) return false;
    const DWORD flags=GetFileAttributesW(r.path.c_str());
    return flags!=INVALID_FILE_ATTRIBUTES &&
        !(flags & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_SYSTEM));
}
struct Target { Root root; fs::path path; bool top; };
Target resolve(const Config& cfg,const Str& path,bool sync,bool creating) {
    require(path.size()<=8192 && path.find(L'\0')==Str::npos,L"invalid");
    const auto slash=path.find(L'/');
    auto name=path.substr(0,slash);
    auto root=std::find_if(cfg.roots.begin(),cfg.roots.end(),[&](auto& r){return r.name==name && (!sync||r.sync);});
    require(root!=cfg.roots.end(),L"missing");
    // The exact file is the entire grant. A slash never authorizes a sibling,
    // a descendant or a replaced directory.
    require(!root->file || slash==Str::npos,L"missing");
    require(accessible(*root),L"missing");
    Target result{*root,root->path,slash==Str::npos};
    auto pos=slash;
    while(pos!=Str::npos){
        const auto end=path.find(L'/',pos+1);
        auto part=path.substr(pos+1,end-pos-1); require(valid(part),L"invalid");
        result.path/=part;
        ordinary(result.path,creating && end==Str::npos);
        pos=end;
    }
    return result;
}
Str version(const WIN32_FILE_ATTRIBUTE_DATA& info) {
    ULARGE_INTEGER stamp{},length{};
    stamp.HighPart=info.ftLastWriteTime.dwHighDateTime; stamp.LowPart=info.ftLastWriteTime.dwLowDateTime;
    length.HighPart=info.nFileSizeHigh; length.LowPart=info.nFileSizeLow;
    return std::to_wstring(stamp.QuadPart)+L"-"+std::to_wstring(length.QuadPart);
}
JsonObject describeData(const fs::path& p,const Root& root,bool top,const WIN32_FILE_ATTRIBUTE_DATA& a) {
    require(!(a.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT),L"readonly");
    JsonObject item;
    field(item,L"name",top?root.name:p.filename().wstring());
    field(item,L"version",version(a));
    flag(item,L"dir",a.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY);
    flag(item,L"write",root.write);
    flag(item,L"sync",top&&root.sync);
    if(top) field(item,L"rootID",root.id);
    number(item,L"size",a.nFileSizeHigh*4294967296.0+a.nFileSizeLow);
    number(item,L"modified",(a.ftLastWriteTime.dwHighDateTime*4294967296.0+a.ftLastWriteTime.dwLowDateTime)/1e7-11644473600.);
    return item;
}
JsonObject describe(const fs::path& p,const Root& root,bool top) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    require(GetFileAttributesExW(p.c_str(),GetFileExInfoStandard,&a),L"missing");
    return describeData(p,root,top,a);
}
Str current(const fs::path& path) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if(!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&a)) {
        require(GetLastError()==ERROR_FILE_NOT_FOUND); return {};
    }
    require(!(a.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_SYSTEM)),L"readonly");
    return version(a);
}
struct Upload {
    fs::path temp,dest;
    Str base;
    uint64_t next=0, total=0;
    Handle handle;
    std::chrono::steady_clock::time_point last{};
    void clear(){
        handle.close();
        if(!temp.empty()) DeleteFileW(temp.c_str());
        temp.clear(); next=0;
    }
    ~Upload(){clear();}
};
struct Exchange {
    Upload upload;
    std::mutex& publish;
    explicit Exchange(std::mutex& m):publish(m){}
    JsonObject perform(const Config& cfg,bool sync,const JsonObject& request,Bytes& bytes,const std::atomic<unsigned>& epoch,unsigned generation) {
        auto op=text(request,L"op"), path=text(request,L"path");
        JsonObject reply;
        if(op!=L"write") require(bytes.empty(),L"invalid");
        if(op==L"list") {
            JsonArray items;
            if(path.empty()) {
                for(auto& root:cfg.roots) if((!sync||root.sync)&&accessible(root)) {
                    try { items.Append(describe(root.path,root,true)); } catch(const Issue&) {}
                }
            } else {
                auto t=resolve(cfg,path,sync,false);
                require(!t.root.file,L"invalid");
                WIN32_FIND_DATAW data{};
                HANDLE search=FindFirstFileExW((t.path/L"*").c_str(),FindExInfoBasic,&data,FindExSearchNameMatch,nullptr,FIND_FIRST_EX_LARGE_FETCH);
                if(search==INVALID_HANDLE_VALUE){require(GetLastError()==ERROR_FILE_NOT_FOUND,L"missing");}
                struct SearchClose { HANDLE h; ~SearchClose(){if(h!=INVALID_HANDLE_VALUE) FindClose(h);} } close{search};
                if(search!=INVALID_HANDLE_VALUE) do {
                    require(epoch.load()==generation,L"offline");
                    Str leaf=data.cFileName;
                    if(!valid(leaf)) continue;
                    if(data.dwFileAttributes&(FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_SYSTEM)) continue;
                    require(items.Size()<16000,L"io");
                    WIN32_FILE_ATTRIBUTE_DATA a{data.dwFileAttributes,data.ftCreationTime,data.ftLastAccessTime,data.ftLastWriteTime,data.nFileSizeHigh,data.nFileSizeLow};
                    items.Append(describeData(t.path/leaf,t.root,false,a));
                } while(FindNextFileW(search,&data));
            }
            if(path.empty()) flag(reply,L"progressV1",true);
            reply.Insert(L"items",items); return reply;
        }
        auto t=resolve(cfg,path,sync,op==L"mkdir"||op==L"write");
        auto& file=t.path;
        if(op==L"stat") return describe(file,t.root,t.top);
        require(!t.top || (t.root.file && (op==L"read" || op==L"write")),L"readonly");
        if(t.root.file && op==L"write") require(!text(request,L"version").empty(),L"conflict");
        if(op==L"read"){
            auto pos=integer(request,L"offset");
            Handle h;
            h.value=CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
            require(h.value!=INVALID_HANDLE_VALUE,L"missing");
            require(current(file)==text(request,L"version"),L"conflict");
            LARGE_INTEGER at{}; at.QuadPart=pos;
            require(SetFilePointerEx(h.value,at,nullptr,FILE_BEGIN));
            auto length=request.HasKey(L"length") ? integer(request,L"length") : Chunk;
            require(length>0 && length<=Chunk,L"invalid");
            bytes.resize(static_cast<size_t>(length)); DWORD n=0;
            require(ReadFile(h.value,bytes.data(),static_cast<DWORD>(bytes.size()),&n,nullptr));
            bytes.resize(n); return reply;
        }
        require(t.root.write,L"readonly");
        if(op==L"rename"){
            // Rename only a child in its current parent, never a grant, sibling
            // outside the grant, hidden staging upload, or replacement target.
            const auto name=text(request,L"name"), base=text(request,L"version");
            require(!sync && !t.top && !t.root.file,L"readonly");
            require(valid(name) && !base.empty(),L"invalid");
            std::lock_guard guard(publish);
            require(generation==epoch.load(),L"offline");
            auto source=resolve(cfg,path,false,false);
            const auto destination=source.path.parent_path()/name;
            WIN32_FILE_ATTRIBUTE_DATA attrs{};
            require(GetFileAttributesExW(source.path.c_str(),GetFileExInfoStandard,&attrs),L"missing");
            require(!(attrs.dwFileAttributes&(FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_SYSTEM|FILE_ATTRIBUTE_REPARSE_POINT)),L"readonly");
            require(version(attrs)==base,L"conflict");
            if(source.path.filename().wstring()!=name) {
                // MoveFileEx without REPLACE_EXISTING fails atomically on collision.
                require(MoveFileExW(source.path.c_str(),destination.c_str(),MOVEFILE_WRITE_THROUGH),L"conflict");
            }
            return describe(destination,source.root,false);
        }
        if(op==L"mkdir"){
            require(CreateDirectoryW(file.c_str(),nullptr),L"conflict");
            return describe(file,t.root,false);
        }
        require(op==L"write",L"invalid");
        auto pos=integer(request,L"offset"),total=integer(request,L"total");
        auto base=text(request,L"version");
        bool final=request.GetNamedBoolean(L"final");
        require(bytes.size()<=Chunk && pos+bytes.size()<=total && (pos+bytes.size()==total)==final &&
                (final || !bytes.empty()),L"invalid");
        auto& u=upload;
        if(pos==0){
            u.clear();
            require(current(file)==base,L"conflict");
            auto stage=file.parent_path()/(L".txdr-"+guid()+L".part");
            u.handle.value=CreateFileW(stage.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_HIDDEN,nullptr);
            require(u.handle.value!=INVALID_HANDLE_VALUE);
            u.temp=stage; u.dest=file; u.total=total; u.base=base;
        }
        require(!u.temp.empty() && u.dest==file && u.base==base && u.total==total && pos==u.next,L"conflict");
        DWORD n=0;
        require(WriteFile(u.handle.value,bytes.data(),static_cast<DWORD>(bytes.size()),&n,nullptr) && n==bytes.size());
        u.next+=n; u.last=std::chrono::steady_clock::now(); bytes.clear();
        if(!final){ field(reply,L"version",base); return reply; }
        require(FlushFileBuffers(u.handle.value)); u.handle.close();
        std::lock_guard guard(publish);
        require(generation==epoch.load(),L"offline");
        require(accessible(t.root) && current(file)==base,L"conflict");
        require(SetFileAttributesW(u.temp.c_str(),FILE_ATTRIBUTE_NORMAL));
        require(MoveFileExW(u.temp.c_str(),file.c_str(),MOVEFILE_WRITE_THROUGH | (base.empty()?0:MOVEFILE_REPLACE_EXISTING)),L"conflict");
        u.temp.clear();
        return describe(file,t.root,t.top);
    }
};
void transfer(SOCKET sock, void* raw, size_t length, bool write) {
    char* p=static_cast<char*>(raw);
    while(length){
        int n=write ? send(sock,p,static_cast<int>(length),0) : recv(sock,p,static_cast<int>(length),0);
        if(n<=0) throw Issue{L"offline"};
        p+=n; length-=n;
    }
}
using Digest=std::array<uint8_t,32>;
Digest proof(const std::string& key,uint8_t side,const Digest& host,const Digest& pad){
    std::array<uint8_t,65> message{}; message[0]=side;
    std::copy(host.begin(),host.end(),message.begin()+1);
    std::copy(pad.begin(),pad.end(),message.begin()+33);
    BCRYPT_ALG_HANDLE algo{};
    require(BCryptOpenAlgorithmProvider(&algo,BCRYPT_SHA256_ALGORITHM,nullptr,BCRYPT_ALG_HANDLE_HMAC_FLAG)>=0);
    Digest result{};
    const auto rc=BCryptHash(algo,reinterpret_cast<PUCHAR>(const_cast<char*>(key.data())),static_cast<ULONG>(key.size()),
                            message.data(),static_cast<ULONG>(message.size()),result.data(),static_cast<ULONG>(result.size()));
    BCryptCloseAlgorithmProvider(algo,0); require(rc>=0); return result;
}
void handshake(SOCKET sock,const std::string& key) {
    require(key.size()==16,L"auth");
    Digest host{},pad{},tag{};
    require(BCryptGenRandom(nullptr,host.data(),32,BCRYPT_USE_SYSTEM_PREFERRED_RNG)>=0);
    transfer(sock,host.data(),32,true); transfer(sock,pad.data(),32,false); transfer(sock,tag.data(),32,false);
    auto expected=proof(key,1,host,pad);
    unsigned diff=0;
    for(size_t i=0;i<32;i++) diff|=expected[i]^tag[i];
    require(diff==0,L"auth");
    auto result=proof(key,2,host,pad); transfer(sock,result.data(),32,true);
}
struct Secret {
    std::string value;
    Secret(){
        PCREDENTIALW c=nullptr;
        if(CredReadW(Credential,CRED_TYPE_GENERIC,0,&c)){
            if(c->CredentialBlobSize==16) value.assign(reinterpret_cast<char*>(c->CredentialBlob),16);
            SecureZeroMemory(c->CredentialBlob,c->CredentialBlobSize);
            CredFree(c);
        }
    }
    ~Secret(){if(!value.empty()) SecureZeroMemory(value.data(),value.size());}
};
void storeCode(Str code){
    require(code.size()==16,L"invalid");
    for(auto& c:code) { c=static_cast<wchar_t>(towupper(c)); require(wcschr(L"0123456789ABCDEF",c)!=nullptr && c!=0,L"invalid"); }
    std::string data(code.begin(),code.end());
    CREDENTIALW c{}; c.Type=CRED_TYPE_GENERIC; c.TargetName=const_cast<wchar_t*>(Credential);
    c.Persist=CRED_PERSIST_LOCAL_MACHINE; c.UserName=const_cast<wchar_t*>(L"TetherXDR iPad");
    c.CredentialBlob=reinterpret_cast<LPBYTE>(data.data()); c.CredentialBlobSize=16;
    BOOL ok=CredWriteW(&c,0); SecureZeroMemory(data.data(),data.size()); SecureZeroMemory(code.data(),code.size()*sizeof(wchar_t));
    require(ok,L"key");
}
JsonObject encodeConfig(const Config& cfg){
    JsonObject o; JsonArray roots;
    flag(o,L"enabled",cfg.enabled);
    for(auto& r:cfg.roots){
        JsonObject item;
        field(item,L"id",r.id); field(item,L"name",r.name); field(item,L"path",r.path.wstring());
        flag(item,L"write",r.write); flag(item,L"sync",r.sync); flag(item,L"file",r.file); roots.Append(item);
    }
    o.Insert(L"roots",roots); return o;
}
Config loadConfig(){
    Config cfg; DWORD size=0;
    if(RegGetValueW(HKEY_CURRENT_USER,ConfigKey,L"Shares",RRF_RT_REG_SZ,nullptr,nullptr,&size)!=ERROR_SUCCESS || size>1048576) return cfg;
    std::vector<wchar_t> value(size/sizeof(wchar_t)+1);
    if(RegGetValueW(HKEY_CURRENT_USER,ConfigKey,L"Shares",RRF_RT_REG_SZ,nullptr,value.data(),&size)!=ERROR_SUCCESS) return cfg;
    try {
        auto o=JsonObject::Parse(value.data()); cfg.enabled=o.GetNamedBoolean(L"enabled");
        for(auto elem:o.GetNamedArray(L"roots")){
            auto r=elem.GetObject(); cfg.roots.push_back({text(r,L"id"),text(r,L"name"),text(r,L"path"),r.GetNamedBoolean(L"write"),r.GetNamedBoolean(L"sync"),r.GetNamedBoolean(L"file",false)});
        }
    } catch(...){return {};}
    return cfg;
}
void saveConfig(const Config& cfg) {
    auto json=encodeConfig(cfg).Stringify();
    require(RegSetKeyValueW(HKEY_CURRENT_USER,ConfigKey,L"Shares",REG_SZ,json.c_str(),
            static_cast<DWORD>((json.size()+1)*sizeof(wchar_t)))==ERROR_SUCCESS);
}
fs::path selectShare(HWND owner,bool file) {
    Microsoft::WRL::ComPtr<IFileOpenDialog> dlg;
    require(SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dlg))),L"folder");
    const DWORD flags = FOS_FORCEFILESYSTEM|FOS_PATHMUSTEXIST|FOS_DONTADDTORECENT|FOS_NODEREFERENCELINKS|
                        (file ? FOS_FILEMUSTEXIST : FOS_PICKFOLDERS);
    require(SUCCEEDED(dlg->SetOptions(flags)),L"folder");
    if(FAILED(dlg->Show(owner))) return {};
    Microsoft::WRL::ComPtr<IShellItem> item; PWSTR path=nullptr;
    require(SUCCEEDED(dlg->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH,&path)),L"folder");
    fs::path result(path); CoTaskMemFree(path);
    require(accessible(Root{L"",L"",result,true,false,file}),L"folder"); return result;
}
// This runs only after the per-connection challenge succeeds. The sync service
// must explicitly confirm a complete batch. Neither file counts nor bytes imply it.
JsonObject validatedProgress(const Config& cfg,const JsonObject& req,int channel,size_t payloadBytes) {
    require(channel==1 && !payloadBytes,L"auth");
    const auto id=text(req,L"rootID"), phase=text(req,L"phase");
    require(phase==L"scanning" || phase==L"syncing" || phase==L"complete" ||
            phase==L"error" || phase==L"paused",L"invalid");
    require(std::any_of(cfg.roots.begin(),cfg.roots.end(),[&](const Root& r){
        return r.id==id && r.sync && r.write;
    }),L"missing");
    const auto done=integer(req,L"done"), total=integer(req,L"total");
    const auto files=integer(req,L"filesDone"), fileCount=integer(req,L"filesTotal");
    auto current=text(req,L"current");
    require(current.size()<=8192 && done<=total && files<=fileCount,L"invalid");
    if(phase==L"complete") require(done==total && files==fileCount && current.empty(),L"invalid");
    JsonObject value;
    field(value,L"phase",phase);
    field(value,L"current",current);
    for(auto key:{L"done",L"total",L"filesDone",L"filesTotal"})
        number(value,key,static_cast<double>(integer(req,key)));
    return value;
}
// usbmux device IDs are valid only for this attachment. Remember a verified
// device across idle service sockets, never infer pairing from another iPad.
struct VerifiedAttachment {
    int32_t id = -1;
    void observe(const std::vector<UsbIosDevice>& devices) {
        if(std::none_of(devices.begin(),devices.end(),[&](const UsbIosDevice& d){
            return d.connection_type=="USB" && d.device_id==id;
        })) id=-1;
    }
    bool attached() const { return id>=0; }
};
struct NetSocket {
    SOCKET sock;
    ~NetSocket(){ closesocket(sock); }
};
} // namespace

struct UsbFiles::State {
    Config cfg;
    bool paired=false;
    std::mutex mutex,publish;
    std::atomic<int> connected{0};
    std::atomic<uint64_t> bytes{0};
    Str deviceModel,deviceOS;
    UsbLinkEvidence link{};
    VerifiedAttachment attachment;
    std::map<Str,JsonObject> progress;
    uint64_t sampleBytes=0;
    double speed=0;
    std::chrono::steady_clock::time_point sampled=std::chrono::steady_clock::now();
    std::atomic<unsigned> epoch{0};
    Str error,previous;
    SOCKET active[2]{INVALID_SOCKET,INVALID_SOCKET};
    std::jthread workers[2];
    const bool preview = std::wstring(GetCommandLineW()).ends_with(L" --verify-files-ui");
    State() {
        if(preview) {
            paired=true;
            cfg.enabled=true;
            cfg.roots={{L"preview1",L"场景模型.blend",L"D:\\Studio\\场景模型.blend",true,true,true},{L"preview2",L"交付文件",L"D:\\Studio\\交付文件",true,true}};
            link={true,2,10000};
            deviceModel=L"iPad Pro"; deviceOS=L"iPadOS 26";
            bytes=2782182833ULL;
            return;
        }
        cfg=loadConfig();
        paired=!Secret().value.empty();
        if(paired) {
            wchar_t v[256]{}; DWORD n=sizeof(v);
            if(RegGetValueW(HKEY_CURRENT_USER,ConfigKey,L"DeviceModel",RRF_RT_REG_SZ,nullptr,v,&n)==ERROR_SUCCESS) deviceModel=v;
            n=sizeof(v); v[0]=0;
            if(RegGetValueW(HKEY_CURRENT_USER,ConfigKey,L"DeviceOS",RRF_RT_REG_SZ,nullptr,v,&n)==ERROR_SUCCESS) deviceOS=v;
        }
        for(int i=0;i<2;i++) workers[i]=std::jthread([this,i](std::stop_token stop){
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            try { serve(stop,i); } catch(...) { std::lock_guard lock(mutex); error=L"io"; }
            winrt::uninit_apartment();
        });
    }
    void cancelLocked(){
        ++epoch; progress.clear();
        if(!paired || !cfg.enabled) { attachment={}; link={}; }
        for(auto sock:active) if(sock!=INVALID_SOCKET) shutdown(sock,SD_BOTH);
    }
    ~State(){
        for(auto& worker:workers) worker.request_stop();
        std::lock_guard lock(mutex); cancelLocked();
    }
    void serve(std::stop_token stop,int index){
        Exchange session(publish);
        unsigned lastEpoch=0;
        while(!stop.stop_requested()){
            for(int i=0;i<8 && !stop.stop_requested();++i) std::this_thread::sleep_for(100ms);
            if(stop.stop_requested()) return;
            if(lastEpoch!=epoch.load() || std::chrono::steady_clock::now()-session.upload.last>60s) session.upload.clear();
            Config snapshot; unsigned currentEpoch;
            {
                std::lock_guard guard(mutex);
                if(!cfg.enabled || !paired) continue;
                // Empty root lists must also reach the iPad after the last share is removed.
                snapshot=cfg; currentEpoch=epoch.load(); lastEpoch=currentEpoch;
            }
            auto devices=UsbMuxClient::ListUsbDevices();
            {
                std::lock_guard guard(mutex);
                if(!connected && currentEpoch==epoch.load()) {
                    attachment.observe(devices);
                    if(!attachment.attached()) link={};
                }
            }
            for(const auto& device:devices){
                if(device.connection_type!="USB" || stop.stop_requested() || currentEpoch!=epoch.load()) continue;
                NetSocket connection{UsbMuxClient::ConnectToDevicePort(device.device_id,static_cast<uint16_t>(27425+index))};
                SOCKET sock=connection.sock; if(sock==INVALID_SOCKET) continue;
                {
                    std::lock_guard guard(mutex);
                    if(stop.stop_requested() || epoch.load()!=currentEpoch) break;
                    active[index]=sock;
                }
                DWORD timeout=15000;
                setsockopt(sock,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout));
                bool authorized=false;
                try{
                    { Secret secret; handshake(sock,secret.value); }
                    {
                        std::lock_guard guard(mutex);
                        require(currentEpoch==epoch.load(),L"offline");
                        authorized=true; ++connected;
                        attachment.id=device.device_id;
                    }
                    if(connected.load()==1 || index==1) {
                        auto evidence=QuerySingleIosUsbLinkEvidence();
                        std::lock_guard guard(mutex);
                        if(currentEpoch==epoch.load()) link=evidence;
                    }
                    { std::lock_guard guard(mutex); if(error==L"auth") error.clear(); }
                    while(!stop.stop_requested() && currentEpoch==epoch.load()){
                        uint32_t size=0; transfer(sock,&size,4,false); size=ntohl(size);
                        require(size && size<=65536,L"invalid");
                        std::string json(size,'\0'); transfer(sock,json.data(),size,false);
                        auto req=JsonObject::Parse(winrt::to_hstring(json));
                        auto count=integer(req,L"bytes"); require(count<=Chunk,L"invalid");
                        Bytes body(static_cast<size_t>(count)); transfer(sock,body.data(),body.size(),false);
                        if(stop.stop_requested() || currentEpoch!=epoch.load()) break;
                        JsonObject reply;
                        auto op=text(req,L"op");
                        try {
                            if(req.HasKey(L"deviceModel") && req.HasKey(L"deviceOS")) {
                                auto model=text(req,L"deviceModel"), os=text(req,L"deviceOS");
                                require(model.size()<=128 && os.size()<=128,L"invalid");
                                std::lock_guard guard(mutex);
                                if(currentEpoch==epoch.load() && (model!=deviceModel || os!=deviceOS)) {
                                    deviceModel=model; deviceOS=os;
                                    RegSetKeyValueW(HKEY_CURRENT_USER,ConfigKey,L"DeviceModel",REG_SZ,model.c_str(),DWORD((model.size()+1)*sizeof(wchar_t)));
                                    RegSetKeyValueW(HKEY_CURRENT_USER,ConfigKey,L"DeviceOS",REG_SZ,os.c_str(),DWORD((os.size()+1)*sizeof(wchar_t)));
                                }
                            }
                            if(op==L"progress") {
                                const auto id=text(req,L"rootID");
                                auto value=validatedProgress(snapshot,req,index,body.size());
                                std::lock_guard guard(mutex);
                                if(currentEpoch==epoch.load()) progress[id]=value;
                            } else reply=session.perform(snapshot,index!=0,req,body,epoch,currentEpoch);
                        }
                        catch(const Issue& ex){ body.clear(); field(reply,L"error",ex.code); }
                        catch(...){ body.clear(); field(reply,L"error",L"io"); }
                        if(currentEpoch!=epoch.load()) break;
                        number(reply,L"uploadChunk",static_cast<double>(Chunk));
                        number(reply,L"bytes",static_cast<double>(body.size()));
                        auto out=winrt::to_string(reply.Stringify());
                        require(out.size()<=8*1024*1024);
                        size=htonl(static_cast<uint32_t>(out.size()));
                        transfer(sock,&size,4,true); transfer(sock,out.data(),out.size(),true);
                        if(!body.empty()) transfer(sock,body.data(),body.size(),true);
                        {std::lock_guard guard(mutex); if(epoch.load()==currentEpoch) bytes.fetch_add(count+body.size());}
                    }
                } catch(const Issue& e) {
                    if(Str(e.code)==L"auth"){std::lock_guard guard(mutex);error=L"auth";}
                } catch(...){ std::lock_guard guard(mutex); error=L"io"; }
                if(authorized) {
                    std::lock_guard guard(mutex);
                    --connected;
                    if(index==1) {
                        // Invalidate successful and active batches on disconnect. Preserve
                        // a reported error until a new scan starts or the user clears it.
                        std::erase_if(progress,[](const auto& item){
                            return text(item.second,L"phase")!=L"error";
                        });
                    }
                }
                session.upload.clear();
                {std::lock_guard guard(mutex);active[index]=INVALID_SOCKET;}
            }
        }
    }
};
UsbFiles::UsbFiles():state_(std::make_unique<State>()){}
UsbFiles::~UsbFiles()=default;
void UsbFiles::ClearCache(){
    auto& s=*state_;std::lock_guard guard(s.mutex);
    s.cancelLocked();s.bytes.store(0);s.sampleBytes=0;s.speed=0;s.error.clear();
}
void UsbFiles::Command(HWND owner,const Str& json){
    auto& s=*state_;
    try{
        auto req=JsonObject::Parse(json); auto cmd=text(req,L"cmd");
        if(cmd==L"files_status") return;
        if(s.preview && cmd!=L"files_clear") return;
        if(cmd==L"files_clear"){ ClearCache(); return; }
        fs::path chosen;
        const bool file=req.GetNamedBoolean(L"file",false);
        if(cmd==L"files_add"){ chosen=selectShare(owner,file); if(chosen.empty()) return; }
        std::lock_guard guard(s.mutex);
        Config cfg=s.cfg;
        if(cmd==L"files_pair"){
            require(!s.paired,L"invalid");
            storeCode(text(req,L"code")); s.paired=true; cfg.enabled=true;
        }else if(cmd==L"files_forget"){
            require(CredDeleteW(Credential,CRED_TYPE_GENERIC,0) || GetLastError()==ERROR_NOT_FOUND,L"key");
            s.paired=false;cfg.enabled=false;s.cancelLocked();
            s.deviceModel.clear(); s.deviceOS.clear();
            RegDeleteKeyValueW(HKEY_CURRENT_USER,ConfigKey,L"DeviceModel");
            RegDeleteKeyValueW(HKEY_CURRENT_USER,ConfigKey,L"DeviceOS");
        }else if(cmd==L"files_enable"){
            cfg.enabled=req.GetNamedBoolean(L"enabled"); require(!cfg.enabled||s.paired,L"key");
        }else if(cmd==L"files_remove"){
            auto id=text(req,L"id");std::erase_if(cfg.roots,[&](auto& r){return r.id==id;});
        }else if(cmd==L"files_add"){
            // Never silently upgrade a legacy read-only request to writable access.
            require(req.GetNamedBoolean(L"write",false),L"invalid");
            const bool sync=req.GetNamedBoolean(L"sync");
            Str name=chosen.filename().wstring(); if(name.empty()) name=chosen.root_name().wstring().substr(0,1);
            require(valid(name) && cfg.roots.size()<64,L"folder");
            for(auto& r:cfg.roots){
                require(!eq(r.name,name) && !eq(r.path.wstring(),chosen.wstring()),L"folder");
            }
            cfg.roots.push_back({guid(),name,chosen,true,sync,file});
        }else return;
        saveConfig(cfg); s.cfg=std::move(cfg);s.cancelLocked();
        if(!s.cfg.enabled) {
            s.bytes.store(0); s.sampleBytes=0; s.speed=0;
        }
        s.error.clear();
    }catch(const Issue& e){ std::lock_guard guard(s.mutex); s.error=e.code; }
    catch(...){ std::lock_guard guard(s.mutex); s.error=L"io"; }
}
Str UsbFiles::Status(bool force){
    auto& s=*state_;std::lock_guard guard(s.mutex);
    auto o=encodeConfig(s.cfg);
    auto now=std::chrono::steady_clock::now();
    auto elapsed=std::chrono::duration<double>(now-s.sampled).count();
    if(elapsed>=0.5) {
        auto total=s.bytes.load(); s.speed=total>=s.sampleBytes?(total-s.sampleBytes)/elapsed:0;
        s.sampleBytes=total; s.sampled=now;
    }
    field(o,L"deviceModel",s.deviceModel); field(o,L"deviceOS",s.deviceOS);
    number(o,L"linkMbps",s.link.rateMbps); number(o,L"linkRateState",s.link.rateState);
    number(o,L"speedBps",s.preview ? 82418074 : (s.connected>0 ? s.speed : 0));
    auto roots=o.GetNamedArray(L"roots");
    for(uint32_t i=0;i<roots.Size();++i) {
        auto r=roots.GetAt(i).GetObject(); auto id=text(r,L"id");
        auto it=s.progress.find(id);
        if(s.preview) {
            JsonObject p; field(p,L"phase",i?L"complete":L"syncing");
            number(p,L"done",i?134217728:644245094); number(p,L"total",i?134217728:1073741824);
            number(p,L"filesDone",i?12:0); number(p,L"filesTotal",i?12:1);
            field(p,L"current",i?L"":L"场景模型.blend"); r.Insert(L"progress",p);
        } else if(it!=s.progress.end()) r.Insert(L"progress",it->second);
    }
    field(o,L"event",L"files");flag(o,L"paired",s.paired);flag(o,L"connected",s.paired && s.cfg.enabled && (s.connected>0||s.attachment.attached()||s.preview));
    flag(o,L"channelOpen",s.connected>0||s.preview);
    number(o,L"bytes",static_cast<double>(s.bytes.load()));field(o,L"error",s.error);
    number(o,L"revision",static_cast<double>(s.epoch.load()));
    Str json=o.Stringify().c_str();
    if(!force && s.previous==json) return {};
    return s.previous=json;
}
} // namespace tetherxdr
