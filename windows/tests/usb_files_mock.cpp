// No device, registry, credentials or shared user directories are needed.
#include "../src/files/usb_files.cpp"
#include <iostream>
#include <fstream>
namespace tetherxdr {
int testFiles(){
    auto root=fs::temp_directory_path()/(L"txdr-test-"+guid());
    fs::create_directories(root/L"同步");
    struct Cleanup { fs::path path; ~Cleanup(){std::error_code e;fs::remove_all(path,e);} } cleanup{root};
    Config cfg{true,{{L"1",L"Sync",root/L"同步",true,true},{L"2",L"Read",root,false,false}}};
    std::mutex m; Exchange ex(m); std::atomic<unsigned> epoch{0};
    auto run=[&](Str op,Str path,Bytes& data,Str ver=L"",int offset=0,int total=0,bool final=false){
        JsonObject req;
        field(req,L"op",op);field(req,L"path",path);field(req,L"version",ver);
        number(req,L"offset",offset);number(req,L"total",total);flag(req,L"final",final);
        return ex.perform(cfg,false,req,data,epoch,0);
    };
    auto rename=[&](Str path,Str name,Str ver){
        JsonObject req; field(req,L"op",L"rename"); field(req,L"path",path);
        field(req,L"name",name); field(req,L"version",ver);
        Bytes none; return ex.perform(cfg,false,req,none,epoch,0);
    };
    auto reject=[&](Str op,Str path,Str error,Str version=L""){
        Bytes b;try{run(op,path,b,version,0,0,true);}catch(const Issue& e){return error==e.code;}return false;
    };
    JsonObject report;
    field(report,L"rootID",L"1"); field(report,L"phase",L"syncing"); field(report,L"current",L"scene.blend");
    number(report,L"done",42); number(report,L"total",42);
    number(report,L"filesDone",0); number(report,L"filesTotal",1);
    require(text(validatedProgress(cfg,report,1,0),L"phase")==L"syncing");
    auto invalidProgress=[&](int channel){
        try { validatedProgress(cfg,report,channel,0); } catch(const Issue&) { return true; }
        return false;
    };
    require(invalidProgress(0));
    field(report,L"phase",L"complete"); require(invalidProgress(1));
    field(report,L"current",L""); require(invalidProgress(1));
    number(report,L"filesDone",1);
    require(text(validatedProgress(cfg,report,1,0),L"phase")==L"complete");
    field(report,L"rootID",L"2"); require(invalidProgress(1));
    field(report,L"rootID",L"removed"); require(invalidProgress(1));
    field(report,L"rootID",L"1"); number(report,L"done",41); require(invalidProgress(1));
    field(report,L"phase",L"error");
    require(text(validatedProgress(cfg,report,1,0),L"phase")==L"error");
    number(report,L"done",43); require(invalidProgress(1));
    Bytes b;
    auto roots=run(L"list",L"",b).GetNamedArray(L"items");
    require(roots.Size()==2 && text(roots.GetObjectAt(0),L"rootID")==L"1");
    JsonObject list;
    field(list,L"op",L"list"); field(list,L"path",L"");
    auto emptyList=ex.perform(Config{},true,list,b,epoch,0);
    require(emptyList.GetNamedBoolean(L"progressV1") && emptyList.GetNamedArray(L"items").Size()==0);
    fs::create_directories(root/L"second");
    cfg.roots.push_back({L"3",L"Second",root/L"second",true,true});
    auto syncRoots=ex.perform(cfg,true,list,b,epoch,0).GetNamedArray(L"items");
    require(syncRoots.Size()==2 && text(syncRoots.GetObjectAt(1),L"rootID")==L"3");
    VerifiedAttachment presence;
    std::vector<UsbIosDevice> devices{{41,"USB"},{55,"USB"}};
    presence.observe(devices);
    require(!presence.attached());  // cable alone proves nothing about pairing
    presence.id=41;
    presence.observe(devices);
    require(presence.attached());  // no transfer socket, same attachment
    presence.observe({{41,"Network"},{55,"USB"}});
    require(!presence.attached());
    presence.observe(devices);
    require(!presence.attached()); // new attachment must authenticate again
    const auto chosen=root/L"任意格式.custom";
    {std::ofstream out(chosen,std::ios::binary);out<<"abc";}
    cfg.roots.push_back({L"4",L"任意格式.custom",chosen,true,true,true});
    auto single=ex.perform(cfg,true,list,b,epoch,0).GetNamedArray(L"items").GetObjectAt(2);
    require(!single.GetNamedBoolean(L"dir") && single.GetNamedBoolean(L"sync") && text(single,L"rootID")==L"4");
    require(encodeConfig(cfg).GetNamedArray(L"roots").GetObjectAt(3).GetNamedBoolean(L"file"));
    const Str leaf=L"任意格式.custom";
    const auto first=text(single,L"version");
    run(L"read",leaf,b,first); require(b==Bytes{97,98,99});
    require(reject(L"read",leaf+L"/child",L"missing"));
    require(reject(L"write",leaf+L"/../sibling",L"missing"));
    require(reject(L"mkdir",leaf,L"readonly"));
    require(reject(L"list",leaf,L"invalid"));
    require(reject(L"write",leaf,L"conflict",L"stale"));
    b={0,1}; run(L"write",leaf,b,first,0,4,false);
    require(fs::file_size(chosen)==3);
    b={2,3}; auto updated=run(L"write",leaf,b,first,2,4,true);
    require(text(updated,L"rootID")==L"4");
    b.clear(); run(L"read",leaf,b,text(updated,L"version")); require(b==Bytes{0,1,2,3});
    require(reject(L"write",leaf,L"conflict",first));
    b.clear(); cfg.roots.back().sync=false;
    require(ex.perform(cfg,true,list,b,epoch,0).GetNamedArray(L"items").Size()==2);
    fs::remove(chosen); fs::create_directory(chosen);
    require(reject(L"read",leaf,L"missing"));
    cfg.roots.pop_back();
    b.clear();
    epoch=1;
    try { run(L"list",L"Sync",b); require(false); } catch(const Issue& e) { require(Str(e.code)==L"offline"); }
    epoch=0;
    require(reject(L"read",L"Sync/../private",L"invalid"));
    require(reject(L"write",L"Sync/A:stream",L"invalid"));
    require(reject(L"write",L"Sync/NUL.txt",L"invalid"));
    require(reject(L"write",L"Read/test",L"readonly"));
    require(reject(L"read",L"Alien",L"missing"));
    run(L"mkdir",L"Sync/模型",b);
    // Rename regression coverage uses only this test's temporary shared root.
    run(L"mkdir",L"Sync/改名前",b);
    auto dirBefore=run(L"stat",L"Sync/改名前",b);
    auto dirAfter=rename(L"Sync/改名前",L"改名后",text(dirBefore,L"version"));
    require(text(dirAfter,L"name")==L"改名后" && fs::is_directory(root/L"同步/改名后"));
    { std::ofstream out(root/L"同步/改名后/文件.txt",std::ios::binary); out<<"rename"; }
    auto childBefore=run(L"stat",L"Sync/改名后/文件.txt",b);
    auto childAfter=rename(L"Sync/改名后/文件.txt",L"新文件.txt",text(childBefore,L"version"));
    require(text(childAfter,L"name")==L"新文件.txt" && fs::exists(root/L"同步/改名后/新文件.txt") && !fs::exists(root/L"同步/改名后/文件.txt"));
    auto denyRename=[&](Str from,Str to,Str rev,Str expected) {
        try { rename(from,to,rev); } catch(const Issue& issue) { return Str(issue.code)==expected; }
        return false;
    };
    const Str renamed=L"Sync/改名后/新文件.txt", rev=text(childAfter,L"version");
    require(denyRename(renamed,L"../越界",rev,L"invalid"));
    require(denyRename(renamed,L"sub\\file",rev,L"invalid"));
    require(denyRename(renamed,L"CON.txt",rev,L"invalid"));
    require(denyRename(renamed,L"过期.txt",L"stale",L"conflict"));
    require(denyRename(L"Read/同步",L"禁止",rev,L"readonly"));
    require(denyRename(L"Sync",L"禁止",rev,L"readonly"));
    { std::ofstream out(root/L"同步/改名后/占用.txt"); out<<"keep"; }
    require(denyRename(renamed,L"占用.txt",rev,L"conflict"));
    require(fs::file_size(root/L"同步/改名后/新文件.txt")==6);
    cfg.roots.push_back({L"5",L"Exact",root/L"同步/改名后/新文件.txt",true,false,true});
    require(denyRename(L"Exact",L"禁止",rev,L"readonly"));
    cfg.roots.pop_back();
    require(fs::exists(root/L"同步/改名后/新文件.txt") && fs::file_size(root/L"同步/改名后/占用.txt")==4);
    Str file=L"Sync/模型/scene.blend";
    b={1,2,3};run(L"write",file,b,L"",0,5,false);
    require(!fs::exists(root/L"同步/模型/scene.blend"));
    b={4,5};auto info=run(L"write",file,b,L"",3,5,true);
    auto ver=text(info,L"version");
    require(reject(L"write",file,L"conflict",L"wrong-version"));
    run(L"read",file,b,ver);require(b==Bytes{1,2,3,4,5});
    b.clear();
    JsonObject part;
    field(part,L"op",L"read"); field(part,L"path",file); field(part,L"version",ver);
    number(part,L"offset",1); number(part,L"length",1);
    ex.perform(cfg,false,part,b,epoch,0); require(b==Bytes{2});
    b={9};run(L"write",file,b,ver,0,3,false);
    run(L"read",file,b,ver);require(b==Bytes{1,2,3,4,5});
    b={8,7};auto newer=run(L"write",file,b,ver,1,3,true);
    require(reject(L"read",file,L"conflict",ver));
    run(L"read",file,b,text(newer,L"version"));require(b==Bytes{9,8,7});
    b.clear();run(L"write",L"Sync/empty",b,L"",0,0,true);
    require(fs::file_size(root/L"同步/empty")==0);
    Digest empty{};auto d=proof("0123456789ABCDEF",1,empty,empty);
    require(d!=proof("0123456789ABCDEF",2,empty,empty));
    require(d!=proof("0123456789ABCDE0",1,empty,empty));
    std::cout<<"USB Files: scoped paths, auth, read/write, atomic publication, rename boundaries and conflicts passed\n";
    return 0;
}
}
int main(){
    winrt::init_apartment();
    try{return tetherxdr::testFiles();}
    catch(const tetherxdr::Issue& e){std::wcerr<<e.code<<L"\n";return 1;}
    catch(...){return 2;}
}
