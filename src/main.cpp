#include "fmspc.hpp"
#include "rsn.hpp"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#endif

namespace {
using namespace fm;
void usage() {
    std::cout << R"(FMSPC 1.12.1  |  SNES SPC -> X68000 MDX + PDX / YM2151 OPM

使い方  FMSPC [オプション] ファイル.spc ... または フォルダ ...
  -o, --out DIR   出力先を指定（既定は実行ファイル横の output）
  --seconds N     フェードを含む総秒数を指定（既定はSPCのタグ）
  --fade N        曲末のフェードアウト秒数を指定
  --fit MODE      auto（全ALG、スラップはYAG01も候補）、search（専用候補なし）、legacy（従来版）
  --pcm MODE      auto（既定、ドラム・掛け声・ヒット候補）、drums、off
                  drums はキック・スネア・タム候補を自動PCM化
  --pcm-hits      auto でオーケストラヒットも PCM 化（既定）
  --no-hits       ヒットの自動PCM化を解除
  --pcm-add LIST  自動判定に加え、指定したサンプル番号もPCM化（例 6,9）
  --pcm-src LIST  指定したサンプル番号だけPCM化（例 35,36）
  --fm-only       全パートをFM化（--pcm off と同じ）
  --bank-only     音色ファイル .opm のみを作成
  --details       音色の解析結果 .csv も作成
  --force         同名の出力ファイルを上書き（既定は連番で保存）
  -h, --help      このヘルプを表示

SPCファイルやフォルダをFMSPC.exeにドロップしても変換できます。
フォルダはサブフォルダ内のSPCも対象になります。
PCMを使う曲では .pdx と .mdx を同じフォルダに置いてください。
)";
}

using Paths=std::vector<fs::path>;
#ifdef _WIN32
Paths picker() {
    std::vector<wchar_t> buf(65536);
    OPENFILENAMEW dialog{};
    dialog.lStructSize=sizeof(dialog);
    dialog.lpstrFile=buf.data();
    dialog.nMaxFile=DWORD(buf.size());
    dialog.lpstrFilter=L"SNES SPC (*.spc;*.rsn)\0*.spc;*.rsn\0\0";
    dialog.lpstrTitle=L"FMSPC  -  変換するSPCを選択（複数選択可）";
    dialog.Flags=OFN_FILEMUSTEXIST|OFN_EXPLORER|OFN_ALLOWMULTISELECT|OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&dialog)) return {};
    wchar_t* next=buf.data()+wcslen(buf.data())+1;
    if (!*next) return {buf.data()};
    Paths paths;
    while (*next) {
        paths.emplace_back(fs::path(buf.data())/next);
        next+=wcslen(next)+1;
    }
    return paths;
}
#endif

