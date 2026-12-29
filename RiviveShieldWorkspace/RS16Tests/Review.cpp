// Additional Windows checks. All writes target a fresh, private test directory.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <sqlite3.h>
#include "p3_draft.hpp"
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <memory>
#include <iterator>
namespace {
using namespace rivive::p3_draft;
namespace fs=std::filesystem;
using namespace std::chrono_literals;
void check(bool ok,const char* what) { if (!ok) throw std::runtime_error(what); }
std::string bytes(const fs::path& f) {
    std::ifstream stream(f,std::ios::binary);
    check(stream.good(),"file read");
    return {std::istreambuf_iterator<char>(stream),{}};
}
// Called by SQLite on the verifier's connection, while all file pins must be held.
int calls=0;
int conflicts=0;
int inspect(sqlite3* db,char**,const sqlite3_api_routines*) {
    ++calls;
    const auto* path=sqlite3_db_filename(db,"main");
    if (!path || sqlite3_db_readonly(db,"main")!=1) return SQLITE_ERROR;
    const auto filename=fs::u8path(path);
    for (auto suffix:{L"",L"-wal",L"-shm"}) {
        const auto name=filename.native()+suffix;
        if (GetFileAttributesW(name.c_str())==INVALID_FILE_ATTRIBUTES) continue;
        const auto h=CreateFileW(name.c_str(),GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,
                                 nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if (h!=INVALID_HANDLE_VALUE) { CloseHandle(h); return SQLITE_ERROR; }
        if (GetLastError()!=ERROR_SHARING_VIOLATION) return SQLITE_ERROR;
        ++conflicts;
    }
    return SQLITE_OK;
}
void extra(bool links) {
    const auto root=fs::current_path()/("extra-"+std::to_string(GetCurrentProcessId())+"-"+
        std::to_string(SteadyTime::clock::now().time_since_epoch().count()));
    check(fs::create_directory(root),"collision");
    const auto file=root/"rooms #1.sqlite";
    const auto path=file.u8string();
    const auto at=std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
    const ProcessObservation stopped{{"review",2,1234,"creation-time"},ProcessState::Exited,at,1,true};
    const DatabaseVerifier verifier;
    const auto audit=[&](const std::string& target, const ProcessObservation& p) {
        return verifier.check(target,p,SteadyTime::clock::now()+3s);
    };
    int total=0;
    const auto rejected=[&](const char* label,const Result<DatabaseCheck>& result) {
        const auto* v=std::get_if<DatabaseCheck>(&result);
        check(!v || (!v->writersConfirmedStopped || v->integrity!=CheckOutcome::Passed ||
                     v->foreignKeys!=CheckOutcome::Passed),label);
        std::cout<<"DENIED "<<label<<'\n'; ++total;
    };
    const auto passed=[&](const char* label,const Result<DatabaseCheck>& result) {
        const auto* v=std::get_if<DatabaseCheck>(&result);
        check(v && v->integrity==CheckOutcome::Passed && v->foreignKeys==CheckOutcome::Passed &&
            v->configuredDatabaseKey==path && v->writersConfirmedStopped,label);
        std::cout<<"VERIFIED "<<label<<'\n'; ++total;
    };
    sqlite3* raw=nullptr;
    check(sqlite3_open(path.c_str(),&raw)==SQLITE_OK,"create");
    using Db=std::unique_ptr<sqlite3,decltype(&sqlite3_close)>;
    Db writer(raw,sqlite3_close);
    const auto exec=[&](const char* s) {
        check(sqlite3_exec(writer.get(),s,nullptr,nullptr,nullptr)==SQLITE_OK,"fixture SQL");
    };
    exec("CREATE TABLE item(k INTEGER PRIMARY KEY); INSERT INTO item VALUES(1);");
    check(sqlite3_txn_state(raw,"main")==SQLITE_TXN_NONE,"idle fixture");
    rejected("idle write-capable connection",audit(path,stopped));
    writer.reset();
    if (links) {
        const auto alias=root/"alternate.sqlite";
        fs::create_hard_link(file,alias);
        rejected("hard-link alias",audit(alias.u8string(),stopped));
        check(fs::remove(alias),"remove disposable alias");
        passed("single link restored",audit(path,stopped));
        std::cout<<"PASS hard-link enforcement and release\n";
        return;
    }
    auto prior=stopped; prior.identity.generation=0;
    rejected("missing generation",audit(path,prior));
    prior=stopped; prior.identity.creationToken.clear();
    rejected("missing creation token",audit(path,prior));
    prior=stopped; prior.observedAt+=1h;
    rejected("future stop",audit(path,prior));
    prior=stopped; prior.state=ProcessState::Unknown;
    rejected("unknown process",audit(path,prior));
    rejected("relative path",audit("rooms #1.sqlite",stopped));
    rejected("embedded NUL",audit(path+std::string(1,'\0')+".other",stopped));
    const auto journal=fs::u8path(path+"-journal");
    { std::ofstream out(journal,std::ios::binary); out<<"held journal fixture"; }
    const auto mainBefore=bytes(file);
    rejected("possible hot journal",audit(path,stopped));
    check(bytes(journal)=="held journal fixture" && bytes(file)==mainBefore,"journal changed");
    check(fs::remove(journal),"remove disposable journal");
    auto callback=&inspect;
    void (*entry)()=nullptr;
    static_assert(sizeof(entry)==sizeof(callback));
    std::memcpy(&entry,&callback,sizeof(entry));
    check(sqlite3_auto_extension(entry)==SQLITE_OK,"probe registration");
    passed("read-only main and competing open denied",audit(path,stopped));
    check(calls==1 && conflicts==1,"main pin was not held");
    sqlite3_reset_auto_extension();
    check(sqlite3_open_v2(path.c_str(),&raw,SQLITE_OPEN_READWRITE,nullptr)==SQLITE_OK,"pins leaked");
    writer.reset(raw);
    int flag=1;
    exec("PRAGMA journal_mode=WAL; PRAGMA wal_autocheckpoint=0;");
    check(sqlite3_file_control(raw,"main",SQLITE_FCNTL_PERSIST_WAL,&flag)==SQLITE_OK &&
          sqlite3_db_config(raw,SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE,1,nullptr)==SQLITE_OK,"pin WAL");
    exec("INSERT INTO item VALUES(2);");
    writer.reset();
    const auto wal=fs::u8path(path+"-wal"),shm=fs::u8path(path+"-shm");
    const auto snapshot=bytes(file),frames=bytes(wal);
    check(sqlite3_auto_extension(entry)==SQLITE_OK,"WAL probe registration");
    passed("read-only WAL and three competing opens denied",audit(path,stopped));
    check(calls==2 && conflicts==4,"WAL pin missing");
    sqlite3_reset_auto_extension();
    check(bytes(file)==snapshot && bytes(wal)==frames && fs::exists(shm),"snapshot changed");
    const auto stored=root/"reserved-shm";
    fs::rename(shm,stored);
    rejected("missing SHM",audit(path,stopped));
    check(!fs::exists(shm) && bytes(wal)==frames,"SHM created");
    fs::rename(stored,shm);
    fs::rename(wal,root/"reserved-wal");
    rejected("missing WAL",audit(path,stopped));
    check(!fs::exists(wal) && fs::exists(shm) && bytes(file)==snapshot,"WAL created");
    fs::rename(shm,stored);
    rejected("missing WAL pair",audit(path,stopped));
    check(!fs::exists(wal) && !fs::exists(shm) && bytes(file)==snapshot,"sidecars created");
    std::cout<<"PASS extra="<<total<<" write-open conflicts="<<conflicts<<'\n';
}
}
int main(int argc, char** argv) {
    try {
        const bool links=argc==2 && std::strcmp(argv[1],"--hard-link")==0;
        check(argc==1 || links,"invalid test selection");
        extra(links);
        return 0;
    }
    catch(const std::exception& ex) { std::cerr<<"FAIL "<<ex.what()<<'\n'; return 1; }
}
