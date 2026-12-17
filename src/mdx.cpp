#include "fmspc.hpp"
#include <algorithm>
#include <sstream>
#include <stdexcept>

namespace fm {
namespace {
int tick(double ms) { return int(std::round(ms/tickMs)); }
struct Control {
    int pitch, pan; // 1/64 semitone relative to MDX 0x80
    double level;   // absolute attenuation in TL units
};
struct Event {
    int first, wave;
    std::vector<Control> values;
    int slot=-1;
    double pcmLevel=0;
    bool sustained=false;
    int last() const { return first+int(values.size()); }
};
using Score=std::array<std::vector<Event>,16>;

// Approximate the carrier envelope already being applied inside the YM2151.
// Only the residual level change needs to be encoded on the MDX track.
double envelope(const Operator& op,double age) {
    double attack=6.4*std::exp2((20-op.attack)*.5);
    double level=0;
    if (age<attack*1.5)
        level=std::clamp(3.8*std::pow(2.,3.2*(1-age/attack))-0.8,0.,26.);
    if (op.sl && age>attack*1.5) {
        double ms=130*std::exp2((14-op.decay)*.5);
        double elapsed=age-attack*1.5;
        level+=std::min(op.sl*4.,16*elapsed/ms);
        if (op.sustain && elapsed>ms*op.sl/4)
            level+=16*(elapsed-ms*op.sl/4)/(130*std::exp2((14-op.sustain)*.5));
    }
    return level;
}
Score arrange(const Song& song) {
    Score score;
    std::vector<double> peaks;
    for (int ch=0;ch<8;++ch) {
        auto& track=score[ch];
        for (auto& note:song.tracks[ch]) {
            int first=tick(note.start*stepMs);
            int last=std::max(first+1,tick(note.end()*stepMs));
            if (!track.empty() && first<track.back().last()) {
                auto& prev=track.back();
                if (prev.first==first) track.pop_back();
                else prev.values.resize(first-prev.first);
            }
            auto& w=song.waves[note.wave];
            int n=int(note.points.size());
            std::vector<double> energy(n+1);
            for (int j=0;j<n;++j)
                energy[j+1]=energy[j]+(note.slot<0 ? note.fmPower(j) : note.points[j].power);
            Event event{first,note.wave,{}};
            event.values.reserve(last-first);
            event.slot=note.slot;
            if (note.slot>=0) {
                // Compare 10 ms peak RMS with the isolated, normalized ADPCM.
                // The PCM8 mixer halves the samples before adding the YM2151.
                double maxPower=0;
                for (int j=1;j<=n;++j)
                    maxPower=std::max(maxPower,energy[j]-energy[std::max(0,j-5)]);
                double rms=std::sqrt(maxPower/5);
                if (song.fade)
                    rms*=std::clamp((song.duration-(first+.5)*tickMs)/song.fade,0.,1.);
                event.pcmLevel=tl(std::max(1e-8,2*3950*rms/song.slotRms.at(note.slot)));
            }
            // Smooth the wash between hits. Preserve fast attacks and let
            // the OPM release take over at key-off without a final TL step.
            bool metal=w.kind=="metal" && note.slot<0;
            double ring=0;
            double halfLife=w.patch.mainCarrier().release>=8 ? 21.:85.;
            double ringDecay=metal ? std::exp2(-tickMs/halfLife) : 0;
            double peak=128;
            for (int k=first;k<last;++k) {
                double age=(k-first+.5)*tickMs;
                int j=std::min(n-1,int(age/stepMs));
                auto& pt=note.points[j];
                double hz=w.root*pt.pitch/4096.;
                if (metal) hz=std::clamp(hz,90.,260.);
                if (w.kind=="kick") hz*=1+.8*std::exp(-age/12.);
                // The ensemble's attack settles slightly below its final pitch.
                if (w.kind=="hit" && note.slot<0)
                    hz*=1-.02*std::max(0.,1-age/85.);
                // MUL=0 is half rate. Preserve the measured frequency for
                // envelope analysis and transpose only the OPM key.
                int pitch=std::clamp(int(std::round(64*(midi(hz)+w.patch.keyShift-mdxZero))),0,95*64+63);
                int radius=std::clamp(int(700/hz),3,14);
                int lo=std::max(0,j-radius), hi=std::min(n,j+radius+1);
                double rms=std::sqrt((energy[hi]-energy[lo])/(hi-lo));
                if (metal) {
                    ring=std::max(rms,ring*ringDecay);
                    rms=ring;
                }
                if (pt.pan!=3) rms*=1.41421356;
                if (song.fade)
                    rms*=std::clamp((song.duration-(k+.5)*tickMs)/song.fade,0.,1.);
                double level=tl(std::max(.00001,rms))+w.patch.trim;
                peak=std::min(peak,level-w.patch.trim);
                level-=envelope(w.patch.mainCarrier(),age);
                event.values.push_back({pitch,pt.pan,level});
            }
            // The model of the OPM attack is approximate. Avoid boosting a
            // sustained note for just one tick and then cutting it abruptly.
            event.sustained=note.slot<0 && w.kind=="tone" && w.looped && n*stepMs>=120;
            if (event.sustained) {
                // The BRR attack may start with silence. Let the OPM attack
                // shape the first few ticks instead of correcting it twice.
                auto& v=event.values;
                int settle=std::clamp(int(6.4*std::exp2((20-w.patch.mainCarrier().attack)*.5)/tickMs),2,8);
                for (int i=0;i<settle;++i) v[i].level=v[settle].level;
                // Smooth residual changes over ~40 ms, within this note only.
                std::vector<double> sum(v.size()+1);
                for (int i=0;i<int(v.size());++i) sum[i+1]=sum[i]+v[i].level;
                for (int i=0;i<int(v.size());++i) {
                    int a=std::max(0,i-4), b=std::min(int(v.size()),i+5);
                    v[i].level=(sum[b]-sum[a])/(b-a);
                }
            } else if (note.slot<0 && !note.envelope.empty()) {
                for (int i=std::min(4,int(event.values.size())-1);i>0;--i) {
                    auto& level=event.values[i-1].level;
                    level=std::max(level,event.values[i].level-1.);
                }
            }
            peaks.push_back(peak);
            track.push_back(std::move(event));
        }
    }
    std::sort(peaks.begin(),peaks.end());
    double offset=1-peaks[peaks.size()/100];
    int next=8;
    for (int ch=0;ch<8;++ch) {
        auto& track=score[ch];
        for (auto& event:track) {
            if (event.slot>=0) {
                event.pcmLevel+=offset;
                score[next].push_back(std::move(event));
            } else for (auto& c:event.values)
                c.level=std::clamp(c.level+offset,0.,110.);
        }
        track.erase(std::remove_if(track.begin(),track.end(),
            [](const Event& e){return e.slot>=0;}),track.end());
        if (!score[next].empty()) ++next;
    }
    // PCM8 sums all channels into a single bus. Budget the simultaneous
    // normalized peaks, leaving some headroom for the FM channels.
    if (next>9) {
        std::vector<double> changes(tick(song.duration)+4);
        for (int ch=8;ch<next;++ch) for (auto& e:score[ch]) {
            e.pcmLevel=std::max(0.,e.pcmLevel);
            double peak=14400*gain(e.pcmLevel);
            changes.at(e.first)+=peak;
            changes.at(e.last())-=peak;
        }
        double sum=0,peak=0;
        for (double delta:changes) {sum+=delta; peak=std::max(peak,sum);}
        if (peak>21800) {
            double trim=tl(21800/peak);
            for (int ch=8;ch<next;++ch) for (auto& e:score[ch]) e.pcmLevel+=trim;
        }
    }
    return score;
}

void word(Bytes& b,int v) { b.push_back(uint8_t(v>>8)); b.push_back(uint8_t(v)); }
void voice(Bytes& b,const Patch& p,int id) {
    b.push_back(uint8_t(id));
    b.push_back(uint8_t(p.feedback*8+p.algorithm));
    b.push_back(15);
    for (auto& op:p.op) b.push_back(uint8_t(op.dt1*16+op.mul));
    for (auto& op:p.op) b.push_back(uint8_t(op.level));
    for (auto& op:p.op) b.push_back(uint8_t(op.keyScale*64+op.attack));
    for (auto& op:p.op) b.push_back(uint8_t(op.decay));
    for (auto& op:p.op) b.push_back(uint8_t(op.dt2*64+op.sustain));
    for (auto& op:p.op) b.push_back(uint8_t(op.sl*16+op.release));
}

struct Tolerance { int pitch; double level; };
constexpr Tolerance limits[]={{3,2.5},{5,3.8},{7,5.2},{10,7.0},{14,9.0}};
class Writer {
    Bytes bytes;
    int voice=-1,pan=3,level=-1,detune=0;
    void set(uint8_t cmd,int& prev,int val) {
        if (prev!=val) {
            bytes.push_back(cmd);
            bytes.push_back(uint8_t(val));
            prev=val;
        }
    }
    void rest(int count) {
        while (count>0) {
            int n=std::min(128,count);
            bytes.push_back(uint8_t(n-1));
            count-=n;
        }
    }
    void sound(const Event& e,int begin,int end,Tolerance tol) {
        if (e.slot>=0) {
            int volume=std::clamp(int(std::round(127*gain(e.pcmLevel))),0,127);
            set(0xfb,level,255-volume);
            for (int remaining=end-begin;remaining>0;remaining-=256) {
                if (remaining>256) bytes.push_back(0xf7);
                bytes.push_back(uint8_t(0x80+e.slot));
                bytes.push_back(uint8_t(std::min(remaining,256)-1));
            }
            return;
        }
        set(0xfd,voice,e.wave);
        // Merge stationary spans, retaining retriggers as separate events.
        // F7 ties only the NEXT note to its successor.
        for (int i=begin;i<end;) {
            auto& x=e.values[i];
            int low=x.pitch, high=low, j=i;
            double quiet=x.level, loud=quiet, pitch=0, volume=0;
            while (j<end && j-i<256) {
                auto& c=e.values[j];
                low=std::min(low,c.pitch); high=std::max(high,c.pitch);
                quiet=std::max(quiet,c.level); loud=std::min(loud,c.level);
                if (high-low>tol.pitch || quiet-loud>tol.level || c.pan!=x.pan) break;
                pitch+=c.pitch;
                volume+=c.level;
                ++j;
            }
            int len=j-i;
            int target=128+int(std::round(volume/len));
            // Span tolerance bounds variation *inside* a span, not the
            // difference between two adjacent means. Ramp across ties.
            if (e.sustained && i>begin) {
                int step=level<142 ? 1 : level<152 ? 2 : 4;
                if (std::abs(target-level)>step) {
                    target=std::clamp(target,level-step,level+step);
                    // Keep as much of the span as the new level represents.
                    // Never average pitch across ticks deferred to the next tie.
                    int stop=j;
                    j=i+1;
                    pitch=x.pitch;
                    while (j<stop && std::abs(e.values[j].level-(target-128))<=tol.level*.5) {
                        pitch+=e.values[j].pitch;
                        ++j;
                    }
                    len=j-i;
                }
            }
            int key=int(std::round(pitch/len));
            int note=std::min(95,(key+32)/64);
            int shift=key-note*64;
            set(0xfc,pan,x.pan);
            set(0xfb,level,target);
            if (detune!=shift) {
                detune=shift;
                bytes.push_back(0xf3);
                word(bytes,shift&65535);
            }
            if (j<end) bytes.push_back(0xf7);
            bytes.push_back(uint8_t(0x80+note));
            bytes.push_back(uint8_t(len-1));
            i=j;
        }
    }
public:
    Bytes run(const std::vector<Event>& track,int ch,bool pcm8,int first,int last,Tolerance tol) {
        if (!ch) {
            if (pcm8) bytes.push_back(0xe8);
            bytes.push_back(0xff); bytes.push_back(235);
        }
        if (ch>=8) {
            if (track.empty()) return {0xf1,0};
            bytes.push_back(0xed); bytes.push_back(4);
        }
        int pos=first;
        for (auto& e:track) {
            if (e.last()<=first) continue;
            if (e.first>=last) break;
            int from=std::max(e.first,first), to=std::min(e.last(),last);
            rest(from-pos);
            sound(e,from-e.first,to-e.first,tol);
            pos=to;
        }
        rest(last-pos);
        bytes.push_back(0xf1); bytes.push_back(0);
        return std::move(bytes);
    }
};

void buildParts(std::vector<Part>& parts,const Score& score,const Song& song,int first,int last) {
    const int channels=score[9].empty() ? 9:16;
    if ((last-first)*tickMs<=1150000) {
        for (int quality=0;quality<int(std::size(limits));++quality) {
            Bytes data((channels+1)*2);
            auto offset=[&](int pos) {
                data[pos]=uint8_t(data.size()>>8);
                data[pos+1]=uint8_t(data.size());
            };
            for (int ch=0;ch<channels;++ch) {
                offset(2+2*ch);
                Bytes tr=Writer{}.run(score[ch],ch,channels==16,first,last,limits[quality]);
                data.insert(data.end(),tr.begin(),tr.end());
                if (data.size()>65535) break;
            }
            if (data.size()+27*song.waves.size()>65535) continue;
            offset(0);
            for (size_t j=0;j<song.waves.size();++j) voice(data,song.waves[j].patch,int(j));
            Bytes mdx(song.title.begin(),song.title.end());
            mdx.insert(mdx.end(),{13,10,26});
            mdx.insert(mdx.end(),song.pdxName.begin(),song.pdxName.end());
            mdx.push_back(0);
            mdx.insert(mdx.end(),data.begin(),data.end());
            parts.push_back({std::move(mdx),first,last,quality});
            return;
        }
    }
    // Neither wrap a 16-bit offset nor truncate the remaining music.
    int mid=(first+last)/2;
    if (mid==first) throw std::runtime_error("MDX part is too large");
    // Prefer a boundary between strikes to avoid restarting a PDX sample.
    for (int d=0;d<500 && d<(last-first)/4;++d) {
        int candidate=mid+((d&1) ? -1:1)*((d+1)/2);
        bool busy=false;
        for (int ch=8;ch<channels && !busy;++ch)
            for (auto& e:score[ch]) if (e.first<candidate && e.last()>candidate) {
                busy=true; break;
            }
        if (!busy) {mid=candidate; break;}
    }
    buildParts(parts,score,song,first,mid);
    buildParts(parts,score,song,mid,last);
}
} // anonymous

// Private player/cache stream. A zero voice offset followed by FM32
// distinguishes the wide table from the 16-bit MDX file format.
Bytes encodeDirect(const Song& song) {
    auto score=arrange(song);
    const int channels=score[9].empty() ? 9:16;
    int last=std::max(1,tick(song.duration));
    Bytes data(song.title.begin(),song.title.end());
    data.insert(data.end(),{13,10,26});
    data.insert(data.end(),song.pdxName.begin(),song.pdxName.end());
    data.insert(data.end(),{0,0,0,'F','M','3','2'});
    size_t base=data.size();
    data.resize(base+4*(channels+1));
    auto offset=[&](int index) {
        if (data.size()>INT32_MAX) throw std::runtime_error("Player stream too large");
        uint32_t value=uint32_t(data.size()-base);
        for (int i=0;i<4;++i) data[base+4*index+i]=uint8_t(value>>(24-8*i));
    };
    for (int ch=0;ch<channels;++ch) {
        offset(ch+1);
        auto tr=Writer{}.run(score[ch],ch,channels==16,0,last,limits[0]);
        data.insert(data.end(),tr.begin(),tr.end());
    }
    offset(0);
    for (size_t j=0;j<song.waves.size();++j) voice(data,song.waves[j].patch,int(j));
    return data;
}

std::vector<Part> encode(const Song& song) {
    auto score=arrange(song);
    std::vector<Part> out;
    buildParts(out,score,song,0,std::max(1,tick(song.duration)));
    return out;
}

std::string opm(const Song& song) {
    std::ostringstream s;
    s<<"// FMSPC - YM2151\r\n// LFO: LFRQ AMD PMD WF NFRQ\r\n"
       "// CH: PAN FL CON AMS PMS SLOT NE\r\n"
       "// OP: AR D1R D2R RR D1L TL KS MUL DT1 DT2 AMS-EN\r\n";
    for (size_t id=0; id<song.waves.size(); ++id) {
        auto& w=song.waves[id];
        auto& p=w.patch;
        s<<"\r\n@: "<<id<<" SRC"<<w.src<<" "<<w.kind<<"\r\n"
         <<"LFO: 0 0 0 0 0\r\nCH: 192 "<<p.feedback<<' '<<p.algorithm<<" 0 0 120 0\r\n";
        const char* name[]={"M1","M2","C1","C2"};
        for (int j:{0,2,1,3}) {
            auto& op=p.op[j];
            s<<name[j]<<": "<<op.attack<<' '<<op.decay<<' '<<op.sustain<<' '
             <<op.release<<' '<<op.sl<<' '<<op.level<<' '<<op.keyScale<<' '<<op.mul<<' '<<op.dt1
             <<' '<<op.dt2<<" 0\r\n";
        }
    }
    return s.str();
}
} // namespace fm
