#include "rsn.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fstream>
#include <sstream>
#include <cstring>

namespace fm {
namespace {
constexpr size_t maxAlbum=128*1024*1024, maxTrack=16*1024*1024;
using Album=std::vector<RsnTrack>;

bool spcName(const std::wstring& name) {
    return name.size()>4 && !_wcsicmp(name.c_str()+name.size()-4,L".spc");
}
void checkSize(int64_t size,size_t& total) {
    if (size<0x10180 || size>int64_t(maxTrack) || total+size>maxAlbum)
        throw std::runtime_error("Invalid SPC size or RSN exceeds 128 MiB");
    total+=size;
}

// Use the Windows libarchive reader when available. Never extract a pathname
// supplied by the archive to disk. Only RAR/RAR5 formats are enabled.
struct Reader {
    HMODULE dll=LoadLibraryExW(L"archiveint.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    void* ar=nullptr;
    template<class T> T entry(const char* name) {
        auto proc=dll ? GetProcAddress(dll,name):nullptr;
        if (!proc) throw std::runtime_error("No Windows RAR reader");
        T fn;
        std::memcpy(&fn,&proc,sizeof(fn));
        return fn;
    }
    using Unary=int(*)(void*);
    Unary freeReader=nullptr;
    ~Reader() {
        if (ar) freeReader(ar);
        if (dll) FreeLibrary(dll);
    }
    Album read(const Bytes& bytes) {
        freeReader=entry<Unary>("archive_read_free");
        ar=entry<void*(*)()>("archive_read_new")();
        if (!ar) throw std::bad_alloc();
        entry<Unary>("archive_read_support_format_rar")(ar);
        entry<Unary>("archive_read_support_format_rar5")(ar);
        auto open=entry<int(*)(void*,const void*,size_t)>("archive_read_open_memory");
        auto next=entry<int(*)(void*,void**)>("archive_read_next_header");
        auto name=entry<const wchar_t*(*)(void*)>("archive_entry_pathname_w");
        auto size=entry<int64_t(*)(void*)>("archive_entry_size");
        auto type=entry<unsigned(*)(void*)>("archive_entry_filetype");
        auto data=entry<ptrdiff_t(*)(void*,void*,size_t)>("archive_read_data");
        if (open(ar,bytes.data(),bytes.size())) throw std::runtime_error("Cannot open RAR");
        Album album;
        size_t total=0;
        void* item=nullptr;
        for (;;) {
            int status=next(ar,&item);
            if (status==1) break; // ARCHIVE_EOF
            if (status || !name(item)) throw std::runtime_error("Invalid RAR entry");
            std::wstring path=name(item);
            if (type(item)!=0100000 || !spcName(path)) continue;
            auto len=size(item);
            checkSize(len,total);
            auto buf=std::make_shared<Bytes>(size_t(len));
            if (data(ar,buf->data(),buf->size())!=len)
                throw std::runtime_error("Cannot decompress SPC");
            uint8_t end;
            if (data(ar,&end,1)!=0) throw std::runtime_error("Invalid SPC data");
            album.push_back({path,std::move(buf)});
        }
        return album;
    }
};

// For solid archives and Windows versions without a RAR reader, use
// installed 7-Zip. Capture stdout directly, without a shell or temp files.
struct Handle {
    HANDLE h=nullptr;
    ~Handle() { if (h && h!=INVALID_HANDLE_VALUE) CloseHandle(h); }
};
Bytes sevenZip(const fs::path& path,bool list,size_t limit) {
    wchar_t dir[MAX_PATH];
    auto n=GetEnvironmentVariableW(L"ProgramFiles",dir,MAX_PATH);
    if (!n || n>=MAX_PATH) throw std::runtime_error("Cannot locate Program Files");
    auto exe=fs::path(dir)/L"7-Zip"/L"7z.exe";
    auto full=fs::absolute(path).wstring();
    if (full.find(L'"')!=std::wstring::npos) throw std::runtime_error("Invalid RSN path");
    std::wstring cmd=L"7z.exe ";
    cmd+=list ? L"l -ba -slt -sccUTF-8 " : L"x -so ";
    cmd+=L"-bd -bse0 -bsp0 -p- -ssc- -ir!*.spc -- \""+full+L"\"";
    SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
    Handle rd,wr,nul{CreateFileW(L"NUL",GENERIC_READ|GENERIC_WRITE,
                              FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr)};
    if (nul.h==INVALID_HANDLE_VALUE || !CreatePipe(&rd.h,&wr.h,&sa,65536) ||
        !SetHandleInformation(rd.h,HANDLE_FLAG_INHERIT,0))
        throw std::runtime_error("Cannot create RSN reader pipe");
    STARTUPINFOW si{};
    si.cb=sizeof(si);
    si.dwFlags=STARTF_USESTDHANDLES;
    si.hStdInput=si.hStdError=nul.h;
    si.hStdOutput=wr.h;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,
                        nullptr,exe.parent_path().c_str(),&si,&pi))
        throw std::runtime_error("Cannot read RSN. Install 64-bit 7-Zip in Program Files.");
    Handle process{pi.hProcess},thread{pi.hThread};
    CloseHandle(wr.h); wr.h=nullptr;
    Bytes out;
    auto start=GetTickCount64();
    try {
        for (;;) {
            DWORD available=0;
            if (GetTickCount64()-start>30000) throw std::runtime_error("RSN read timeout");
            if (!PeekNamedPipe(rd.h,nullptr,0,nullptr,&available,nullptr)) break;
            if (!available) {
                if (WaitForSingleObject(process.h,4)==WAIT_OBJECT_0 &&
                    (!PeekNamedPipe(rd.h,nullptr,0,nullptr,&available,nullptr) || !available)) break;
                continue;
            }
            if (available>limit-out.size()) throw std::runtime_error("RSN size mismatch");
            auto old=out.size();
            out.resize(old+available);
            DWORD got=0;
            if (!ReadFile(rd.h,out.data()+old,available,&got,nullptr) || !got)
                throw std::runtime_error("Cannot read 7-Zip output");
            out.resize(old+got);
        }
        DWORD code=0;
        if (WaitForSingleObject(process.h,2000)!=WAIT_OBJECT_0 ||
            !GetExitCodeProcess(process.h,&code) || code)
            throw std::runtime_error("Cannot decode RSN (damaged, encrypted or unsupported)");
    } catch (...) {
        TerminateProcess(process.h,1);
        throw;
    }
    return out;
}

Album readSolid(const fs::path& path) {
    auto listing=sevenZip(path,true,4*1024*1024);
    std::istringstream in(std::string(listing.begin(),listing.end()));
    std::string line,name;
    Album tracks;
    size_t total=0;
    while (std::getline(in,line)) {
        if (!line.empty() && line.back()=='\r') line.pop_back();
        if (line.rfind("Path = ",0)==0) name=line.substr(7);
        if (line=="Folder = +") name.clear();
        if (line.rfind("Size = ",0)!=0 || name.empty()) continue;
        auto file=fs::u8path(name).wstring();
        name.clear();
        if (!spcName(file)) continue;
        auto len=std::stoll(line.substr(7));
        checkSize(len,total);
        tracks.push_back({file,std::make_shared<Bytes>(size_t(len))});
    }
    if (!tracks.empty()) {
        auto bytes=sevenZip(path,false,total);
        if (bytes.size()!=total) throw std::runtime_error("Incomplete RSN");
        auto pos=bytes.begin();
        for (auto& t:tracks) {
            std::copy_n(pos,t.data->size(),t.data->begin());
            pos+=t.data->size();
        }
    }
    return tracks;
}
}

