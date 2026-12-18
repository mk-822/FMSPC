#include "fmspc.hpp"
#include "fft.hpp"
#include <algorithm>
#include <numeric>
#include <sstream>
#include <iomanip>
#include <atomic>
#include <future>
#include <thread>

namespace fm {
namespace {
using Samples=std::vector<double>;

// Decode the BRR stream in the current SPC RAM, including predictor history
// across the loop. All reads wrap at the end of the 16-bit address space.
Samples decode(const uint8_t* ram, Wave& w) {
    Samples out;
    int addr=w.start, prev=0, older=0;
    while (out.size()<65536) {
        int h=ram[addr], range=h>>4;
        for (int j=0; j<16; ++j) {
            int v=(ram[(addr+1+j/2)&65535] >> ((j&1)?0:4)) & 15;
            if (v>=8) v-=16;
            int x=range<=12 ? (v*(1<<range))>>1 : (v<0 ? -2048 : 0);
            int half=older>>1;
            switch ((h>>2)&3) {
            case 1: x+=(prev>>1)+((-prev)>>5); break;
            case 2: x+=prev-half+(half>>4)+((-3*prev)>>6); break;
            case 3: x+=prev-half+((-13*prev)>>7)+((3*half)>>4); break;
            }
            older=prev;
            prev=int16_t(std::clamp(x,-32768,32767)*2);
            out.push_back(prev);
        }
        addr=(addr+9)&65535;
        if (h&1) {
            if (!(h&2)) break;
            w.looped=true;
            if (out.size()>=16000) break;
            addr=w.loop;
        }
    }
    return out;
}

double norm(const Spectrum& a) {
    return std::sqrt(std::inner_product(a.begin(),a.end(),a.begin(),0.));
}
void normalize(Spectrum& a) {
    double s=std::max(norm(a),1e-10);
    for (auto& v:a) v/=s;
}
// Discrete Fourier projections at the measured (fractional) harmonics.
template<size_t N=harmonics>
std::array<double,N> project(Samples& a,double root,int first=1) {
    int len=int(a.size());
    for (int i=0;i<len;++i) a[i]*=0.5-0.5*std::cos(2*pi*i/(len-1));
    std::array<double,N> out{};
    for (int h=first; h<first+int(N) && h*root<16000; ++h) {
        double phase=2*pi*h*root/32000;
        double ca=std::cos(phase), sa=std::sin(phase);
        double c=1,s=0,re=0,im=0;
        for (double v:a) {
            re+=v*c; im+=v*s;
            double next=c*ca-s*sa;
            s=s*ca+c*sa; c=next;
        }
        out[h-first]=std::hypot(re,im);
    }
    return out;
}
struct Frame {
    double root=0, confidence=0, brightness=0, rms=0;
    int third=0, detune=0;
    Spectrum spectrum{};
};
Frame measure(const Samples& in, int begin, int len) {
    Frame f;
    len=std::min(len,int(in.size())-begin);
    if (len<16) return f;
    Samples a(in.begin()+begin,in.begin()+begin+len);
    double mean=std::accumulate(a.begin(),a.end(),0.)/len;
    double e=0, diff=0;
    for (int i=0; i<len; ++i) {
        a[i]-=mean;
        e+=a[i]*a[i];
        if (i) diff+=(a[i]-a[i-1])*(a[i]-a[i-1]);
    }
    if (e<1) return f;
    f.rms=std::sqrt(e/len);
    f.brightness=std::sqrt(diff/e);
    // Normalize by the energy of the overlapping sections. Prefer the first
    // near-equal maximum to avoid choosing a multiple of the true period.
    int maxLag=std::min(1200,len/3);
    Samples corr(maxLag+1);
    double left=e, right=e;
    for (int lag=1; lag<=maxLag; ++lag) {
        left-=a[len-lag]*a[len-lag];
        right-=a[lag-1]*a[lag-1];
        double dot=std::inner_product(a.begin()+lag,a.end(),a.begin(),0.);
        corr[lag]=2*dot/std::max(left+right,1.);
    }
    double best=0, valley=1;
    int lag=0;
    for (int i=4; i<maxLag; i++) {
        valley=std::min(valley,corr[i-1]);
        // A little high frequency noise on a slowly varying drum can create
        // an early local peak while the main waveform is still near phase 0.
        if (corr[i]-valley<.35 || corr[i]<corr[i-1] || corr[i]<corr[i+1]) continue;
        double score=corr[i]-.035*std::log2(i/4.);
        if (score>best) {lag=i; best=score;}
    }
    if (!lag) return f;
    double d=corr[lag-1]-2*corr[lag]+corr[lag+1];
    double delta=d==0 ? 0 : .5*(corr[lag-1]-corr[lag+1])/d;
    f.root=32000/(lag+delta);
    f.confidence=corr[lag];
    f.spectrum=project(a,f.root);
    double coherent=std::sqrt(8.)*norm(f.spectrum)/(len*f.rms);
    f.confidence*=std::clamp(coherent*2,0.,1.);
    normalize(f.spectrum);
    return f;
}

// Bell-like samples can have loud inharmonic partials. A lag that aligns
// several partials can miss the actual note. Only rescue a dominant line
// that persists from the attack through the loop.
Frame dominantLoopTone(const Samples& x,int first) {
    constexpr int size=4096;
    Frame result;
    if (int(x.size())-first<2*size) return {};
    for (int start:{first,int(x.size())-size}) {
        std::array<std::complex<double>,size> bins;
        for (int i=0;i<size;++i)
            bins[i]=x[start+i]*(.5-.5*std::cos(2*pi*i/(size-1)));
        fft(bins.data(),size);
        double total=0;
        int peak=1;
        for (int i=1;i<size/2;++i) {
            total+=std::norm(bins[i]);
            if (std::norm(bins[i])>std::norm(bins[peak])) peak=i;
        }
        if (total<1) return {};
        // Three-bin frequency interpolation for a Hann window.
        auto line=[&](int i) {
            double l=std::abs(bins[i-1]), c=std::abs(bins[i]), r=std::abs(bins[i+1]);
            return std::pair{(i+2*(r-l)/(l+2*c+r))*32000./size,(l*l+c*c+r*r)/total};
        };
        auto [hz,power]=line(peak);
        if (hz<150 || hz>=3000) return {};
        // Two notes recorded together a third apart can have poor lag
        // correlation. Preserve both peaks on a virtual 4:5 or 5:6 grid.
        int third=0;
        if (hz>=600 && power>=.40) {
            for (int h:{5,6}) {
                int center=int(std::round(hz*(h-1)/h*size/32000));
                int span=std::max(2,int(std::ceil(center*.018)));
                int i=center;
                for (int k=center-span;k<=center+span;++k)
                    if (std::norm(bins[k])>std::norm(bins[i])) i=k;
                if (std::norm(bins[i])<=std::max(std::norm(bins[i-1]),std::norm(bins[i+1]))) continue;
                auto [low,energy]=line(i);
                if (energy<.06 || power+energy<.72 || std::abs(low*h/(hz*(h-1))-1)>.016) continue;
                double offset=low*h/(hz*(h-1))-1;
                third=h;
                result.detune=offset>.004 ? 1 : offset<-.004 ? -1 : 0;
                hz=(hz/h+low/(h-1))*.5;
                power+=energy;
                break;
            }
        }
        // Attack noise can spread the peak over adjacent bins. Allow a
        // weaker onset only when the same line dominates the later loop.
        double minimum=start==first ? .60 : .75;
        // A bell can distribute most of its energy across several
        // slightly stretched partials. Count their full bands, not just
        // the exact harmonics, but require a strong fundamental and at
        // least two distinct overtone bands in each weak window.
        Spectrum bands{};
        bool stretched=!third && power<minimum;
        if (stretched) {
            if (power<.35 || hz<300) return {};
            for (int i=1;i<size/2;++i) {
                double ratio=i*32000./(size*hz);
                int h=int(std::round(ratio));
                if (h>=1 && h<=6 && std::abs(ratio-h)<.04*h)
                    bands[h-1]+=std::norm(bins[i])/total;
            }
            power=std::accumulate(bands.begin(),bands.end(),0.);
            if (power<.80 || std::count_if(bands.begin()+1,bands.end(),
                                          [](double e){return e>.035;})<2) return {};
            for (auto& v:bands) v=std::sqrt(v);
        }
        if (result.root && std::abs(hz/result.root-1)>.01) return {};
        if (result.root && result.third!=third) return {};
        result.third=third;
        result.root=hz;
        result.confidence=power;
        // Shorter windows tolerate the difference between equal temperament
        // and exact integer ratios without losing the quieter note.
        int len=third ? 1024 : size;
        Samples window(x.begin()+start,x.begin()+start+len);
        result.spectrum=stretched ? bands : project(window,result.root);
    }
    normalize(result.spectrum);
    return result;
}

// A high sampled note can have only 6-10 samples per cycle. Slight
// detuning then weakens the integer-lag correlation even if the pitch
// stays clear. Require a narrow peak at the estimated note in both the
// attack and the sustained loop, not just a bright/noisy transient.
bool stableHighTone(const Samples& x,int first,double root) {
    constexpr int size=2048;
    if (int(x.size())-first<2*size) return false;
    for (int start:{first,int(x.size())-size}) {
        std::array<std::complex<double>,size> bins;
        for (int i=0;i<size;++i)
            bins[i]=x[start+i]*(.5-.5*std::cos(2*pi*i/(size-1)));
        fft(bins.data(),size);
        double band=0,total=0;
        for (int i=1;i<size/2;++i) {
            double power=std::norm(bins[i]);
            total+=power;
            if (std::abs(i*32000./size-root)<.023*root) band+=power;
        }
        if (total<1 || band<.60*total) return false;
    }
    return true;
}

// Algorithm 4 consists of two independently mixed two-operator FM pairs.
// Precompute the signed Fourier coefficients of a range of ratios and levels.
struct Pair {
    int mod, carrier, level;
    Spectrum bins{};
};
std::vector<Pair> model() {
    constexpr int n=192;
    double basis[harmonics][n];
    for (int h=0;h<harmonics;++h)
        for (int j=0;j<n;++j) basis[h][j]=std::sin(2*pi*(h+1)*j/n);
    std::vector<Pair> bank;
    for (int carrier=1; carrier<=12; ++carrier)
        for (int mod=1; mod<=10; ++mod)
            for (int level:{127,64,56,50,46,42,39,36,33,30,27,24,21}) {
                if (mod>1 && level==127) continue;
                Pair fm{mod,carrier,level};
                double index=8*pi*gain(level);
                for (int j=0;j<n;++j) {
                    double y=2./n*std::sin(2*pi*carrier*j/n+index*basis[mod-1][j]);
                    for (int k=0;k<harmonics;++k) fm.bins[k]+=basis[k][j]*y;
                }
                bank.push_back(fm);
            }
    return bank;
}
double similarity(const Spectrum& a, const Spectrum& b) {
    double score=0, energy=0;
    for (int k=0;k<harmonics;++k) {
        score+=a[k]*std::abs(b[k]);
        energy+=b[k]*b[k];
    }
    return score/std::sqrt(std::max(.45,energy));
}
void fitPairs(Wave& w, bool halfRate) {
    static const auto candidates=model();
    // At half rate an original ratio of 1 becomes MUL=0 (1/2).
    // Odd ratios above 1 cannot be halved exactly on the YM2151.
    auto usable=[halfRate](const Pair& p) {
        return !halfRate || ((p.mod==1 || p.mod%2==0) &&
                             (p.carrier==1 || p.carrier%2==0));
    };
    auto& target=w.spectrum;
    // In low organ registrations a prominent 12th partial can be heard as
    // a separate fifth if the FM fit loses the surrounding octave stops.
    bool octaveStack=w.looped && w.kind=="tone" && target[1]>.45 &&
        target[3]>.12 && target[7]>.12 && target[11]>.18;
    std::vector<std::pair<double,int>> ranking;
    for (int i=0;i<int(candidates.size());++i)
        if (usable(candidates[i])) ranking.emplace_back(similarity(target,candidates[i].bins),i);
    std::partial_sort(ranking.begin(),ranking.begin()+10,ranking.end(),std::greater<>());
    double best=-1;
    for (int i=0;i<10;++i) {
        auto& a=candidates[ranking[i].second];
        for (auto& b:candidates) {
            if (!usable(b)) continue;
            for (int level:{0,3,6,9,12,16,21,28,38,64}) {
                double mix=gain(level);
                Spectrum y;
                for (int k=0;k<harmonics;++k) y[k]=a.bins[k]+mix*b.bins[k];
                double fit=similarity(target,y);
                double score=fit-.003*mix-.001*(b.level<127);
                if (octaveStack) {
                    double scale=1/std::max(.1,norm(y));
                    for (int h:{4,8,16})
                        score-=.45*std::max(0.,target[h-1]-std::abs(y[h-1])*scale);
                    for (int h:{3,6,12})
                        score-=.3*std::max(0.,std::abs(y[h-1])*scale-target[h-1]);
                    score-=.35*std::max(0.,1.25*std::abs(y[11])-std::abs(y[7]))*scale;
                }
                if (score<=best) continue;
                best=score;
                w.match=fit;
                auto& op=w.patch.op;
                op[0]={a.mod,a.level};
                op[1]={b.mod,b.level};
                op[2]={a.carrier,0};
                op[3]={b.carrier,level};
                w.patch.trim=std::max(0.,-tl(norm(y)));
            }
        }
    }
    if (halfRate) {
        for (auto& op:w.patch.op) op.mul/=2;
        w.patch.keyShift=12;
    }
}

bool needsLowOctave(const Song& song,int id) {
    const auto& w=song.waves[id];
    if (!w.looped || w.pitchTrust<.5) return false;
    int low=16384,high=0;
    for (const auto& track:song.tracks) for (const auto& note:track) {
        if (note.wave!=id) continue;
        for (const auto& p:note.points) if (p.power>0) {
            low=std::min(low,int(p.pitch));
            high=std::max(high,int(p.pitch));
        }
    }
    // Transpose the entire instrument, including its higher unison layers.
    // Leave enough key range for the highest note after transposition.
    return high && midi(w.root*low/4096.)<mdxZero && midi(w.root*high/4096.)<mdxZero+84;
}

// Look above the normal 20-partial model for a bright string strike over
// a stable, low harmonic loop. Measure the first 64 ms at native BRR rate.
int stringStrike(const Wave& w,const Samples& x,int first) {
    if (!w.looped || w.periodicity<.8 || w.root<30 || w.root>260 ||
        ((w.loop-w.start)&65535)<360 || w.brightness<=0 ||
        w.onset<1.1*w.brightness || w.onset<5.5*2*pi*w.root/32000) return 0;
    double body=std::inner_product(w.spectrum.begin(),w.spectrum.begin()+5,w.spectrum.begin(),0.);
    if (body<.78 || int(x.size())-first<1024) return 0;
    Samples attack(x.begin()+first,x.begin()+std::min(first+2048,int(x.size())));
    auto upper=project<48>(attack,w.root,harmonics+1);
    auto peak=std::max_element(upper.begin(),upper.end());
    double power=std::inner_product(attack.begin(),attack.end(),attack.begin(),0.);
    double amplitude=*peak;
    if (amplitude*amplitude<=.001*power*attack.size()) return 0;
    return int(peak-upper.begin())+harmonics+1;
}

// Check the register and articulation in the song as well, so a tom fill
// or a sustained low string pad keeps its own patch.
bool slapBass(const Song& song,int id) {
    const auto& w=song.waves[id];
    if (w.kind!="tone" || w.strikeHarmonic<24 || w.count<3) return false;
    std::vector<double> keys;
    int shortNotes=0;
    for (auto& track:song.tracks) for (auto& n:track) if (n.wave==id) {
        keys.push_back(w.root*n.points[n.points.size()/3].pitch/4096.);
        if (n.points.size()*stepMs<=400) ++shortNotes;
    }
    if (keys.empty() || shortNotes*2<int(keys.size())) return false;
    auto [low,high]=std::minmax_element(keys.begin(),keys.end());
    if (*high<*low*1.24) return false;
    auto mid=keys.begin()+keys.size()/2;
    std::nth_element(keys.begin(),mid,keys.end());
    return *mid>=28 && *mid<=115;
}

double median(std::vector<double>& v);

bool fitGuitar(Song& song,int id) {
    auto& w=song.waves[id];
    if (!w.guitarRoot || w.count<6) return false;
    std::vector<double> keys,offsets;
    int sustained=0;
    for (const auto& track:song.tracks) for (const auto& n:track) if (n.wave==id) {
        double key=midi(w.guitarRoot*n.points[n.points.size()/3].pitch/4096.);
        keys.push_back(key);
        offsets.push_back(key-std::round(key));
        if (n.points.size()*stepMs>=120) ++sustained;
    }
    std::sort(keys.begin(),keys.end());
    int distinct=1;
    for (size_t i=1;i<keys.size();++i) if (keys[i]-keys[i-1]>.6) ++distinct;
    if (distinct<5 || keys.back()-keys.front()<7 || sustained*3<w.count) return false;
    // Correct a small common tuning bias only for a clear semitone grid.
    double bias=median(offsets);
    int aligned=0;
    for (double d:offsets) if (std::abs(d-bias)<.08) ++aligned;
    w.root=w.guitarRoot;
    if (std::abs(bias)<.3 && aligned*5>=w.count*4) w.root*=std::exp2(-bias/12);
    w.kind="guitar";
    w.patch=guitarPatch();
    return true;
}
} // anonymous

Patch guitarPatch() {
    Patch p;
    // LEO_A @17 NOISY!!, serial OP1 -> OP2 -> OP3 -> OP4.
    // The opening y48,113 sets OP1 to DT=7, MUL=1.
    p.algorithm=0; p.feedback=5;
    p.op[0]={1,22,31,11,10,4,15,7};
    p.op[2]={1,25,31,31,6,0,0};
    p.op[1]={1,21,31,31,4,8,0};
    p.op[3]={1,0,31,31,0,8,0};
    return p;
}

Patch slapPatch(int harmonic) {
    Patch p;
    // Serial bass inspired by YAG01 @6. In algorithm 0 the signal path is
    // M1 -> C1 -> M2 -> C2, unlike the OPM's physical register order.
    // C1's key scaling lets the upper partials settle faster on high notes.
    p.keyShift=12;
    p.algorithm=0;
    p.feedback=7;
    auto& o=p.op;
    int edge=std::clamp((harmonic-30)/16,0,2);
    o[0]={0,32,31,4,4,4,1,0,0,1};
    o[2]={8,30-edge,31,12,1,13,8,6,0,3};
    o[1]={0,22,31,8,0,13,8,5,0,1};
    o[3]={0,4,31,8,0,10,8};
    return p;
}

namespace {
void cymbal(Wave& w,double duration,double pitch) {
    auto& o=w.patch.op;
    // Drum pitch controls spectral colour, not the pitch of a melody.
    double color=.65*w.brightness+.35*w.onset;
    if (w.noise<0) w.root=145*std::clamp(color,.7,1.9);
    bool closed=duration<=125;
    if (closed && w.root*pitch/4096.>=200) {
        // Bright closed hat: a high-feedback noise pair and a separate short
        // stick impact. Keep the noise modulator alive past key-off.
        w.patch.feedback=7;
        o[0]={15,9,31,0,0,2,0,7};
        o[1]={15,9,31,16,0,8,4,3,2};
        o[2]={12,1,31,17,9,8,4,2};
        o[3]={13,8,31,21,0,11,12,6};
    } else {
        // Darker hats and crashes: two inharmonic modulation paths meet
        // at a single carrier. Let the carrier die first so a pitched
        // whistle doesn't emerge as the noise fades.
        w.patch.algorithm=3;
        w.patch.feedback=2;
        // Separate the modulator frequencies and hold their levels steady.
        // Closely spaced ratios and a moving index cause audible swirls.
        o[0]={10,32,31,0,0,2,0,3,2};
        o[1]={4,16,31,0,0,2,0,6};
        o[2]={5,24,31,0,0,2,0,1,1};
        int release=closed ? 8 : duration<300 ? 7:6;
        o[3]={11,0,31,closed ? 16 : duration<300 ? 12:9,0,release,4,7,3};
    }
}
} // anonymous

Patch percussionPatch(const Wave& w,bool kick,double duration) {
    Patch patch;
    auto& o=patch.op;
    if (kick) {
        o[0]={1,31,31,19,0,14,9};
        o[1]={5,20,31,24,0,14,10,0,2};
        o[2]={1,0};
        o[3]={2,10,31,21,0,13,8};
    } else {
        double color=std::clamp(w.brightness+.35*(w.onset-w.brightness),.1,2.);
        int high=int(std::round(3+4*color));
        patch.feedback=7;
        o[0]={high,int(std::round(14-3*color)),31,12,0,14,2,0,2};
        o[1]={3,int(std::round(29-8*color)),31,16,0,14,4,0,1};
        o[2]={3,6,31,0,0,14,0,0,3};
        o[3]={1,2,31,0,0,14};
    }
    // Give exported drum patches a decay of their own. The MDX volume
    // automation accounts for this same decay when matching the recording.
    int dr=std::clamp(int(std::round(14+2*std::log2(130./duration))),7,20);
    for (int i:{2,3}) {
        if (o[i].decay) continue;
        o[i].decay=dr;
        o[i].sl=4;
        o[i].sustain=std::max(dr-6,1);
    }
    return patch;
}

namespace {
// Only track resolved, narrow lines. Broad noise and leakage from a
// nearby harmonic should not turn every pluck into a metallic instrument.
Partial strongestPartial(const Samples& x,int start,double root) {
    constexpr int size=2048;
    if (start+size>int(x.size()) || root*size/32000<8) return {};
    std::array<std::complex<double>,size> bins;
    for (int i=0;i<size;++i)
        bins[i]=x[start+i]*(.5-.5*std::cos(2*pi*i/(size-1)));
    fft(bins.data(),size);
    double total=0;
    for (int i=1;i<size/2;++i) total+=std::norm(bins[i]);
    if (total<1) return {};
    Partial best;
    for (int i=2;i<size/2-1;++i) {
        double l=std::abs(bins[i-1]), c=std::abs(bins[i]), r=std::abs(bins[i+1]);
        if (c<=l || c<r) continue;
        double power=l*l+c*c+r*r;
        if (power<.015*total || c*c<.45*power) continue;
        double ratio=(i+2*(r-l)/(l+2*c+r))*32000/(size*root);
        double distance=std::abs(ratio-std::round(ratio));
        if (ratio<1.25 || ratio>harmonics || distance<std::max({.095,ratio*.012,2*32000./(size*root)})) continue;
        if (power>total*best.amplitude*best.amplitude)
            best={ratio,std::sqrt(power/total)};
    }
    return best;
}

// Even a very bright snare can have a clear drum resonance below
// the wire noise. Require it in two windows, not just an impact click.
bool snareBody(const Samples& x,int first) {
    constexpr int size=1024;
    if (first+2*size>int(x.size())) return false;
    for (int at:{first,first+size}) {
        std::array<std::complex<double>,size> bins;
        for (int i=0;i<size;++i)
            bins[i]=x[at+i]*(.5-.5*std::cos(2*pi*i/(size-1)));
        fft(bins.data(),size);
        double total=0,body=0;
        for (int i=1;i<size/2;++i) {
            double power=std::norm(bins[i]);
            total+=power;
            if (i>=5 && i<=22) body+=power;
        }
        if (total<1 || body<total*(at==first ? .09 : .06)) return false;
    }
    return true;
}

double lowEnergy(const Samples& in, int begin, int len) {
    len=std::min(len,int(in.size())-begin);
    if (len<32) return 0;
    double mean=std::accumulate(in.begin()+begin,in.begin()+begin+len,0.)/len;
    // 2-pole low-pass around 2 kHz (32 kHz native BRR rate) to detect drum
    // body underneath bright snare wire or attack noise.
    constexpr double alpha=1./(1.+32000./(2*pi*2000.));
    double y1=0, y2=0, total=0, low=0;
    for (int i=0; i<len; ++i) {
        double v=in[begin+i]-mean;
        y1+=alpha*(v-y1);
        y2+=alpha*(y1-y2);
        total+=v*v;
        low+=y2*y2;
    }
    return total>1 ? low/total : 0;
}
double median(std::vector<double>& v) {
    if (v.empty()) return 0;
    auto mid=v.begin()+v.size()/2;
    std::nth_element(v.begin(),mid,v.end());
    return *mid;
}
} // anonymous

Wave analyze(const uint8_t* ram, int src, int start, int loop, int noise) {
    Wave w;
    w.src=src; w.start=start; w.loop=loop; w.noise=noise;
    if (noise>=0) {
        w.kind=noise>21 ? "metal":"snare";
        w.root=std::clamp(70.*std::exp2(noise/8.),100.,700.);
        return w;
    }
    Samples x=decode(ram,w);
    int n=int(x.size());
    auto peak=std::max_element(x.begin(),x.end(),[](double a,double b){
        return std::abs(a)<std::abs(b);
    });
    int first=0;
    while (first<n-1 && std::abs(x[first])<.05*std::abs(*peak)) ++first;
    Frame attack=measure(x,first,1024);
    Frame body=measure(x,first,std::min(n-first,4096));
    double score=body.confidence;
    for (int at : {first+1024,first+4096,n-4608}) {
        if (at<=first || at>n-1600) continue;
        Frame s=measure(x,at,4096);
        if (s.rms<attack.rms*.065 || s.rms<10) continue;
        double value=s.confidence + (w.looped ? .025:0);
        if (value>score) {body=s; score=value;}
    }
    if (w.looped && body.confidence<.48) {
        Frame tone=dominantLoopTone(x,first);
        if (tone.root) {
            body.third=tone.third;
            w.thirdDetune=tone.third*tone.detune;
            body.root=tone.root;
            body.confidence=tone.confidence;
            body.spectrum=tone.spectrum;
        }
    }
    w.root=body.root;
    w.periodicity=body.confidence;
    w.brightness=body.brightness;
    w.onset=attack.brightness;
    w.spectrum=body.spectrum;
    // A short ensemble stab may have a prominent tonal centre. Check its
    // octave stack before treating the noisy attack as a snare.
    if (w.periodicity>=.1 && w.periodicity<.6)
        w.hit=findHit(x,first);
    if (w.hit.root) {
        // The octave stack can start on the third harmonic. Prefer the
        // measured period for the FM substitute when the two estimates agree.
        if (w.periodicity>=.5 && w.root>0) {
            double ratio=4*w.hit.root/w.root;
            int harmonic=int(std::round(ratio));
            if (harmonic>=1 && harmonic<=6 && std::abs(ratio/harmonic-1)<.02)
                w.hit.root=w.root;
        }
        for (int at=first;at+768<=std::min(n,first+4096);at+=384) {
            Samples window(x.begin()+at,x.begin()+at+768);
            auto partials=project(window,w.hit.root);
            for (int j=0;j<harmonics;++j) w.hit.spectrum[j]+=partials[j];
        }
        for (int j=0;j<harmonics;++j)
            w.hit.spectrum[j]*=.64+.36*std::cos(2*pi*(j+1)*w.hit.root/32000);
        normalize(w.hit.spectrum);
    }
    if (w.root>0 && w.periodicity>=(w.looped ? .48:.6)
        && (w.root<3000 || w.periodicity>.88 ||
            (w.looped && w.periodicity>=.60 && stableHighTone(x,first,w.root)))
        && (w.looped || w.brightness<1.1)) {
        w.kind="tone";
        // A decaying bass sample can repeat every two cycles. If almost all
        // its energy lies on even harmonics, represent the shorter cycle.
        double even=0;
        for (int j=1;j<harmonics;j+=2) even+=w.spectrum[j]*w.spectrum[j];
        if (even>.93 && w.root<250 && !body.third) {
            w.root*=2;
            w.spectrum.fill(0);
            for (int j=1;j<harmonics;j+=2) w.spectrum[j/2]=body.spectrum[j];
            normalize(w.spectrum);
        }
        w.strikeHarmonic=stringStrike(w,x,first);
        if (w.strikeHarmonic>=24)
            w.strikeSamples.assign(x.begin()+first,x.begin()+std::min(n,first+16000));
    } else if (std::max(w.brightness,w.onset)<.21) {
        w.kind="kick";
    } else {
        double hi=std::max(w.brightness,w.onset);
        // Snare wire can dominate most of the sample. Also look for the
        // lower drum body in the first 32 ms before it decays.
        double low=lowEnergy(x,first,4096);
        bool hasBody=hi<1.3 && (low>=.20 || (low>=.13 && lowEnergy(x,first,1024)>=.28));
        if (!hasBody && !w.looped && hi>.87 && hi<1.7 && w.periodicity<.35)
            hasBody=snareBody(x,first);
        w.kind=hi>.87 && !hasBody ? "metal" : "snare";
    }
    // A resolved line can remain precisely pitched even when most of
    // the energy is noise. Measure its frequency independently of the
    // percussion label. Keep the lag estimate for multi-partial sounds.
    double reliable=std::clamp((w.periodicity-.20)/.28,0.,1.);
    w.pitchTrust=reliable*reliable*(3-2*reliable);
    if (w.looped && n-first>=8192 && !body.third) {
        constexpr int size=4096;
        double frequency=0, support=1;
        for (int at:{first,n-size}) {
            std::array<std::complex<double>,size> bins;
            for (int i=0;i<size;++i)
                bins[i]=x[at+i]*(.5-.5*std::cos(2*pi*i/(size-1)));
            fft(bins.data(),size);
            double total=0;
            int k=1;
            for (int i=1;i<size/2;++i) {
                total+=std::norm(bins[i]);
                if (std::norm(bins[i])>std::norm(bins[k])) k=i;
            }
            if (total<1) {support=0; break;}
            double l=std::abs(bins[k-1]),c=std::abs(bins[k]),r=std::abs(bins[k+1]);
            double hz=(k+2*(r-l)/(l+2*c+r))*32000./size;
            support=std::min(support,std::clamp(((l*l+c*c+r*r)/total-.10)/.17,0.,1.));
            if (frequency>0) support*=std::clamp((.025-std::abs(hz/frequency-1))/.02,0.,1.);
            frequency=frequency ? (frequency+hz)*.5 : hz;
        }
        // Stable harmonics of a lower note must not replace its root.
        double agree=w.root>0 ? std::clamp((.06-std::abs(frequency/w.root-1))/.04,0.,1.) : 0;
        double blend=support*(1-w.pitchTrust*(1-agree));
        if (blend>0 && frequency>=40 && frequency<5000) {
            w.root+=blend*(frequency-w.root);
            w.pitchTrust+=blend*(1-w.pitchTrust);
        }
    }
    // Evaluate the harmonic grid after correcting doubled loop periods.
    w.guitarRoot=guitarFundamental(x,first,w);
    // Preserve the change in colour, independently of the DSP gain.
    // Short/quiet tails fall back to the sustained spectrum at fit time.
    w.stageRoot=w.guitarRoot ? w.guitarRoot : w.root;
    if (w.stageRoot>0) {
        int len=std::clamp(int(5*32000/w.stageRoot),1024,3072);
        for (int i=0;i<3;++i) {
            int at=first+(i==0 ? 0 : i==1 ? 1280 : 3840);
            if (n-at<len/2) continue;
            Samples frame(x.begin()+at,x.begin()+std::min(n,at+len));
            auto bins=project(frame,w.stageRoot);
            if (norm(bins)<body.rms*frame.size()*.012) continue;
            normalize(bins);
            w.stages[i]=bins;
            if (w.stageRoot==w.root)
                w.offGrid[i]=strongestPartial(x,at,w.root);
        }
    }
    return w;
}

void fit(Song& song,FitMode mode) {
    for (int id=0;id<int(song.waves.size());++id) {
        auto& w=song.waves[id];
        if (usedAsHit(song,id)) {
            w.kind="hit";
            w.root=w.hit.root;
            w.pitchTrust=1;
            w.spectrum=w.hit.spectrum;
        } else if (fitGuitar(song,id)) {
            w.pitchTrust=1;
            if (mode==FitMode::Legacy) continue;
            w.patch=Patch{};
        } else if (usedAsVoice(song,id)) {
            // A pitched call needs the measured fundamental for its FM patch.
            w.kind="voice";
            w.pitchTrust=1;
        } else if (mode==FitMode::Legacy && w.noise<0 && w.kind=="kick") {
            if (w.root<45 || w.root>190) w.root=90.;
        } else if (mode==FitMode::Legacy && w.noise<0 && w.kind=="snare") {
            w.root=std::clamp(150.+300*w.brightness,160.,420.);
        }
        // A drum often has a tonal resonance as well as a noisy attack.
        // Check whether a non-looping sample is always struck at one pitch.
        if (w.kind=="tone" && !w.looped && w.count>=8 && w.periodicity<.87) {
            int low=16384, high=0;
            for (const auto& track:song.tracks) for (const auto& n:track) {
                if (n.wave!=id) continue;
                int p=n.points[n.points.size()/3].pitch;
                low=std::min(low,p); high=std::max(high,p);
            }
            double roughness=w.brightness/(2*std::sin(pi*w.root/32000));
            if (high-low<low*.01 && roughness>5)
                w.kind=w.root<120 ? "kick":"snare";
        }
        std::vector<double> durations,pitches;
        for (const auto& track:song.tracks) for (const auto& note:track) if (note.wave==id) {
            durations.push_back(note.points.size()*stepMs);
            pitches.push_back(note.points[note.points.size()/3].pitch);
        }
        double duration=std::max(10.,median(durations));
        Wave noise;
        noise.noise=w.noise;
        noise.root=w.root;
        noise.brightness=w.brightness;
        noise.onset=w.onset;
        cymbal(noise,duration,median(pitches));
        w.noiseSeed=noise.patch;
        w.noiseRoot=noise.root;
        if (w.root<=0) w.root=w.noiseRoot;
        if (w.kind!="tone" && w.kind!="hit" && w.kind!="voice" && w.kind!="guitar") {
            if (w.kind=="snare" && usedAsCymbal(song,id)) w.kind="metal";
            if (mode==FitMode::Legacy) {
                if (w.kind=="metal") {
                    w.patch=noise.patch;
                    w.root=noise.root;
                } else w.patch=percussionPatch(w,w.kind=="kick",duration);
                continue;
            }
        }
        if (slapBass(song,id)) {
            w.kind="slap";
            w.patch=slapPatch(w.strikeHarmonic);
            if (mode==FitMode::Legacy) continue;
            w.patch=Patch{};
        }
        fitPairs(w,needsLowOctave(song,id));
        std::vector<double> attack, decay;
        for (const auto& track:song.tracks) for (const auto& note:track) {
            if (note.wave!=id || note.points.size()<8) continue;
            const auto& points=note.points;
            int n=int(points.size());
            double peak=0;
            for (int j=0;j<std::min(n,60);++j) peak=std::max(peak,note.fmPower(j));
            if (peak<=0) continue;
            int a=0;
            while (note.fmPower(a)<.4*peak) ++a;
            attack.push_back(a*stepMs);
            if (n>=90) {
                double e=0;
                for (int j=55;j<75;++j) e+=note.fmPower(j);
                decay.push_back(tl(std::sqrt(e/20/peak+.0001)));
            }
        }
        auto ar=median(attack);
        int rate=ar<=2 ? 28 : std::clamp(int(std::round(20-2*std::log2(ar/6.4))),11,24);
        int sl=std::clamp(int(std::round(median(decay)/4.-1)),0,6);
        // A slow release can leave enough signal for a phase reset at the
        // next key-on to click. Shorten it on regularly rearticulated tones.
        int closeRepeats=0;
        if (w.looped && w.kind=="tone" && rate<=16) {
            for (const auto& track:song.tracks) for (size_t i=1;i<track.size();++i)
                if (track[i-1].wave==id && track[i].wave==id &&
                    (track[i].start-track[i-1].end())*stepMs<=40)
                    ++closeRepeats;
        }
        int release=rate>16 ? 12 : (closeRepeats>=3 && closeRepeats*4>=w.count ? 11 : 9);
        auto& op=w.patch.op;
        for (int j:{2,3}) {
            op[j].attack=rate;
            op[j].sl=sl;
            op[j].decay=sl ? int(std::round(14+2*std::log2(sl/4.))) : 0;
            op[j].release=release;
        }
        if (w.onset>w.brightness*1.25 && w.brightness>.01) {
            auto& mod=op[0].level<op[1].level ? op[0]:op[1];
            if (mod.level<64) {
                mod.sl=std::clamp(int(std::log2(w.onset/w.brightness)*2+.5),1,3);
                mod.level=std::max(17,mod.level-4*mod.sl);
                mod.decay=15;
            }
        }
    }
    if (mode==FitMode::Legacy) return;
    // Each worker owns a separate YM2151. No emulator state is shared
    // with the player or the other voices.
    std::vector<int> jobs(song.waves.size());
    std::iota(jobs.begin(),jobs.end(),0);
    std::atomic<size_t> next{0};
    auto work=[&] {
        for (;;) {
            size_t j=next++;
            if (j>=jobs.size()) break;
            int id=jobs[j];
            auto& w=song.waves[id];
            std::vector<double> hz;
            for (const auto& track:song.tracks) for (const auto& n:track)
                if (n.wave==id) hz.push_back(w.root*n.points[n.points.size()/3].pitch/4096.);
            searchOpm(w,median(hz),needsLowOctave(song,id),mode);
        }
    };
    int workers=std::min(int(jobs.size()),int(std::clamp(std::thread::hardware_concurrency(),1u,6u)));
    std::vector<std::future<void>> tasks;
    for (int i=1;i<workers;++i) tasks.push_back(std::async(std::launch::async,work));
    work();
    for (auto& task:tasks) task.get();
}

std::string report(const Song& song) {
    std::ostringstream s;
    s<<"patch,srcn,start_address,looped,noise_rate,notes,type,root_hz,periodicity,brightness,onset,spectral_cosine,attack,decay,sl,route,pdx_slot,pdx_slots,pdx_file,algorithm,feedback,auditions,reference_score,fit_score,key_shift";
    for (int alg=0;alg<8;++alg) s<<",alg"<<alg<<"_score";
    s<<",harmonic_weight\n";
    s<<std::fixed<<std::setprecision(4);
    for (size_t i=0;i<song.waves.size();++i) {
        auto& w=song.waves[i];
        auto& c=w.patch.mainCarrier();
        auto type=w.route.rfind("PCM-",0)==0 && w.route!="PCM-manual" && w.route!="PCM-added"
            ? w.route.substr(4) : w.fmType();
        s<<i<<','<<w.src<<','<<w.start<<','<<w.looped<<','<<w.noise<<','<<w.count<<','
         <<type<<','<<w.root<<','<<w.periodicity<<','<<w.brightness<<','<<w.onset<<','
         <<w.match<<','<<c.attack<<','<<c.decay<<','<<c.sl<<','<<w.route<<',';
        if (w.slots) s<<w.firstSlot<<','<<w.slots<<','<<song.pdxName<<".pdx";
        else s<<",,";
        s<<','<<w.patch.algorithm<<','<<w.patch.feedback<<','<<w.auditions<<',';
        if (w.auditions) s<<w.referenceScore<<','<<w.fitScore;
        else s<<',';
        s<<','<<w.patch.keyShift;
        for (double score:w.algorithmScores) {
            s<<',';
            if (w.auditions) s<<score;
        }
        s<<',';
        if (w.auditions) s<<w.harmonicWeight;
        s<<'\n';
    }
    return s.str();
}
} // namespace fm
