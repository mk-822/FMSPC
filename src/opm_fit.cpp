#include "fmspc.hpp"
#include <ymfm_opm.h>
#include "fft.hpp"
#include <algorithm>
#include <numeric>
#include <random>
#include <memory>

namespace fm {
namespace {
constexpr int algorithms=8, bankSize=8192, keep=8, period=128;
constexpr int rate=4000000/64, frameSize=2048;

double dot(const Spectrum& a,const Spectrum& b) {
    return std::inner_product(a.begin(),a.end(),b.begin(),0.);
}
double unit(Spectrum& s) {
    double n=std::sqrt(dot(s,s));
    if (n>0) for (auto& x:s) x/=n;
    return n;
}

// Integer frequency ratios relative to the *audible* fundamental.
// Keep the shared bank compact; only finalists need complete EG registers.
struct Seed {
    int alg=0,fb=0;
    std::array<int,4> mul{},tl{};
    bool carrier(int i) const {
        Patch p;
        p.algorithm=alg;
        return p.carrier(i);
    }
    bool halvable() const {
        for (int m:mul) if (m>1 && m%2) return false;
        return true;
    }
};

// One steady-state cycle with phase modulation in turns. This approximation
// ranks the large bank only. Feedback history, detuning and envelopes are
// evaluated on the clocked chip below.
struct Model {
    std::array<float,4096> sine;
    std::array<std::array<float,harmonics>,period> basis;
    Model() {
        for (int i=0;i<4096;++i) sine[i]=float(std::sin(2*pi*i/4096));
        for (int i=0;i<period;++i) for (int h=1;h<=harmonics;++h)
            basis[i][h-1]=sine[(i*h*(4096/period))&4095];
    }
    Spectrum measure(const Seed& s) const {
        std::array<float,4> amp{};
        for (int j=0;j<4;++j) amp[j]=float(gain(s.tl[j]));
        float fb=s.fb ? float(1<<s.fb)/64 : 0;
        std::array<float,harmonics> sum{};
        float energy=0;
        for (int i=0;i<period;++i) {
            auto op=[&](int k,float mod) {
                int phase=i*(4096/period)*s.mul[k]+int(16384*mod);
                return sine[phase&4095]*amp[k];
            };
            float a=op(0,0);
            if (fb) a=op(0,a*fb);
            // Physical register order is M1 M2 C1 C2.
            float b=op(2,(s.alg==1 || s.alg==2 || s.alg==7) ? 0 : a);
            float c=op(1,s.alg==0 || s.alg==2 ? b : s.alg==1 ? a+b : s.alg==5 ? a : 0);
            float out=op(3,s.alg==2 ? a+c : s.alg==3 ? b+c :
                         s.alg<5 ? c : s.alg==5 ? a : 0);
            if (s.alg>=4) out+=b;
            if (s.alg>=5) out+=c;
            if (s.alg==7) out+=a;
            energy+=out*out;
            for (int h=0;h<harmonics;++h) sum[h]+=out*basis[i][h];
        }
        Spectrum bins{};
        double scale=std::sqrt(2./(period*std::max(energy,1.f)));
        for (int h=0;h<harmonics;++h) bins[h]=std::abs(sum[h])*scale;
        return bins;
    }
};

struct Entry { Seed seed; Spectrum bins; };
struct Bank {
    Model model;
    std::array<std::vector<Entry>,algorithms> rows;
    Bank() {
        std::mt19937 rng(0x2151);
        constexpr int ratios[]={1,1,1,1,2,2,2,3,3,4,4,5,6,7,8,9,10,12,14,15};
        for (int alg=0;alg<algorithms;++alg) {
            auto& row=rows[alg];
            row.reserve(bankSize);
            for (int n=0;n<bankSize;++n) {
                Seed s;
                s.alg=alg;
                s.fb=(n%3) ? rng()%8 : 0;
                for (int i=0;i<4;++i) {
                    int m=ratios[rng()%std::size(ratios)];
                    if (n%4==0 && m>1) m&=~1;
                    s.mul[i]=m;
                    s.tl[i]=s.carrier(i) ? rng()%36 : 17+rng()%42;
                }
                int primary=alg<4 ? 3 : 2;
                if (n%2==0) s.mul[primary]=1;
                s.tl[primary]=0;
                row.push_back({s,model.measure(s)});
            }
        }
    }
};

struct Target {
    Spectrum body;
    std::array<Spectrum,3> stages;
    std::array<Partial,3> offGrid{};
    bool organ;
    explicit Target(const Wave& w):body(w.spectrum),stages(w.stages) {
        if ((w.guitarRoot && std::abs(w.guitarRoot/w.root-1)<.03) || !w.strikeSamples.empty()) {
            for (auto& stage:stages) if (dot(stage,stage)>.5) body=stage;
        }
        for (auto& stage:stages) {
            if (dot(stage,stage)<.5 || std::abs(w.stageRoot/w.root-1)>.03) stage=body;
        }
        if (w.stageRoot==w.root) offGrid=w.offGrid;
        // A narrow line just outside the harmonic grid may also have
        // contributed to a broad analysis band. Avoid scoring it twice.
        for (int i=0;i<3;++i) {
            auto line=offGrid[i];
            int h=int(std::round(line.ratio));
            if (h<2 || h>harmonics || std::abs(h-line.ratio)>.15) continue;
            if (line.amplitude>.25 && body[0]>.5) {
                body[h-1]=std::min(body[h-1],stages[i][h-1]);
                unit(body);
            }
        }
        organ=w.looped && body[1]>.45 && body[3]>.12 && body[7]>.12 && body[11]>.18;
    }
    double similarity(const Spectrum& bins,const Spectrum& target) const {
        double value=dot(target,bins);
        // Do not gain a better cosine by losing the perceived note.
        value-=.24*std::max(0.,target[0]-bins[0]);
        if (organ) {
            for (int h:{4,8,16}) value-=.45*std::max(0.,body[h-1]-bins[h-1]);
            value-=.35*std::max(0.,1.25*bins[11]-bins[7]);
        }
        return value;
    }
    double rank(const Spectrum& bins) const {
        return .7*similarity(bins,body)+.15*dot(bins,stages[0])+.15*dot(bins,stages[1]);
    }
};

struct Choice { double score=-10; Seed seed; };
using Top=std::array<Choice,keep>;
void submit(Top& top,const Seed& s,double score) {
    if (score<=top.back().score) return;
    for (auto& t:top)
        if (t.seed.mul==s.mul && t.seed.fb==s.fb && t.seed.tl==s.tl) return;
    int i=keep-1;
    while (i>0 && top[i-1].score<score) {top[i]=top[i-1]; --i;}
    top[i]={score,s};
}

Top shortlist(const Bank& bank,const Target& target,int alg,bool half) {
    Top top;
    auto test=[&](const Seed& s) {
        if (!half || s.halvable()) submit(top,s,target.rank(bank.model.measure(s)));
    };
    for (const auto& e:bank.rows[alg])
        if (!half || e.seed.halvable()) submit(top,e.seed,target.rank(e.bins));
    if (alg==7) {
        // Exact additive solution for the four strongest available partials.
        Seed s;
        s.alg=7;
        auto bins=target.body;
        for (int j=0;j<4;++j) {
            int i=0;
            for (int k=1;k<15;++k)
                if ((!half || k%2) && bins[k]>bins[i]) i=k;
            int slot=(j+2)%4;
            s.mul[slot]=i+1;
            s.tl[slot]=std::clamp(int(std::round(tl(std::max(.0001,bins[i])))),0,100);
            bins[i]=0;
        }
        int level=*std::min_element(s.tl.begin(),s.tl.end());
        for (int& v:s.tl) v-=level;
        test(s);
    }
    // Beam search, revisiting both ratios and levels at successively
    // smaller steps. Keep a separate beam for every routing.
    for (int step:{8,4,2,1}) {
        auto parents=top;
        for (auto& parent:parents) {
            for (int k=0;k<4;++k) {
                for (int sign:{-1,1}) {
                    auto s=parent.seed;
                    s.tl[k]=std::clamp(s.tl[k]+sign*step,s.carrier(k)?0:12,96);
                    test(s);
                }
                for (int m=1;m<=15;++m) {
                    auto s=parent.seed;
                    s.mul[k]=m;
                    test(s);
                }
            }
            for (int fb=0;fb<8;++fb) {
                auto s=parent.seed;
                s.fb=fb;
                test(s);
            }
        }
    }
    return top;
}

Patch realize(const Seed& s,const Operator& envelope,bool half) {
    Patch p;
    p.algorithm=s.alg; p.feedback=s.fb; p.keyShift=half ? 12 : 0;
    for (int i=0;i<4;++i) {
        auto& o=p.op[i];
        if (p.carrier(i)) {
            o.attack=envelope.attack; o.decay=envelope.decay;
            o.sl=envelope.sl; o.release=envelope.release; o.sustain=envelope.sustain;
        }
        o.level=s.tl[i];
        o.mul=half ? s.mul[i]/2 : s.mul[i];
    }
    return p;
}

struct Evaluation {
    double score=-10,cosine=0;
    Patch patch;
    double rms=0;
};

// Short bass strikes contain non-harmonic energy well above the 20 bins
// used for the note body. Measure it in pitch-relative bands, with the
// filter state continuous across windows, at each actual playback speed.
using Strike=std::array<std::array<double,4>,3>;
template<class Sample>
Strike strikeProfile(int length,double sampleRate,double hz,Sample sample) {
    Strike profile{};
    constexpr int edges[]={16,40,80,145};
    constexpr int cuts[]={6,20,40};
    for (int b=0;b<3;++b) {
        // Second-order Butterworth high pass.
        double k=std::tan(pi*std::min(.45,hz*cuts[b]/sampleRate));
        double scale=1/(1+std::sqrt(2.)*k+k*k);
        double a1=2*(k*k-1)*scale, a2=(1-std::sqrt(2.)*k+k*k)*scale;
        double z1=0,z2=0;
        int i=0;
        for (int j=0;j<4;++j) {
            double total=0,high=0;
            int end=std::min(length,int(sampleRate*edges[j]/1000));
            for (;i<end;++i) {
                double x=sample(i),y=x*scale+z1;
                z1=z2-2*scale*x-a1*y;
                z2=scale*x-a2*y;
                high+=y*y;
                total+=x*x;
            }
            profile[b][j]=10*std::log10(std::clamp(high/std::max(1.,total),1e-4,1.));
        }
    }
    return profile;
}

double strikeDistance(const Strike& original,const Strike& trial) {
    constexpr double timeWeight[]={.27,.31,.26,.16};
    constexpr double bandWeight[]={.25,.45,.30};
    double loss=0;
    for (int b=0;b<3;++b) for (int j=0;j<4;++j) {
        double error=trial[b][j]-original[b][j];
        loss+=timeWeight[j]*bandWeight[b]*std::abs(error);
    }
    return loss;
}

using Output=ymfm::ym2151::output_data;
void render(const Patch& p,int key,Output* audio,int length) {
    ymfm::ymfm_interface interface;
    ymfm::ym2151 chip(interface);
    chip.reset();
    auto reg=[&](int r,int v){chip.write_address(r); chip.write_data(v);};
    static constexpr int scale[]={0,1,2,4,5,6,8,9,10,12,13,14};
    key=std::clamp(key+64*p.keyShift,0,95*64+63);
    int note=key/64;
    reg(0x20,0xc0+p.feedback*8+p.algorithm);
    reg(0x28,note/12*16+scale[note%12]);
    reg(0x30,(key%64)*4);
    for (int i=0;i<4;++i) {
        const auto& o=p.op[i];
        reg(0x40+i*8,o.dt1*16+o.mul);
        reg(0x60+i*8,o.level);
        reg(0x80+i*8,o.keyScale*64+o.attack);
        reg(0xa0+i*8,o.decay);
        reg(0xc0+i*8,o.dt2*64+o.sustain);
        reg(0xe0+i*8,o.sl*16+o.release);
    }
    reg(8,0x78);
    chip.generate(audio,length);
}

// Cymbals have no reliable harmonic grid. Use absolute frequency bands
// and local spectral peaks, separately for the impact and the wash.
struct MetalFrame {
    std::array<double,8> bands{};
    double peak=0,grain=0,rms=0,periodicity=0;
};

template<int N,int Hz,class Sample>
MetalFrame metalFrame(Sample sample) {
    static const auto window=[] {
        std::array<double,N> table{};
        for (int i=0;i<N;++i) table[i]=.5-.5*std::cos(2*pi*i/(N-1));
        return table;
    }();
    std::array<std::complex<double>,N> bins;
    MetalFrame frame;
    // Changes of brightness within 4 ms blocks reveal a moving FM
    // index or a beating pair even when the average spectrum is flat.
    double sum=0,squares=0,total=0;
    for (int j=0;j<4;++j) {
        double power=0,diff=0;
        for (int i=j*N/4;i<(j+1)*N/4;++i) {
            double x=sample(i);
            bins[i]=x*window[i];
            power+=x*x;
            if (i>j*N/4) {
                double d=x-sample(i-1);
                diff+=d*d;
            }
        }
        double bright=10*std::log10(std::max(1.,diff)/std::max(1.,power));
        sum+=bright; squares+=bright*bright;
        total+=power;
    }
    frame.grain=std::sqrt(std::max(0.,squares/4-sum*sum/16));
    frame.rms=std::sqrt(total/N);
    fft(bins.data(),N);
    constexpr int edges[]={500,1000,2000,4000,6000,9000,12000};
    double energy=0;
    int band=0;
    for (int i=1;i<N/2;++i) {
        if (band<7 && i*Hz>=edges[band]*N) ++band;
        double power=std::norm(bins[i]);
        frame.bands[band]+=power;
        energy+=power;
        frame.peak=std::max(frame.peak,power);
    }
    energy=std::max(energy,1.);
    for (auto& b:frame.bands) b=std::sqrt(b/energy);
    frame.peak=std::sqrt(frame.peak/energy);
    // A whole comb of weak lines can still ring strongly even when
    // no single bin stands out. Zero-pad for linear autocorrelation.
    std::array<std::complex<double>,1024> correlation{};
    for (int i=0;i<512;++i) correlation[i]=sample(i*(N/512));
    fft(correlation.data(),1024);
    for (auto& z:correlation) z=std::norm(z);
    fft(correlation.data(),1024);
    for (int lag=14;lag<230;++lag)
        frame.periodicity=std::max(frame.periodicity,
            std::abs(correlation[lag].real())/std::max(1.,correlation[0].real()));
    return frame;
}

double metalLoss(const MetalFrame& target,const MetalFrame& trial,double pitchTrust) {
    double error=0;
    for (size_t i=0;i<target.bands.size();++i) {
        double d=target.bands[i]-trial.bands[i];
        error+=d*d;
    }
    // Broadband noise should not acquire a ringing pitch. As the
    // evidence for a real note increases, match its measured prominence
    // instead of penalizing every audible peak.
    double periodic=std::clamp(target.periodicity,.13,.18);
    double peak=std::min(.19,target.peak);
    double noiseLoss=3.2*std::max(0.,trial.periodicity-periodic)
                    +1.4*std::max(0.,trial.peak-peak);
    double lineLoss=1.2*std::abs(trial.periodicity-target.periodicity)
                   +1.4*std::abs(trial.peak-target.peak);
    return error+(1-pitchTrust)*noiseLoss+pitchTrust*lineLoss
                 + .23*std::max(0.,trial.grain-std::min(.35,target.grain));
}

// Compare resonances on a logarithmic axis. The short noise windows
// alone put everything below 500 Hz into a single bin. A longer window
// separates overlapping drum modes without assuming a harmonic series.
struct Resonances {
    std::array<double,56> bands{};
    double low=0,peak=0,base=0;
};
template<int N,int Hz,class Sample>
Resonances resonances(Sample sample) {
    static const auto position=[] {
        std::array<double,N/2> table{};
        for (int i=1;i<N/2;++i)
            table[i]=std::clamp(6*std::log2((i*double(Hz)/N)/32.),0.,54.);
        return table;
    }();
    static const auto window=[] {
        std::array<double,N> table{};
        for (int i=0;i<N;++i) table[i]=.5-.5*std::cos(2*pi*i/(N-1));
        return table;
    }();
    std::array<std::complex<double>,N> bins;
    for (int i=0;i<N;++i) bins[i]=sample(i)*window[i];
    fft(bins.data(),N);
    Resonances result;
    double total=0;
    for (int i=1;i<N/2;++i) {
        double power=std::norm(bins[i]);
        int k=int(position[i]);
        double f=position[i]-k;
        result.bands[k]+=power*(1-f);
        result.bands[k+1]+=power*f;
        if (i*Hz<500*N) result.low+=power;
        total+=power;
    }
    if (total<1) return {};
    result.low/=total;
    double cumulative=0;
    for (int k=0;k<int(result.bands.size());++k) {
        double& v=result.bands[k];
        v=std::sqrt(v/total);
        result.peak=std::max(result.peak,v);
        cumulative+=v*v;
        if (!result.base && cumulative>=.18) result.base=32*std::exp2(k/6.);
    }
    return result;
}

double resonanceLoss(const Resonances& ref,const Resonances& trial) {
    double loss=0;
    for (size_t i=0;i<ref.bands.size();++i) {
        double d=ref.bands[i]-trial.bands[i];
        loss+=d*d;
    }
    // Penalize a single dominant note when the original spreads its
    // energy across several modes.
    return loss+1.5*std::max(0.,trial.peak-ref.peak)
               +1.2*std::max(0.,ref.low-trial.low);
}

// A second view of the same audio, independent of the harmonic grid.
// Both candidate generators feed one joint final competition.
struct SpectrumJudge {
    struct Stage {int start; MetalFrame frame;};
    std::vector<Stage> stages;
    std::vector<Resonances> profiles;
    std::vector<Output> audio;
    double weight=0,pitchTrust=0;
    int key=0, count=0;
    explicit SpectrumJudge(Wave& w):pitchTrust(w.pitchTrust) {
        int ms=int(w.strikeAudio.size()/32);
        if (!ms || !w.strikePitch) return;
        if (ms<16) {
            w.strikeAudio.resize(512);
            ms=16;
        }
        for (int t:{0,56,120}) {
            if (t+64>ms) break;
            auto profile=resonances<2048,32000>([&](int i){return w.strikeAudio[t*32+i];});
            if (profile.base) profiles.push_back(profile);
            else break;
        }
        double low=0;
        for (auto& profile:profiles) low+=profile.low/profiles.size();
        weight=std::clamp((low-.035)*1.5,0.,1.);
        if (!profiles.empty()) weight+=.7*(1-weight)*pitchTrust;
        double hz=w.root*w.strikePitch/4096.;
        double base=profiles.empty() ? hz : std::clamp(profiles.front().base,40.,260.);
        double mix=weight*std::pow(1-w.harmonicWeight,3);
        double noiseHz=w.noiseRoot*w.strikePitch/4096.;
        double anchor=std::clamp(noiseHz+(base-noiseHz)*mix,40.,260.);
        // Blend in log-frequency space. A noisy recording with a stable
        // line still retains the same key on either side of a PCM cutoff.
        hz*=std::pow(anchor/hz,1-w.pitchTrust);
        w.root=hz*4096./w.strikePitch;
        hz=w.playbackHz(hz);
        key=int(std::round(64*(midi(hz)-mdxZero)));
        double peak=0;
        for (int t:{0,16,40,76,120,172}) {
            if (t+16>ms) break;
            auto frame=metalFrame<512,32000>([&](int i){return w.strikeAudio[t*32+i];});
            peak=std::max(peak,frame.rms);
            if (frame.rms>std::max(1.,.025*peak)) stages.push_back({t*rate/1000,frame});
        }
        if (stages.empty()) return;
        int length=stages.back().start+1024;
        if (weight>0) length=std::max(length,(int(profiles.size())-1)*rate*56/1000+4096);
        audio.resize(length);
    }
    Evaluation operator()(Patch p) {
        if (audio.empty()) return {0,0,p,0};
        ++count;
        render(p,key,audio.data(),int(audio.size()));
        double loss=0,loudest=0;
        for (const auto& stage:stages) {
            auto frame=metalFrame<1024,rate>([&](int i){return audio[stage.start+i].data[0];});
            loudest=std::max(loudest,frame.rms);
            loss+=metalLoss(stage.frame,frame,pitchTrust);
        }
        // MDX follows the sampled amplitude envelope. Fit the relative
        // band decay here, leaving the carrier release and ring intact.
        loss/=stages.size();
        // Check the gaps between FFT windows too. A brief sweep of
        // modulation depth can create a conspicuous bubbling sound.
        double movement=0,previous=0;
        int blocks=int(audio.size())/225;
        for (int j=0;j<blocks;++j) {
            double power=1,diff=1;
            for (int i=j*225+1;i<(j+1)*225;++i) {
                double x=audio[i].data[0],d=x-audio[i-1].data[0];
                power+=x*x;
                diff+=d*d;
            }
            double bright=10*std::log10(diff/power);
            if (j) movement+=std::pow(bright-previous,2);
            previous=bright;
        }
        loss+=.45*std::max(0.,std::sqrt(movement/(blocks-1))-.52);
        if (weight>0) {
            double spectral=0;
            for (int j=0;j<int(profiles.size());++j) {
                int offset=j*rate*56/1000;
                auto trial=resonances<4096,rate>([&](int i){return audio[offset+i].data[0];});
                spectral+=resonanceLoss(profiles[j],trial)/profiles.size();
            }
            loss=(1-weight)*loss+weight*spectral;
        }
        loss+=.4*std::max(0.,1-loudest/2500);
        return Evaluation{1-loss,0,p,loudest};
    }
};

void spectrumSeeds(const Wave& w,SpectrumJudge& audition,std::vector<Patch>& pool) {
    if (audition.audio.empty()) return;
    auto& profiles=audition.profiles;
    double hz=w.root*w.strikePitch/4096.;
    auto original=audition(w.noiseSeed);
    auto best=original;
    // Spend more of the search budget on dense spectra as evidence for
    // a harmonic grid weakens. Both sets of seeds are always represented.
    double density=1-w.harmonicWeight;
    std::minstd_rand random(731);
    auto pick=[&](int n){return int(random()%n);};
    for (int alg=0;alg<8;++alg) {
        Evaluation winner;
        auto test=[&](Patch p) {
            auto e=audition(p);
            if (e.score>winner.score) winner=e;
        };
        if (alg==w.noiseSeed.algorithm) winner=original;
        if (!profiles.empty()) {
            if (alg==7) {
                // Spread carriers across the measured energy quantiles.
                // Reserve one for the low end even on noisy attacks.
                constexpr double ratios[]={1,1.414214,1.5708,1.731};
                for (int n=0;n<8+int(24*density+.5);++n) {
                    Patch p;
                    p.algorithm=7;
                    p.feedback=pick(7);
                    auto& bands=profiles[n%profiles.size()].bands;
                    for (int i=0;i<4;++i) {
                        double q=(i+.1+pick(80)/100.)/4;
                        int k=0;
                        while (k<55 && q>bands[k]*bands[k]) {
                            q-=bands[k]*bands[k]; ++k;
                        }
                        double ratio=32*std::exp2(k/6.)/hz;
                        auto& o=p.op[i];
                        double bestError=1e9;
                        for (int dt=0;dt<4;++dt) {
                            int m=std::clamp(int(std::round(ratio/ratios[dt])),0,15);
                            double error=std::abs((m ? m : .5)*ratios[dt]-ratio);
                            if (error<bestError) {o.mul=m; o.dt2=dt; bestError=error;}
                        }
                        o.dt1=pick(8);
                        o.level=pick(8);
                        if (i>=2) {o.decay=11+pick(7); o.sl=1+pick(4);}
                    }
                    test(p);
                }
            }
            // Include additive and lightly modulated voices alongside the
            // noisy ones. The measured distribution decides which wins.
            for (int n=0;n<8+int(56*density+.5);++n) {
                Patch p;
                p.algorithm=alg;
                p.feedback=pick(8);
                for (int i=0;i<4;++i) {
                    auto& o=p.op[i];
                    o.mul=pick(5);
                    o.dt2=pick(4);
                    o.dt1=pick(8);
                    o.level=p.carrier(i) ? pick(16) : 18+pick(38);
                    if (&o==&p.mainCarrier()) {
                        o.level=0;
                        o.dt2=0;
                        o.mul=1+n%2;
                    } else if (n%3) {
                        o.decay=10+pick(11);
                        o.sl=1+pick(6);
                    }
                }
                test(p);
            }
            if (alg==4) {
                // Independent noise and pitched pairs can retain a
                // buried note without imposing harmonics on the noise.
                for (int depth:{5,12,20}) for (int balance:{-12,-6,0,6,12,18}) {
                    Patch p;
                    p.algorithm=4; p.feedback=7;
                    p.op[0]={13,depth,31,0,0,4,0,3,2};
                    p.op[2]={9,std::max(0,-balance),31,0,0,10,0,5,1};
                    p.op[1]={1,127};
                    p.op[3]={1,std::max(0,balance)};
                    test(p);
                }
                test(percussionPatch(w,false,130));
                test(percussionPatch(w,true,130));
            }
        }
        // Start with a noise path and a shorter metallic edge. Keep the
        // strongest carrier's envelope identical to the MDX gain model.
        for (int n=0;n<8+int(64*density+.5);++n) {
            auto p=w.noiseSeed;
            p.algorithm=alg;
            p.feedback=n%3 ? 7 : pick(7);
            for (int i=0;i<4;++i) {
                auto& o=p.op[i];
                if (p.carrier(i)) {
                    o=w.noiseSeed.mainCarrier();
                    if (&o!=&p.mainCarrier()) {
                        o.level=7+pick(18);
                        o.decay=12+pick(10);
                        o.sl=7;
                    }
                } else {
                    o=Operator{};
                    o.level=6+pick(27);
                    o.release=2;
                    if (i && n%4==1) {
                        o.decay=9+pick(11);
                        o.sl=1+pick(4);
                    }
                }
                o.mul=2+pick(14);
                if (!i && p.feedback>=6) o.mul=std::max(o.mul,8);
                o.dt1=pick(8);
                o.dt2=pick(4);
            }
            test(p);
        }
        pool.push_back(winner.patch);
        if (winner.score>best.score) best=winner;
    }
    for (int step:{4,1}) {
        for (int i=0;i<4;++i) {
            auto seed=best.patch;
            auto vary=[&](int Operator::*field,int value) {
                auto p=seed;
                p.op[i].*field=value;
                auto e=audition(p);
                if (e.score>best.score) best=e;
            };
            for (int sign:{-1,1}) {
                vary(&Operator::mul,std::clamp(seed.op[i].mul+sign*step,1,15));
                if (&seed.op[i]!=&seed.mainCarrier())
                    vary(&Operator::level,std::clamp(seed.op[i].level+sign*step,0,60));
            }
            for (int dt=0;dt<4;++dt) vary(&Operator::dt2,dt);
            if (!seed.carrier(i)) {
                // Compare stable wash with a falling high-frequency edge.
                for (int dr:{0,11,15,19}) {
                    auto p=seed;
                    if (dr && p.feedback>=6) continue;
                    p.op[i].decay=dr;
                    p.op[i].sl=2;
                    auto e=audition(p);
                    if (e.score>best.score) best=e;
                }
            }
        }
    }
    pool.push_back(best.patch);
}

// All final comparisons use YM2151 register writes, not the seed model.
// Allocate a fresh chip per trial so phase, feedback and EG never leak.
struct Audition {
    const Target& target;
    int key, count=0;
    double strikeHz=0, noteHz=0;
    Strike original{};
    using Table=std::array<std::array<float,harmonics>,frameSize>;
    Table sine,cosine;
    std::array<float,frameSize> window;
    Audition(const Target& t,double hz,const Wave& w):target(t) {
        // Keep enough cycles in the analysis window and avoid aliasing the
        // highest partials. Octave folding preserves the pitch class.
        key=int(std::round(64*(midi(hz)-mdxZero)));
        hz=440*std::exp2((key/64.+mdxZero-69)/12);
        noteHz=hz;
        if (!w.strikeSamples.empty()) {
            strikeHz=hz;
            original=strikeProfile(int(w.strikeSamples.size()),32000*hz/w.root,hz,
                [&](int i){return w.strikeSamples[i];});
        }
        for (int i=0;i<frameSize;++i) {
            window[i]=float(.5-.5*std::cos(2*pi*i/(frameSize-1)));
            for (int h=1;h<=harmonics;++h) {
                double angle=2*pi*i*h*hz/rate;
                sine[i][h-1]=float(std::sin(angle));
                cosine[i][h-1]=float(std::cos(angle));
            }
        }
    }
    // Compare the strongest resolved non-harmonic line at this stage.
    // Use the same three-bin Hann estimator as the BRR analysis, scaled
    // to the audition key. Do not reward broadband energy or integer peaks.
    double partialScore(Partial wanted,const Output* samples,
                        double power,double coherent) const {
        if (power<1) return -.32;
        double scale=frameSize*noteHz/rate;
        double center=wanted.ratio*scale;
        if (center>=frameSize/2-2) return -.32*(1-coherent);
        std::array<std::complex<double>,frameSize> bins;
        for (int i=0;i<frameSize;++i) bins[i]=samples[i].data[0]*window[i];
        fft(bins.data(),frameSize);
        double width=std::min(.28,.04+.023*wanted.ratio);
        double best=0;
        int lo=std::max(2,int(center-width*scale)-1);
        int hi=std::min(frameSize/2-2,int(center+width*scale)+1);
        for (int i=lo;i<=hi;++i) {
            double l=std::abs(bins[i-1]), c=std::abs(bins[i]), r=std::abs(bins[i+1]);
            if (c<=l || c<r) continue;
            double ratio=(i+2*(r-l)/(l+2*c+r))/scale;
            if (std::abs(ratio-std::round(ratio))<.09) continue;
            double amplitude=std::sqrt(2*(l*l+c*c+r*r)/(frameSize*power));
            double error=(ratio-wanted.ratio)/width;
            double proximity=std::max(0.,1-error*error);
            double a=wanted.amplitude;
            best=std::max(best,proximity*amplitude*(2*a-amplitude));
        }
        // A matching partial accounts for power missing from integer bins.
        return best-wanted.amplitude*wanted.amplitude-.32*std::max(0.,1-coherent-best);
    }
    Evaluation operator()(Patch p,bool reference=false) {
        ++count;
        constexpr int start[]={0,rate*40/1000,rate*120/1000};
        std::array<ymfm::ym2151::output_data,start[2]+frameSize> audio;
        render(p,key,audio.data(),int(audio.size()));
        double score=0,match=0,loudest=0;
        for (int j=0;j<3;++j) {
            std::array<float,harmonics> re{},im{};
            double power=0;
            for (int i=0;i<frameSize;++i) {
                float x=audio[start[j]+i].data[0]*window[i];
                power+=x*x;
                for (int h=0;h<harmonics;++h) {
                    re[h]+=x*cosine[i][h];
                    im[h]+=x*sine[i][h];
                }
            }
            Spectrum bins{};
            for (int h=0;h<harmonics;++h) bins[h]=std::hypot(re[h],im[h]);
            double amp=unit(bins);
            double coherent=std::min(1.,amp*std::sqrt(3./(frameSize*std::max(power,1.))));
            double rms=std::sqrt(power*8/(3*frameSize));
            loudest=std::max(loudest,rms);
            constexpr double weight[]={.24,.32,.44};
            double body=target.similarity(bins,target.body);
            double stage=target.similarity(bins,target.stages[j]);
            double extra=target.offGrid[j].ratio ?
                partialScore(target.offGrid[j],audio.data()+start[j],power,coherent) :
                -.32*(1-coherent);
            score+=weight[j]*(.55*stage+.45*body+extra);
            match+=weight[j]*dot(bins,target.body);
        }
        // 8192/sqrt(2) is the nominal RMS of one full-scale operator.
        // Avoid near-cancelling carriers that normalize to a deceptive fit.
        score-=.25*std::max(0.,1-loudest/2000);
        if (!reference) p.trim=std::clamp(-tl(std::max(1.,loudest)/5792.),0.,16.);
        if (strikeHz) {
            auto profile=strikeProfile(int(audio.size()),rate,strikeHz,
                [&](int i){return audio[i].data[0];});
            score-=.045*strikeDistance(original,profile);
        }
        return {score,match,p,loudest};
    }
};
} // namespace

void searchOpm(Wave& w,double hz,bool halfRate,FitMode mode) {
    if (hz<=0 || w.root<=0) return;
    Target target(w);
    double confidence=std::clamp((w.periodicity-.15)/.78,0.,1.);
    // Bound both contributions away from zero. Even a stable pitched
    // sound competes on its noise floor, and vice versa.
    double grid=std::min(1.,dot(target.body,target.body));
    w.harmonicWeight=.01+.98*grid*confidence*confidence*(3-2*confidence);
    if (!grid) target.body[0]=1;
    double root=w.root;
    SpectrumJudge spectral(w);
    hz*=w.root/root;
    static const Bank bank;
    bool bass=w.strikeHarmonic>=24;
    while (hz<(bass ? 32 : 180)) hz*=2;
    while (hz>720) hz*=.5;
    double secondaryHz=hz<360 ? hz*2 : hz*.5;
    // Test the same pitch class in two registers. DT1, feedback and
    // phase relationships can produce a good fit at only one frequency.
    auto primary=std::make_unique<Audition>(target,hz,w);
    auto secondary=std::make_unique<Audition>(target,secondaryHz,w);
    auto audition=[&](Patch p,bool original=false) {
        // DT1 narrows or widens the just third towards the recorded
        // interval. Only touch carriers of the two detected notes.
        if (w.thirdDetune && !p.keyShift) {
            int upper=std::abs(w.thirdDetune);
            for (int i=0;i<4;++i) {
                auto& op=p.op[i];
                if (!p.carrier(i) || op.dt2 || (op.mul!=upper && op.mul!=upper-1)) continue;
                op.dt1=((op.mul==upper)==(w.thirdDetune>0)) ? 7 : 3;
            }
        }
        auto a=(*primary)(p,original);
        auto b=(*secondary)(p,original);
        a.score=.65*a.score+.35*b.score;
        a.cosine=.65*a.cosine+.35*b.cosine;
        a.rms=.65*a.rms+.35*b.rms;
        a.patch.trim=std::max(a.patch.trim,b.patch.trim);
        return a;
    };
    auto reference=audition(w.patch,true);
    Evaluation best=reference;
    std::vector<Patch> pool;
    spectrumSeeds(w,spectral,pool);
    pool.push_back(percussionPatch(w,false,130));
    pool.push_back(percussionPatch(w,true,130));
    pool.push_back(w.noiseSeed);
    auto slap=slapPatch(w.strikeHarmonic);
    if (mode==FitMode::Auto) {
        pool.push_back(slap);
        pool.push_back(guitarPatch());
    }
    auto envelope=w.patch.mainCarrier();
    for (int alg=0;alg<algorithms;++alg) {
        auto top=shortlist(bank,target,alg,halfRate);
        Evaluation winner;
        for (const auto& candidate:top) {
            auto e=audition(realize(candidate.seed,envelope,halfRate));
            if (e.score>winner.score) winner=e;
        }
        // Compete on both sustained colour and the change during attack.
        auto seed=winner.patch;
        for (int variation=0;variation<10;++variation) {
            if (alg==7 && variation!=4 && variation!=8 && variation!=9) continue;
            auto p=seed;
            for (int i=0;i<4;++i) {
                auto& o=p.op[i];
                if (variation<3 && !p.carrier(i)) {
                    o.sl=variation+1;
                    o.level=std::max(10,o.level-o.sl*4);
                    o.decay=variation==1 ? 14 : 18;
                } else if (variation==3 && !p.carrier(i)) {
                    o.attack=16;
                } else if (variation==4) {
                    o.dt1=i%2 ? 5 : 1;
                } else if (variation>=5 && variation<=7 && !p.carrier(i)) {
                    o.dt2=variation-4;
                } else if (variation==8 && p.carrier(i) && &o!=&p.mainCarrier() && o.level>0) {
                    // Transient-only partials on parallel carriers.
                    o.attack=31; o.sl=6; o.decay=17;
                } else if (variation==9 && p.carrier(i) && &o!=&p.mainCarrier() && o.level>0) {
                    o.attack=15;
                }
            }
            auto e=audition(p);
            if (e.score>winner.score) winner=e;
        }
        if ((alg==4 || alg==6) && !halfRate) {
            auto line=*std::max_element(target.offGrid.begin(),target.offGrid.end(),
                [](Partial a,Partial b){return a.amplitude<b.amplitude;});
            if (line.ratio) {
                auto compete=[&](Patch p) {
                    auto e=audition(p);
                    if (e.score>winner.score) winner=e;
                };
                if (alg==6) {
                    // A shifted upper sideband often lies closer to the
                    // measured peak than any single DT2 carrier. Keep two
                    // independent carriers for the other strong harmonics.
                    constexpr double ratios[]={1,1.414214,1.5708,1.731};
                    for (int dt=1;dt<=3;++dt) {
                        int m=std::clamp(int(std::round((line.ratio-1)/ratios[dt])),1,15);
                        if (std::abs(1+m*ratios[dt]-line.ratio)>.2) continue;
                        for (int depth:{29,32,35,38}) for (int decay:{0,12,16}) {
                            Patch p;
                            p.algorithm=6;
                            p.op[0]={m,depth,31,decay,0,12,decay ? 2 : 0,0,dt};
                            p.op[2]=envelope;
                            p.op[2].mul=1;
                            p.op[2].level=0;
                            auto bins=target.body;
                            bins[0]=0;
                            for (int i:{1,3}) {
                                int h=int(std::max_element(bins.begin(),bins.begin()+15)-bins.begin());
                                p.op[i]=p.op[2];
                                p.op[i].mul=h+1;
                                p.op[i].level=std::clamp(int(std::round(tl(std::max(.001,bins[h])))),2,100);
                                bins[h]=0;
                            }
                            compete(p);
                        }
                    }
                } else {
                    // Audition both drum templates without changing the note
                    // or PCM routing. Then tune the snare's bright pair while
                    // keeping an independent fundamental on C2.
                    compete(percussionPatch(w,true,130));
                    auto drum=percussionPatch(w,false,130);
                    compete(drum);
                    drum.op[1]={1,127};
                    drum.op[3]=envelope;
                    drum.op[3].mul=1;
                    drum.op[3].level=0;
                    constexpr double ratios[]={1,1.414214,1.5708,1.731};
                    for (int dt=1;dt<=3;++dt) {
                        int mul=std::clamp(int(std::round(line.ratio/ratios[dt])),1,15);
                        int level=int(std::round(tl(line.amplitude)));
                        for (int depth:{18,32,48,127}) for (int shift:{-3,0,3})
                            for (int decay:{0,14,19}) {
                                auto p=drum;
                                p.op[0].level=depth;
                                p.op[2]={mul,std::clamp(level+shift,2,60),31,decay,0,
                                         envelope.release,decay ? 6 : 0,0,dt};
                                compete(p);
                            }
                    }
                }
            }
        }
        if (bass && alg==0 && mode==FitMode::Auto) {
            // Use the old serial patch as one starting point. Fit the
            // metallic component's frequency, depth and decay to this BRR.
            auto dedicated=audition(slap);
            if (dedicated.score>winner.score) winner=dedicated;
            for (int ratio:{6,8,10,12,15}) for (int level:{29,34,39,44,49})
                for (int decay:{10,13,16}) {
                    auto p=slap;
                    p.op[2].mul=ratio;
                    p.op[2].level=level;
                    p.op[2].decay=decay;
                    auto e=audition(p);
                    if (e.score>winner.score) winner=e;
                }
            // Experiment with a delayed string strike and inharmonic
            // sidebands. Keep the fundamental carrier at its original key.
            auto serial=winner.patch;
            if (serial.keyShift==12) {
                for (int attack:{14,17,21,31}) for (int dt:{0,1,2,3})
                    for (int shift:{-3,0,3}) {
                        auto p=serial;
                        auto& edge=p.op[2];
                        edge.attack=attack;
                        edge.dt2=dt;
                        edge.level=std::clamp(edge.level+shift,0,127);
                        auto e=audition(p);
                        if (e.score>winner.score) winner=e;
                    }
            }
        }
        if (bass && alg==4) {
            // Independent short high-frequency pair over a pitched body.
            for (int ratio:{5,9,13}) for (int depth:{18,25,32})
                for (int level:{7,14,21}) for (int decay:{13,17,21}) {
                    auto p=seed;
                    p.op[0]={halfRate ? 0 : 1,40};
                    p.op[2].mul=halfRate ? 0 : 1;
                    p.op[2].level=0;
                    p.op[1]={ratio,depth};
                    p.op[3]={std::clamp(w.strikeHarmonic/4,1,15),level,31,decay,10,12,12};
                    auto e=audition(p);
                    if (e.score>winner.score) winner=e;
                }
        }
        pool.push_back(winner.patch);
        if (winner.score>best.score) best=winner;
    }
    // Final register-level refinement on the actual chip.
    for (int step:{2,1}) {
        for (int i=0;i<4;++i) {
            Patch seed=best.patch;
            for (int sign:{-1,1}) {
                auto p=seed;
                int level=p.op[i].level+sign*step;
                if (level<0 || level>127) continue;
                p.op[i].level=level;
                auto e=audition(p);
                if (e.score>best.score) best=e;
            }
        }
    }
    pool.push_back(best.patch);
    // Every finalist is clocked at both harmonic analysis pitches and
    // at the key of the captured strike. Never compare scores from the
    // separate shortlisting passes directly.
    w.algorithmScores.fill(-1e9);
    auto joint=[&](Patch p,bool original=false) {
        auto h=audition(p,original);
        auto f=spectral(h.patch);
        double mix=spectral.audio.empty() ? 1. : w.harmonicWeight;
        h.score=mix*h.score+(1-mix)*f.score;
        if (!original) {
            double trim=std::clamp(-tl(std::max(1.,f.rms)/std::max(1.,reference.rms)),0.,12.);
            h.patch.trim=mix*h.patch.trim+(1-mix)*trim;
        }
        auto& high=w.algorithmScores[p.algorithm];
        high=std::max(high,h.score);
        return h;
    };
    best=joint(w.patch,true);
    w.referenceScore=best.score;
    for (auto& patch:pool) {
        if (halfRate && patch.keyShift!=12) continue;
        auto e=joint(patch);
        if (e.score>best.score+.00001) best=e;
    }
    w.patch=best.patch;
    w.match=best.cosine;
    w.fitScore=best.score;
    w.auditions=primary->count+secondary->count+spectral.count;
}
} // namespace fm
