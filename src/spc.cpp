#include "fmspc.hpp"
#include "Snes_Spc.h"
#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <stdexcept>
#include <tuple>

namespace fm {
namespace {
int number(const uint8_t* p, int n) {
    int result = 0;
    for (int i=0; i<n; ++i) {
        if (!p[i] || p[i]==' ') break;
        if (p[i]<'0' || p[i]>'9') return -1;
        result = 10*result + p[i]-'0';
    }
    return result;
}
int little(const uint8_t* p, int n) {
    unsigned val = 0;
    while (n) val = (val<<8) | p[--n];
    return int(val);
}
void metadata(Song& song, const Bytes& b, const Options& opt) {
    const auto* p = b.data();
    int length = 0, fade = -1;
    if (b[0x23]==0x1a) {
        for (int i=46; i<78 && b[i]>=32; ++i) song.title += char(b[i]);
        while (!song.title.empty() && song.title.back()==' ') song.title.pop_back();
        int sec = number(p+169,3);
        fade = number(p+172,5);
        if (sec<0 || (b[170]==0 && b[169]!=0 && b[176]>=32) ||
            (sec==0 && b[170]!=0) || fade<0) {
            sec = little(p+169,3);
            fade = little(p+172,4);
        }
        if (sec>0 && sec<=3600) length = sec*1000;
    }
    // Extended ID666 stores time in units of 1/64000 second.
    if (b.size()>=0x10208 && std::memcmp(p+0x10200,"xid6",4)==0) {
        size_t pos = 0x10208;
        size_t end = std::min(b.size(),pos + unsigned(little(p+0x10204,4)));
        int64_t intro=0, loop=0, tail=0, times=2;
        while (pos+4<=end) {
            int id=b[pos], type=b[pos+1], size=little(p+pos+2,2);
            pos+=4;
            if (!type) {
                if (id==0x35 && size) times=size;
                continue;
            }
            if (pos+size>end) break;
            if (type==4 && size==4) {
                int v=little(p+pos,4);
                if (id==0x30) intro=v;
                if (id==0x31) loop=v;
                if (id==0x32) tail=v;
                if (id==0x33) fade=v/64;
            }
            pos+=(size+3)&~3;
        }
        auto total=(intro+loop*times+tail)/64;
        if (total>0 && total<=3600000) length=int(total);
    }
    if (!length) { length=opt.defaultDuration ? opt.defaultDuration : 120000; fade=5000; song.fallbackLength=!opt.duration; }
    if (fade<0 || fade>60000) fade=0;
    song.duration=opt.duration ? opt.duration : length+fade;
    song.fade=std::min(song.duration,opt.fade>=0 ? opt.fade : opt.duration ? 0 : fade);
}
struct Capture {
    std::vector<short> strike;
    unsigned starts = 0;
    uint64_t energy = 0;
    Note note;
    bool trackEnvelope = false;
    int introSamples = 0;
    void start(const Song& song, int t, int wave, int pitch) {
        note.start=t;
        note.wave=wave;
        auto& w=song.waves[wave];
        int introBytes=(w.loop-w.start)&65535;
        introSamples=introBytes/9*16;
        if (introSamples*4096<=20*32*pitch) introSamples=0;
        trackEnvelope=w.looped && w.kind=="tone" && !(introBytes%9);
    }
    void stabilize() {
        auto& env=note.envelope;
        auto& points=note.points;
        if (env.empty()) return;
        // Keep sampled attacks. Integrate the actual pitch to find the loop
        // even on bent notes, then use the DSP gain only for the steady tail.
        size_t first=0;
        int remaining=introSamples*4096;
        while (remaining>0 && first<points.size())
            remaining-=points[first++].pitch*32*stepMs;
        if ((points.size()-first)*stepMs<120) {
            env.clear();
            return;
        }
        env.resize(points.size());
        // Preserve total power while removing fluctuations due to beating
        // inside the BRR loop. TL changes on a sustained OPM note are steps.
        double signal=0, control=0;
        for (size_t i=first;i<points.size();++i) {
            signal+=points[i].power;
            control+=env[i];
        }
        if (control<=0) {env.clear(); return;}
        double scale=signal/control;
        for (size_t i=0;i<first;++i) env[i]=points[i].power;
        for (size_t i=first;i<env.size();++i) {
            double mix=first ? std::min(1.,(i-first+1)*stepMs/24.) : 1.;
            env[i]=float((1-mix)*points[i].power+mix*env[i]*scale);
        }
    }
    void finish(Song& song, int ch) {
        auto& samples = note.points;
        while (!samples.empty() && samples.back().power<=0) samples.pop_back();
        if (!samples.empty()) {
            stabilize();
            auto& w=song.waves[note.wave];
            ++w.count;
            // Keep one long strike per instrument, including the loop and
            // S-DSP interpolation. Classification is finalized after trace.
            size_t length=std::min(strike.size(),samples.size()*32*stepMs);
            if (length>w.cymbalAudio.size()) {
                w.cymbalAudio.assign(strike.begin(),strike.begin()+length);
                w.cymbalPitch=samples[samples.size()/3].pitch;
            }
            ++song.noteCount;
            song.tracks[ch].push_back(std::move(note));
        }
        strike.clear();
        note=Note{};
    }
};

class Instruments {
    using Key = std::tuple<int,int,int,int,uint64_t>;
    std::map<Key,int> cache;
public:
    int get(Song& song, const uint8_t* ram, int dir, int src, int noise) {
        auto read = [&](int a){return ram[a&65535] + 256*ram[(a+1)&65535];};
        int addr=dir*256 + src*4;
        int start=read(addr), loop=read(addr+2);
        uint64_t hash=14695981039346656037ULL;
        // A driver can replace a BRR sample under the same SRCN and address.
        if (noise<0) {
            for (int i=0; i<4096; ++i) {
                int a=start+9*i;
                for (int j=0; j<9; ++j) hash=(hash ^ ram[(a+j)&65535])*1099511628211ULL;
                if (ram[a&65535]&1) break;
            }
        } else start=loop=src=0;
        Key key{src,start,loop,noise,hash};
        if (auto it=cache.find(key); it!=cache.end()) return it->second;
        if (song.waves.size()>=256)
            throw std::runtime_error("More than 256 different samples (streaming SPC?)");
        int id=int(song.waves.size());
        song.waves.push_back(analyze(ram,src,start,loop,noise));
        song.waves.back().hash=hash;
        cache.emplace(key,id);
        return id;
    }
};
void check(const char* err) { if (err) throw std::runtime_error(err); }
} // anonymous

Song trace(const Bytes& b, const Options& opt) {
    auto spc=std::make_unique<Snes_Spc>();
    check(spc->init());
    check(spc->load_spc(b.data(),long(b.size())));
    spc->clear_echo();
    Song song;
    metadata(song,b,opt);
    Instruments bank;
    std::array<Capture,8> history;
    constexpr int n=32*stepMs;
    short audio[n*2];
    const auto& dsp=spc->trace_dsp();
    auto reg=[&](int addr){return dsp.read(addr);};
    auto vol=[&](int addr){return std::abs(int(int8_t(reg(addr))));};
    for (int t=0; t*stepMs<song.duration; ++t) {
        check(spc->play(2*n,audio));
        for (int ch=0; ch<8; ++ch) {
            auto& c=history[ch];
            const auto& v=dsp.trace_voice(ch);
            auto energy=v.energy-c.energy;
            c.energy=v.energy;
            if (v.starts!=c.starts) {
                c.finish(song,ch);
                c.starts=v.starts;
            }
            if (!energy && v.env_mode==Spc_Dsp::env_release && v.env==0) {
                if (!c.note.points.empty()) c.finish(song,ch);
                continue;
            }
            int a=ch*16;
            int noise=reg(0x3d)&(1<<ch) ? reg(0x6c)&31 : -1;
            int pitch=noise>=0 ? 4096 : (reg(a+2)+256*reg(a+3))&16383;
            auto side=[&](int s) {
                int main=vol(0x0c+16*s);
                int send=(reg(0x4d)&(1<<ch)) ? vol(0x2c+16*s) : 0;
                return vol(a+s)*std::hypot(main,send*0.55)/16384.;
            };
            double l=side(0), r=side(1);
            double volume=(!pitch || reg(0x6c)&64) ? 0. : (l*l+r*r)*0.5;
            double power=double(energy)/n*volume;
            if (c.note.points.empty()) {
                if (power<=0) continue;
                c.start(song,t,bank.get(song,spc->smp_ram(),reg(0x5d),reg(a+4),noise),pitch);
            }
            auto& points=c.note.points;
            if (!pitch) pitch=points.back().pitch;
            int pan=l>r*2.4 ? 1 : r>l*2.4 ? 2 : 3;
            points.push_back({uint16_t(pitch),uint8_t(pan),float(power)});
            const auto& wave=song.waves[c.note.wave];
            constexpr int limit=192*32;
            if (opt.fitMode!=FitMode::Legacy && wave.cymbalAudio.size()<limit &&
                c.strike.size()<limit && (wave.kind=="metal" || wave.kind=="snare" ||
                (wave.kind=="tone" && !wave.looped && wave.periodicity<.87))) {
                for (int j=0;j<n;++j) c.strike.push_back(v.recent[(v.cursor+j)&63]);
            }
            if (c.trackEnvelope) {
                auto& env=c.note.envelope;
                // OPM supplies the release. A second, stepped gain drop just
                // before key-off can itself produce a click.
                bool release=v.env_mode==Spc_Dsp::env_release && !env.empty();
                env.push_back(release ? env.back() : float(volume*v.env*v.env));
            }
        }
    }
    for (int i=0; i<8; ++i) history[i].finish(song,i);
    if (!song.noteCount) throw std::runtime_error("No audible notes in the selected duration");
    if (song.fallbackLength) {
        int end=0;
        for (auto& t:song.tracks) if (!t.empty()) end=std::max(end,t.back().end()*stepMs);
        if (end+2000 < song.duration) {
            song.duration=end+250;
            song.fade=std::clamp(opt.fade,0,song.duration);
        }
    }
    if (song.title.empty()) song.title="FMSPC";
    return song;
}
} // namespace fm