Bytes load(const fs::path& input) {
    std::ifstream stream(input,std::ios::binary|std::ios::ate);
    if (!stream) throw std::runtime_error("Cannot read input");
    auto size=stream.tellg();
    if (size<0x10180 || size>16*1024*1024)
        throw std::runtime_error("Expected an uncompressed SPC file (invalid size)");
    Bytes bytes(static_cast<size_t>(size));
    stream.seekg(0);
    if (!stream.read(reinterpret_cast<char*>(bytes.data()),size))
        throw std::runtime_error("Incomplete read");
    return bytes;
}
template<class Container>
void save(const fs::path& file,const Container& contents) {
    std::ofstream f(file,std::ios::binary);
    f.write(reinterpret_cast<const char*>(contents.data()),contents.size());
    f.close();
    if (!f) throw std::runtime_error("Write failed: "+file.u8string());
}
int timeArg(const std::string& s,int low,int high) {
    size_t used=0;
    double ms=1000*std::stod(s,&used);
    if (!std::isfinite(ms) || used!=s.size() || ms<low || ms>high)
        throw std::runtime_error("Invalid duration: "+s);
    return int(std::round(ms));
}
fs::path suffix(fs::path path,const std::string& str) { path+=fs::u8path(str); return path; }
std::string partName(int i,int count) {
    if (count<=1) return ".mdx";
    std::ostringstream s;
    s<<".part"<<std::setw(3)<<std::setfill('0')<<i+1<<".mdx";
    return s.str();
}
std::string folded(const fs::path& path) {
    std::string s=path.u8string();
    for (auto& c:s) c=char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
struct Run {
    fs::path out;
    Options opt;
    std::set<std::string> used;
    Paths playlist;
    int failed=0, completed=0;
    void process(const fs::path& input,const fs::path& name) {
#ifdef _WIN32
        if (folded(input.extension())==".rsn") {
            try {
                if (name.filename()==L"." || name.filename()==L"..")
                    throw std::runtime_error("Invalid RSN album name");
                auto album=readRsn(input);
                int index=0;
                for (auto& track:album) {
                    // A numeric prefix also keeps reserved DOS names and
                    // duplicate member names from colliding on Windows.
                    std::wostringstream label;
                    label<<std::setfill(L'0')<<std::setw(3)<<++index<<L" - "<<track.name;
                    convert(input/track.name,name/fs::path(label.str()).stem(),track.data.get());
                }
            } catch (const std::exception& e) {
                std::cerr<<input.u8string()<<" ... ERROR: "<<e.what()<<'\n';
                ++failed;
            }
            return;
        }
#endif
        convert(input,name);
    }
    void convert(const fs::path& input,const fs::path& name,const Bytes* member=nullptr) {
        std::cout<<input.u8string()<<" ... "<<std::flush;
        try {
            Bytes file;
            if (!member) file=load(input);
            const auto& source=member ? *member:file;
            auto song=trace(source,opt);
            if (song.title=="FMSPC") {
                std::string title=input.stem().u8string();
                if (std::all_of(title.begin(),title.end(),[](unsigned char c){return c>=32 && c<127;}))
                    song.title=title;
            }
            fit(song,opt.fitMode);
            preparePcm(song,source,opt);
            std::vector<Part> parts;
            if (!opt.bankOnly) parts=encode(song);
            int count=int(parts.size());
            auto base=out/name;
            auto occupied=[&](const fs::path& p){
                if (used.count(folded(p))) return true;
                if (opt.force) return false;
                if (fs::exists(suffix(p,".opm")) || (opt.details && fs::exists(suffix(p,".csv"))))
                    return true;
                for (int j=0;j<count;++j)
                    if (fs::exists(suffix(p,partName(j,count)))) return true;
                return false;
            };
            for (int n=2;occupied(base);++n) base=suffix(out/name," ("+std::to_string(n)+")");
            used.insert(folded(base));
            fs::create_directories(base.parent_path());
            if (!song.pdx.empty()) {
                fs::path file=base.parent_path()/(song.pdxName+".pdx");
                if (fs::exists(file)) {
                    std::ifstream f(file,std::ios::binary);
                    if (fs::file_size(file)!=song.pdx.size() ||
                        Bytes(std::istreambuf_iterator<char>(f),{})!=song.pdx)
                        throw std::runtime_error("PDX name collision: "+file.u8string());
                } else save(file,song.pdx);
            }
            save(suffix(base,".opm"),opm(song));
            if (opt.details) save(suffix(base,".csv"),report(song));
            int quality=0;
            for (int j=0;j<count;++j) {
                fs::path file=suffix(base,partName(j,count));
                save(file,parts[j].mdx);
                playlist.push_back(file.lexically_relative(out));
                quality=std::max(quality,parts[j].quality);
            }
            ++completed;
            std::cout<<song.duration/1000.<<" 秒、"<<song.noteCount<<" 音、"
                     <<song.waves.size()<<" 音色";
            if (song.fallbackLength) std::cout<<"（長さタグなし）";
            if (quality) std::cout<<"、変化の間引き "<<quality;
            if (count>1) std::cout<<"、"<<count<<" 分割";
            if (!song.pdx.empty()) {
                std::cout<<"、"<<song.pdxName<<".pdx";
                for (auto& w:song.waves) if (w.slots)
                    std::cout<<"  SRC"<<w.src<<"="<<w.route;
            }
            std::cout<<" -> "<<base.filename().u8string()<<"\n";
        } catch (const std::exception& e) {
            std::cout<<"ERROR: "<<e.what()<<'\n';
            ++failed;
        }
    }
    int run(const Paths& inputs) {
        for (auto& input:inputs) {
            if (!fs::is_directory(input)) { process(input,input.stem()); continue; }
            Paths files;
            auto dir=fs::absolute(input).lexically_normal();
            if (dir.filename().empty() && dir!=dir.root_path()) dir=dir.parent_path();
            for (auto& item:fs::recursive_directory_iterator(dir,fs::directory_options::skip_permission_denied))
                if (item.is_regular_file()) {
                    auto ext=folded(item.path().extension());
                    if (ext==".spc"
#ifdef _WIN32
                        || ext==".rsn"
#endif
                    ) files.push_back(item.path());
                }
            std::sort(files.begin(),files.end());
            if (files.empty()) {std::cerr<<"No SPC files: "<<dir.u8string()<<'\n'; ++failed;}
            for (auto& file:files) {
                auto rel=file.lexically_relative(dir);
                process(file,dir.filename()/rel.parent_path()/rel.stem());
            }
        }
        if (playlist.size()>1) {
            std::string m3u="#EXTM3U\r\n";
            for (auto& p:playlist) m3u+="./"+p.generic_u8string()+"\r\n";
            auto file=out/"FMSPC.m3u8";
            if (!opt.force) for (int n=2;fs::exists(file);++n)
                file=out/("FMSPC ("+std::to_string(n)+").m3u8");
            save(file,m3u);
            std::cout<<"プレイリスト  "<<file.u8string()<<"\n";
        }
        std::cout<<"変換成功 "<<completed<<" 件、失敗 "<<failed<<" 件\n出力先  "<<out.u8string()<<"\n";
        return failed ? 1:0;
    }
};

int execute(const Paths& args,[[maybe_unused]] bool& cancelled) {
    Run run;
    run.out=fs::absolute(args[0]).parent_path()/"output";
    Paths inputs;
    bool flags=true, add=false, manual=false, off=false;
    for (size_t i=1;i<args.size();++i) {
        auto value=[&](){
            if (++i>=args.size()) throw std::runtime_error("Missing option value");
            return args[i];
        };
        auto s=args[i].u8string();
        if (!flags) inputs.push_back(args[i]);
        else if (s=="--") flags=false;
        else if (s=="--help" || s=="-h") {usage(); return 0;}
        else if (s=="--out" || s=="-o") run.out=fs::absolute(value());
        else if (s=="--seconds") run.opt.duration=timeArg(value().u8string(),10,3600000);
        else if (s=="--fade") run.opt.fade=timeArg(value().u8string(),0,3600000);
        else if (s=="--fm-only") {run.opt.pcm=PcmMode::Off; off=true;}
        else if (s=="--pcm-hits") run.opt.pcmHits=true;
        else if (s=="--no-hits") run.opt.pcmHits=false;
        else if (s=="--fit") {
            auto mode=value().u8string();
            if (mode=="auto") run.opt.fitMode=FitMode::Auto;
            else if (mode=="search") run.opt.fitMode=FitMode::Search;
            else if (mode=="legacy") run.opt.fitMode=FitMode::Legacy;
            else throw std::runtime_error("--fit expects auto, search or legacy");
        }
        else if (s=="--pcm") {
            auto mode=value().u8string();
            if (mode=="off") {run.opt.pcm=PcmMode::Off; off=true;}
            else if (mode=="auto") run.opt.pcm=PcmMode::Auto;
            else if (mode=="drums") run.opt.pcm=PcmMode::Drums;
            else throw std::runtime_error("--pcm expects auto, drums or off");
        }
        else if (s=="--pcm-src" || s=="--pcm-add") {
            auto list=value().u8string();
            if (list.empty() || list.back()==',') throw std::runtime_error("Missing SRCN");
            std::istringstream numbers(list);
            std::string token;
            auto& selected=s=="--pcm-src" ? run.opt.pcmSrc : run.opt.pcmAdd;
            if (s=="--pcm-src") {
                manual=true;
                run.opt.pcm=PcmMode::Manual;
                selected.fill(false);
            } else add=true;
            while (std::getline(numbers,token,',')) {
                if (token.empty() || token.size()>3 || token.find_first_not_of("0123456789")!=std::string::npos ||
                    std::stoi(token)>255) throw std::runtime_error("Expected SRCN 0..255");
                selected[std::stoi(token)]=true;
            }
        }
        else if (s=="--bank-only") run.opt.bankOnly=true;
        else if (s=="--details") run.opt.details=true;
        else if (s=="--force") run.opt.force=true;
        else if (s.size() && s[0]=='-') throw std::runtime_error("Unknown option: "+s);
        else inputs.push_back(args[i]);
    }
#ifdef _WIN32
    if (args.size()==1) {
        inputs=picker();
        if (inputs.empty()) {cancelled=true; return 0;}
    }
#endif
    if (add && (manual || off))
        throw std::runtime_error("--pcm-add requires auto or drums mode, without --pcm-src");
    if (inputs.empty()) {usage();return 2;}
    return run.run(inputs);
}
} // anonymous

#ifdef _WIN32
int wmain(int argc,wchar_t** argv) {
    DWORD pids[2];
    bool ownConsole=GetConsoleProcessList(pids,2)==1;
    auto previous=GetConsoleOutputCP();
    SetConsoleOutputCP(CP_UTF8);
#else
int main(int argc,char** argv) {
#endif
    int status=2;
    bool cancelled=false;
    try {
        status=execute(Paths(argv,argv+argc),cancelled);
    } catch (const std::exception& e) {
        std::cerr<<"FMSPC: "<<e.what()<<"\n";
    }
#ifdef _WIN32
    if (ownConsole && !cancelled) {
        std::cout<<"Enter キーで終了します。"<<std::flush;
        std::cin.get();
    }
    if (previous) SetConsoleOutputCP(previous);
#endif
    return status;
}
