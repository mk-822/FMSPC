#include "fmspc.hpp"
#include <algorithm>
#include <numeric>
#include <sstream>
#include <iomanip>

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
Spectrum project(Samples& a,double root) {
    int len=int(a.size());
    for (int i=0;i<len;++i) a[i]*=0.5-0.5*std::cos(2*pi*i/(len-1));
    Spectrum out{};
    for (int h=1; h<=harmonics && h*root<16000; ++h) {
        double phase=2*pi*h*root/32000;
        double ca=std::cos(phase), sa=std::sin(phase);
        double c=1,s=0,re=0,im=0;
        for (double v:a) {
            re+=v*c; im+=v*s;
            double next=c*ca-s*sa;
            s=s*ca+c*sa; c=next;
        }
        out[h-1]=std::hypot(re,im);
    }
    return out;
}
struct Frame {
    double root=0, confidence=0, brightness=0, rms=0;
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
void fitPairs(Wave& w) {
    static const auto candidates=model();
    auto& target=w.spectrum;
    std::vector<std::pair<double,int>> ranking;
    for (int i=0;i<int(candidates.size());++i)
        ranking.emplace_back(similarity(target,candidates[i].bins),i);
    std::partial_sort(ranking.begin(),ranking.begin()+10,ranking.end(),std::greater<>());
    double best=-1;
    for (int i=0;i<10;++i) {
        auto& a=candidates[ranking[i].second];
        for (auto& b:candidates) {
            for (int level:{0,3,6,9,12,16,21,28,38,64}) {
                double mix=gain(level);
                Spectrum y;
                for (int k=0;k<harmonics;++k) y[k]=a.bins[k]+mix*b.bins[k];
                double fit=similarity(target,y);
                double score=fit-.003*mix-.001*(b.level<127);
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
}
void percussion(Wave& w, double duration) {
    auto& o=w.patch.op;
    if (w.kind=="kick") {
        o[0]={1,31,31,19,0,14,9};
        o[1]={5,20,31,24,0,14,10,0,2};
        o[2]={1,0};
        o[3]={2,10,31,21,0,13,8};
    } else {
        bool bright=w.kind=="metal";
        double color=std::clamp(w.brightness+.35*(w.onset-w.brightness),.1,2.);
        int high=int(std::round(3+4*color));
        w.patch.feedback=7;
        o[0]={high,int(std::round(14-3*color)),31,12,0,14,2,0,2};
        o[1]={bright?high+3:3,int(std::round(29-8*color)),31,16,0,14,4,0,1};
        o[2]={bright?high-2:3,bright?2:6,31,0,0,14,0,0,3};
        o[3]={bright?9:1,bright?5:2,31,0,0,14,0,0,bright?2:0};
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
    w.root=body.root;
    w.periodicity=body.confidence;
    w.brightness=body.brightness;
    w.onset=attack.brightness;
    w.spectrum=body.spectrum;
    if (!w.looped && w.periodicity>=.1 && w.periodicity<.5)
        w.hit=findHit(x,first);
    if (w.hit.root) {
        // Keep the ordinary classification until the note lengths and
        // envelopes confirm that this sample is actually used as a hit.
        for (int at=first;at+768<=std::min(n,first+4096);at+=384) {
            Samples window(x.begin()+at,x.begin()+at+768);
            auto partials=project(window,w.hit.root);
            for (int j=0;j<harmonics;++j) w.hit.spectrum[j]+=partials[j];
        }
        // The raw BRR is brighter than the S-DSP output. Approximate the
        // Gaussian interpolator at the integer sample position.
        for (int j=0;j<harmonics;++j)
            w.hit.spectrum[j]*=.64+.36*std::cos(2*pi*(j+1)*w.hit.root/32000);
        normalize(w.hit.spectrum);
    }
    if (w.root>0 && w.periodicity>=(w.looped ? .48:.6)
        && (w.root<3000 || w.periodicity>.88) && (w.looped || w.brightness<1.1)) {
        w.kind="tone";
        // A decaying bass sample can repeat every two cycles. If almost all
        // its energy lies on even harmonics, represent the shorter cycle.
        double even=0;
        for (int j=1;j<harmonics;j+=2) even+=w.spectrum[j]*w.spectrum[j];
        if (even>.93 && w.root<250) {
            w.root*=2;
            w.spectrum.fill(0);
            for (int j=1;j<harmonics;j+=2) w.spectrum[j/2]=body.spectrum[j];
            normalize(w.spectrum);
        }
    } else if (std::max(w.brightness,w.onset)<.21) {
        w.kind="kick";
    } else {
        w.kind=std::max(w.brightness,w.onset)>.87 ? "metal" : "snare";
    }
    return w;
}

void fit(Song& song) {
    for (int id=0;id<int(song.waves.size());++id) {
        auto& w=song.waves[id];
        if (usedAsHit(song,id)) {
            w.kind="hit";
            w.root=w.hit.root;
            w.spectrum=w.hit.spectrum;
        } else if (usedAsVoice(song,id)) {
            // A pitched call needs the measured fundamental for its FM patch.
            w.kind="voice";
        } else if (w.noise<0 && w.kind=="kick") {
            if (w.root<45 || w.root>190) w.root=90.;
        } else if (w.noise<0 && (w.kind=="metal" || w.kind=="snare")) {
            w.root=w.kind=="metal" ? 600 : std::clamp(150.+300*w.brightness,160.,420.);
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
        if (w.kind!="tone" && w.kind!="hit" && w.kind!="voice") {
            std::vector<double> durations;
            for (const auto& track:song.tracks) for (const auto& note:track)
                if (note.wave==id) durations.push_back(note.points.size()*stepMs);
            percussion(w,std::max(10.,median(durations)));
            continue;
        }
        fitPairs(w);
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
        auto& op=w.patch.op;
        for (int j:{2,3}) {
            op[j].attack=rate;
            op[j].sl=sl;
            op[j].decay=sl ? int(std::round(14+2*std::log2(sl/4.))) : 0;
            op[j].release=rate<=16 ? 9:12;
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
}

std::string report(const Song& song) {
    std::ostringstream s;
    s<<"patch,srcn,start_address,looped,noise_rate,notes,type,root_hz,periodicity,brightness,onset,spectral_cosine,attack,decay,sl,route,pdx_slot,pdx_slots,pdx_file\n";
    s<<std::fixed<<std::setprecision(4);
    for (size_t i=0;i<song.waves.size();++i) {
        auto& w=song.waves[i];
        auto& c=w.patch.op[2];
        auto type=w.route.rfind("PCM-",0)==0 && w.route!="PCM-manual" && w.route!="PCM-added"
            ? w.route.substr(4) : w.kind;
        s<<i<<','<<w.src<<','<<w.start<<','<<w.looped<<','<<w.noise<<','<<w.count<<','
         <<type<<','<<w.root<<','<<w.periodicity<<','<<w.brightness<<','<<w.onset<<','
         <<w.match<<','<<c.attack<<','<<c.decay<<','<<c.sl<<','<<w.route<<',';
        if (w.slots) s<<w.firstSlot<<','<<w.slots<<','<<song.pdxName<<".pdx";
        else s<<",,";
        s<<'\n';
    }
    return s.str();
}
} // namespace fm