std::vector<RsnTrack> readRsn(const fs::path& file) {
    std::ifstream f(file,std::ios::binary|std::ios::ate);
    auto size=f.tellg();
    if (size<8 || size>std::streamoff(maxAlbum)) throw std::runtime_error("Invalid RSN size");
    Bytes bytes(static_cast<size_t>(size));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(bytes.data()),size) ||
        std::memcmp(bytes.data(),"Rar!\x1a\x07",6)!=0)
        throw std::runtime_error("Invalid RSN: expected RAR archive");
    Album tracks;
    try { tracks=Reader{}.read(bytes); }
    catch (const std::runtime_error&) { tracks=readSolid(file); }
    if (tracks.empty()) throw std::runtime_error("No SPC files in RSN");
    std::stable_sort(tracks.begin(),tracks.end(),[](const auto& a,const auto& b){
        return _wcsicmp(a.name.c_str(),b.name.c_str())<0;
    });
    for (auto& t:tracks) {
        if (std::memcmp(t.data->data(),"SNES-SPC700 Sound File",22))
            throw std::runtime_error("Invalid SPC in RSN");
        // Flatten member names for display and export. No drive prefixes,
        // separators, device paths or alternate streams can reach the writer.
        for (auto& c:t.name) if (c<32 || std::wcschr(L"<>:\"/\\|?*",c)) c=L'_';
        if (t.name.size()>180) t.name=L"track.spc";
    }
    return tracks;
}
}
#endif
