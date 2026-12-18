#include "fmspc.hpp"
#include "Snes_Spc.h"
#include <algorithm>
#include <iomanip>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>

namespace fm {
namespace {
constexpr int outputHz=15600; // rate 4 in mdxmini
constexpr int groupSize=96;
constexpr int framesPerStep=32*stepMs;
static_assert(framesPerStep==64);

struct Example {
    const Note* note;
    int channel;
    std::vector<short> audio;
};

int pitchKey(const Note& n) {
    return int(std::round(96*std::log2(n.points[n.points.size()/3].pitch/4096.)));
}
struct Pattern {
    std::set<int> keys;
    int hits=0, longest=0, highest=0, lowest=16384;
    double total=0, early=0, middle=0, late=0;
    void add(const Note& n) {
        ++hits;
        keys.insert(int(std::round(pitchKey(n)/8.)));
        highest=std::max(highest,int(n.points[n.points.size()/3].pitch));
        lowest=std::min(lowest,int(n.points[n.points.size()/3].pitch));
        longest=std::max(longest,int(n.points.size())*stepMs);
        for (size_t j=0;j<n.points.size();++j) {
            double e=n.points[j].power;
            total+=e;
            if (j*stepMs<40) early+=e;
            else if (j*stepMs<120) middle+=e;
            else late+=e;
        }
    }
};

constexpr uint64_t ffvCall=0x599ac4fb8af9affdULL;
// Spoken clips can be noisy or contain a looped last syllable. Keep the
// ordinary FM analysis for modes that don't use their sampled audio.
bool spokenClip(uint64_t hash) {
    switch (hash) {
    case 0xdcc1c61ecb586812ULL: // Goemon 2
    case 0x8f38f8a73f48aae9ULL:
    case 0xca5548f079d4cbd8ULL: // Jikkyou Oshaberi Parodius
    case 0xd68e41246bb0a558ULL:
        return true;
    default: return false;
    }
}
std::string choose(const Options& opt,const Wave& w,const Pattern& p) {
    if (opt.pcm==PcmMode::Manual) return opt.pcmSrc[w.src] ? "PCM-manual" : "FM";
    if (w.noise>=0) return "FM";
    // Slightly detuned stereo echoes can straddle a semitone boundary.
    // Preserve individual playback pitches, never merge the echo voices.
    if (spokenClip(w.hash) && p.hits && p.highest<=p.lowest*1.04)
        return opt.pcm==PcmMode::Auto ? "PCM-voice" : "FM";
    if (w.kind=="hit") return opt.pcm==PcmMode::Auto && opt.pcmHits ? "PCM-hit" : "FM";
    if (w.kind=="voice") {
        // Even a known voice sample may be used as a pitched instrument.
        // Do not let it fall through to percussion selection in that case.
        if (p.keys.size()!=1) return "FM";
        return opt.pcm==PcmMode::Auto ? (w.hash==ffvCall?"PCM-voice":"PCM-voice?") : "FM";
    }

    if (!p.hits || p.longest>1100) return "FM";
    // A sampled tom's downward pitch sweep can obscure its periodicity.
    // Keep the strike and low resonance together even across a wider fill.
    if (w.kind=="snare" && !w.looped && w.periodicity>.45 &&
        w.brightness<.4 && w.onset>1.6*w.brightness && p.longest<=450 &&
        p.early>.5*p.total && p.late<.1*p.total && p.keys.size()<=12)
        return "PCM-tom";
    if (p.keys.size()>8) return "FM";
    // Gated snares can peak later than a kick. Accept those whose body
    // still decays quickly, without routing sustained noise to PCM.
    if (w.kind=="kick" || w.kind=="snare") {
        if (p.early>=.32*p.total || (p.early>=.21*p.total && p.late<=.4*p.total))
            return "PCM-"+w.kind;
        return "FM";
    }
    if (w.kind=="tone" && p.keys.size()==1 && p.hits>=8 &&
        w.root<160 && w.brightness<.18 && w.onset>.4 && p.early>.42*p.total)
        return "PCM-kick";
    // Toms often have a clean, looped tail. Look for a much brighter
    // strike, rapid decay and a low register at the actual playback pitch.
    if (w.kind=="tone" && p.longest<=700 && p.hits>=2 &&
        w.brightness<.20 && w.onset>=std::max(.13,2*w.brightness) &&
        p.early>=.35*p.total && p.late<=.25*p.total) {
        double hz=w.root*p.highest/4096.;
        if (w.root<=160 && hz<=110) return "PCM-kick";
        if (hz<=350) return "PCM-tom";
    }
    return "FM";
}

// One representative strike per pitch. Re-run only to the end of the last
// selected strike, keeping isolated audio instead of a full eight-channel dump.
void capture(const Bytes& b,std::vector<Example>& examples) {
    auto spc=std::make_unique<Snes_Spc>();
    if (auto err=spc->init()) throw std::runtime_error(err);
    if (auto err=spc->load_spc(b.data(),long(b.size()))) throw std::runtime_error(err);
    spc->clear_echo();
    std::vector<Example*> pending;
    for (auto& x:examples) pending.push_back(&x);
    std::sort(pending.begin(),pending.end(),[](auto a,auto b){return a->note->start>b->note->start;});
    std::array<Example*,8> active{};
    int remain=int(examples.size());
    short mix[framesPerStep*2];
    for (int t=0;remain;++t) {
        if (auto err=spc->play(2*framesPerStep,mix)) throw std::runtime_error(err);
        while (!pending.empty() && pending.back()->note->start==t) {
            auto x=pending.back();
            active[x->channel]=x;
            pending.pop_back();
        }
        for (int ch=0;ch<8;++ch) if (auto x=active[ch]) {
            const auto& v=spc->trace_dsp().trace_voice(ch);
            for (int j=0;j<framesPerStep;++j)
                x->audio.push_back(v.recent[(v.cursor+j)&63]);
            if (t+1==x->note->end()) {
                active[ch]=nullptr;
                --remain;
            }
        }
    }
}

std::vector<double> resample(const std::vector<short>& source) {
    // Low-pass before converting the S-DSP's 32 kHz output to ADPCM rate 4.
    constexpr int radius=16;
    constexpr double cutoff=.94*outputHz/32000.;
    int count=int(std::round(source.size()*outputHz/32000.));
    std::vector<double> out(count);
    for (int i=0;i<count;++i) {
        double at=i*32000./outputHz;
        double value=0,weight=0;
        for (int j=int(at)-radius+1;j<=int(at)+radius;++j) {
            if (j<0 || j>=int(source.size())) continue;
            double d=at-j;
            double k=std::abs(d)<1e-8 ? cutoff : std::sin(pi*cutoff*d)/(pi*d);
            k*=.5+.5*std::cos(pi*d/radius);
            value+=k*source[j]; weight+=k;
        }
        out[i]=value/weight*std::min(1.,(count-1-i)/48.);
    }
    return out;
}

// X68000 4-bit ADPCM. The predictor and step index restart at every entry.
// Choose each nibble by simulating all 16 possible decoder updates.
struct Adpcm {
    int value=0, index=0;
    int push(int target) {
        static constexpr int steps[]={
            16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,
            80,88,97,107,118,130,143,157,173,190,209,230,253,279,
            307,337,371,408,449,494,544,598,658,724,796,876,963,
            1060,1166,1282,1411,1552};
        static constexpr int delta[]={-1,-1,-1,-1,2,4,6,8};
        int best=0,error=10000,next=value;
        for (int code=0;code<16;++code) {
            int diff=((2*(code&7)+1)*steps[index])>>3;
            int prediction=std::clamp(value+((code&8)?-diff:diff),-1024,1023);
            int cost=std::abs(target-prediction);
            if (cost<error) {error=cost; best=code; next=prediction;}
        }
        value=next;
        index=std::clamp(index+delta[best&7],0,48);
        return best;
    }
};
void put32(Bytes& data,int at,size_t v) {
    for (int j=0;j<4;++j) data[at+j]=uint8_t(v>>(24-8*j));
}
void writeSample(Song& s,const std::vector<short>& audio) {
    auto data=resample(audio);
    double peak=1;
    for (double v:data) peak=std::max(peak,std::abs(v));
    // Even byte lengths are also accepted by PDX loaders that inspect PCM16.
    data.resize((data.size()+3)&~size_t(3));
    int slot=int(s.slotRms.size());
    size_t start=s.pdx.size();
    put32(s.pdx,slot*8,start);
    put32(s.pdx,slot*8+4,data.size()/2);
    Adpcm state;
    int byte=0;
    double energy=0,maxEnergy=0;
    constexpr int window=outputHz/100;
    double ring[window]={};
    for (size_t j=0;j<data.size();++j) {
        int code=state.push(int(std::round(data[j]*900/peak)));
        if (j&1) s.pdx.push_back(uint8_t(byte|(code<<4)));
        else byte=code;
        double amplitude=state.value*32.;
        energy+=amplitude*amplitude-ring[j%window];
        ring[j%window]=amplitude*amplitude;
        maxEnergy=std::max(maxEnergy,energy);
    }
    s.slotRms.push_back(std::sqrt(maxEnergy/window));
}
} // anonymous

bool usedAsVoice(const Song& song,int id) {
    auto& w=song.waves[id];
    if (w.looped || w.noise>=0 || w.root<=0) return false;
    if (w.hash==ffvCall) return true;
    if (w.count>12 || w.periodicity<=.24 || w.periodicity>=.8 ||
        w.brightness<=.12 || w.brightness>=.68) return false;
    Pattern p;
    for (auto& track:song.tracks) for (auto& n:track) if (n.wave==id) p.add(n);
    return p.longest>=140 && p.longest<=1100 && p.early<.2*p.total
        && p.middle>.25*p.total && p.late>.16*p.total;
}

bool usedAsCymbal(const Song& song,int id) {
    // A crash can have low end under the initial impact, but builds into
    // a long wash rather than delivering most of its energy up front.
    const auto& w=song.waves[id];
    if (!w.looped || w.brightness<=.87) return false;
    Pattern p;
    for (auto& track:song.tracks) for (auto& n:track) if (n.wave==id) p.add(n);
    return p.early<.20*p.total && p.late>.45*p.total;
}

void preparePcm(Song& song,const Bytes& b,const Options& opt,IsolatedSamples* raw) {
    IsolatedSamples local;
    auto& samples=raw ? *raw:local;
    capturePcm(song,b,opt,samples);
    encodePdx(song,samples);
}

void capturePcm(Song& song,const Bytes& b,const Options& opt,IsolatedSamples& raw) {
    raw.clear();
    if (opt.bankOnly || opt.pcm==PcmMode::Off) return;
    struct Selection {
        int id;
        std::string route;
        std::map<int,Example> pitches;
    };
    std::vector<Selection> selected;
    bool added=false;
    for (int id=0;id<int(song.waves.size());++id) {
        auto& w=song.waves[id];
        Pattern stats;
        std::map<int,Example> pitches;
        for (int ch=0;ch<8;++ch) for (auto& n:song.tracks[ch]) if (n.wave==id) {
            stats.add(n);
            auto& best=pitches[pitchKey(n)];
            if (!best.note || n.points.size()>best.note->points.size()) best={&n,ch,{}};
        }
        std::string route=choose(opt,w,stats);
        if (opt.pcmAdd[w.src] && w.noise<0 && stats.hits) {
            added=true;
            if (route=="FM") route="PCM-added";
        }
        if (route=="FM") continue;
        if (stats.longest>4000) {
            if (opt.pcm==PcmMode::Manual || opt.pcmAdd[w.src])
                throw std::runtime_error("PCM limit: 4 seconds per strike");
            continue;
        }
        selected.push_back({id,route,std::move(pitches)});
    }
    if (!added && std::any_of(opt.pcmAdd.begin(),opt.pcmAdd.end(),[](bool v){return v;}))
        throw std::runtime_error("No additional SRCN was active in the selected duration");
    // Reserve the existing drum and voice entries before adding pitched hits.
    std::stable_partition(selected.begin(),selected.end(),[](const Selection& s){
        return s.route!="PCM-hit" && s.route!="PCM-added";
    });
    std::vector<Example> examples;
    for (auto& [id,route,pitches]:selected) {
        auto& w=song.waves[id];
        if (examples.size()+pitches.size()>groupSize) {
            if (opt.pcm==PcmMode::Manual || opt.pcmAdd[w.src])
                throw std::runtime_error("PCM limit: 96 pitches per bank");
            continue;
        }
        w.route=route;
        w.firstSlot=int(examples.size());
        w.slots=int(pitches.size());
        std::map<int,int> indices;
        for (auto& [pitch,example]:pitches) {
            indices[pitch]=int(examples.size());
            examples.push_back(std::move(example));
        }
        for (auto& tr:song.tracks) for (auto& n:tr)
            if (n.wave==id) n.slot=indices.at(pitchKey(n));
    }
    if (examples.empty()) {
        if (opt.pcm==PcmMode::Manual)
            throw std::runtime_error("No specified SRCN was active in the selected duration");
        return;
    }
    capture(b,examples);
    for (auto& x:examples) raw.push_back(std::move(x.audio));
}

void encodePdx(Song& song,const IsolatedSamples& raw) {
    if (raw.empty()) return;
    song.pdx.assign(groupSize*8,0);
    song.slotRms.clear();
    for (auto& x:raw) writeSample(song,x);
    // Short ASCII names work with legacy Shift-JIS MDX readers, even for
    // Japanese input paths. Identical PDX contents may share a bank.
    uint32_t hash=2166136261u;
    for (uint8_t byte:song.pdx) hash=(hash^byte)*16777619u;
    std::ostringstream name;
    name<<std::hex<<std::uppercase<<std::setfill('0')<<std::setw(8)<<hash;
    song.pdxName=name.str();
}
} // namespace fm
