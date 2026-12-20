#include "opna.hpp"
#include <ymfm_opn.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <random>
#include "fft.hpp"
#include "s98.hpp"

namespace player {
namespace {
constexpr int clockHz=7987200, chipRate=clockHz/48, rate=44100;
constexpr int ssg=6, adpcm=9, drums=10, channels=16;
constexpr uint8_t rhythmBank[]={
#include "../third_party/2608modoki2/rhythm.inc"
};
static_assert(sizeof(rhythmBank)==8192);

// Keep the original pitch on melodic percussion. Only route short, dry
// snare strokes to the rim and strongly aperiodic metal sounds to HH/TOP.
int drum(const fm::Wave& w,const fm::Note& note) {
    int ms=int(note.points.size())*fm::stepMs;
    if (w.route=="PCM-kick") return 0;
    if (w.route=="PCM-snare") return ms<=65 && w.brightness>.55 ? 5:1;
    if (w.route=="PCM-tom") return 4;
    if (w.kind=="metal" && w.route=="FM" && w.wash()>.65 && w.harmonicWeight>0 && w.harmonicWeight<.15)
        return ms<145 ? 3:2;
    return -1;
}
int priority(const fm::Wave& w) {
    if (w.route.find("PCM-voice")==0) return 3;
    if (w.route=="PCM-hit" || w.route=="PCM-snare") return 2;
    if (w.route=="PCM-kick") return 1;
    return 0;
}

// A sampled drum may have been classified as a pitched tone before
// the PCM pass. Conversely some short calls initially look like metal.
bool noiseDrum(const fm::Wave& w) {
    if (w.route.find("PCM-voice")==0) return false;
    return w.kind=="metal" || w.kind=="snare" || w.kind=="kick" ||
           w.route=="PCM-tom" || w.route=="PCM-snare" || w.route=="PCM-kick";
}

// Compare the harmonic amplitudes with the odd 1/n series of a square.
// A sine alone correlates well too, so require a third harmonic.
double squareFit(const fm::Wave& w) {
    if (w.kind!="tone" || w.periodicity<.45 || w.spectrum[0]<.3) return 0;
    double dot=0,norm=0;
    for (int i=0;i<fm::harmonics;i+=2) {
        dot+=w.spectrum[i]/(i+1);
        norm+=1./((i+1)*(i+1));
    }
    double third=w.spectrum[2]/w.spectrum[0];
    return dot/std::sqrt(norm)*std::clamp(third/.20,.6,1.);
}

// OPNA FM can recover a strong upper partial with operator multiples.
// The SSG has only its square-wave period. Follow an isolated partial
// when the apparent fundamental and all intervening harmonics are absent.
int squareMultiple(const fm::Wave& w) {
    if (w.kind!="tone" || w.periodicity<.6) return 1;
    for (int i=0;i<fm::harmonics;++i) {
        if (w.spectrum[i]>.94) return i+1;
        if (w.spectrum[i]>.08) break;
    }
    return 1;
}

struct Sample {
    int offset=-1;
    fm::Bytes data;
    double rms=1;
    // Yamaha Delta-T: high nibble first, predictor restarts at every key-on.
    void encode(const std::vector<short>& raw) {
        int peak=1,value=0,step=127;
        for (int v:raw) peak=std::max(peak,std::abs(v));
        data.resize(((raw.size()+1)/2+2+31)&~size_t(31));
        double energy=0;
        double ring[320]{};
        for (size_t i=0;i<2*data.size();++i) {
            int target=i<raw.size() ? raw[i]*27000/peak : 0;
            int diff=target-value;
            int mag=std::min(7,std::abs(diff)*4/step);
            int delta=(2*mag+1)*step/8;
            value=std::clamp(value+(diff<0 ? -delta:delta),-32768,32767);
            constexpr int scale[]={57,57,57,57,77,102,128,153};
            step=std::clamp(step*scale[mag]/64,127,24576);
            data[i/2]|=(mag+(diff<0 ? 8:0))<<((i&1)?0:4);
            energy+=double(value)*value-ring[i%320];
            ring[i%320]=double(value)*value;
            rms=std::max(rms,std::sqrt(energy/320));
        }
    }
};

struct Event {
    const fm::Note* note;
    int start,end;
    double peak,fit;
    int rank,track;
    bool tomBody=false;
};
using Lane=std::vector<Event>;
}

struct Opna::Impl : ymfm::ymfm_interface {
    fm::Song song;
    std::vector<Sample> samples;
    std::vector<int> multiples;
    std::array<Lane,channels> lanes;
    std::array<size_t,channels> index{};
    std::array<const Event*,channels> playing{};
    MdxPlayerState view{};
    fm::Bytes bank;
    S98* log=nullptr;
    ymfm::ym2608 chip;
    int64_t frame=0;
    int nextStep=0,phase=0;
    int noiseMask=0;
    std::array<double,3> noiseBias{};
    double gain=1,dc=0;
    uint8_t ymfm_external_read(ymfm::access_class type,uint32_t addr) override {
        if (type==ymfm::ACCESS_ADPCM_A && addr<sizeof(rhythmBank)) return rhythmBank[addr];
        return type==ymfm::ACCESS_ADPCM_B && addr<bank.size() ? bank[addr]:0;
    }
    void reg(int addr,int val) {
        if (log) { log->write(addr,val); return; }
        int port=addr>=256 ? 2:0;
        chip.write(port,uint8_t(addr));
        chip.write(port+1,uint8_t(val));
    }

    Impl(fm::Song&& s,const fm::IsolatedSamples& raw,bool rhythm):song(std::move(s)),samples(raw.size()),chip(*this) {
        chip.set_fidelity(ymfm::OPN_FIDELITY_MIN);
        for (auto& w:song.waves) multiples.push_back(squareMultiple(w));
        // Give each sample a stable preference based on its register in
        // this song. A low square's exposed odd harmonics can overwhelm
        // bass lines. Reserve SSG for them only on unavoidable overflow.
        std::vector<std::vector<double>> keys(song.waves.size());
        for (const auto& track:song.tracks) for (const auto& n:track) {
            if (n.points.empty()) continue;
            keys[n.wave].push_back(song.waves[n.wave].root*multiples[n.wave]*
                                   n.points[n.points.size()/3].pitch/4096.);
        }
        std::vector<double> preference(song.waves.size());
        for (size_t i=0;i<keys.size();++i) if (!keys[i].empty()) {
            auto& k=keys[i];
            std::sort(k.begin(),k.end());
            double hz=k[k.size()/5];
            preference[i]=std::clamp((hz-120.)/125.,0.,1.);
        }
        std::vector<Event> events;
        std::vector<double> peaks;
        for (int ch=0;ch<8;++ch) for (const auto& n:song.tracks[ch]) {
            if (n.points.empty()) continue;
            auto& w=song.waves[n.wave];
            int rank=n.slot>=0 && n.slot<int(raw.size()) && !raw[n.slot].empty() ? priority(w):0;

            double power=0,peak=0;
            for (int i=0;i<int(n.points.size());++i) {
                power+=n.fmPower(i);
                if (i>=5) power-=n.fmPower(i-5);
                peak=std::max(peak,std::sqrt(std::max(0.,power)/5));
            }
            peaks.push_back(peak);
            // Percussion and sample fallbacks need FM more than pitched
            // lines do when the six channels fill up.
            double fit=w.kind=="tone" && n.slot<0 ? squareFit(w):-1.;
            if (fit<0 && !rank && w.kind!="metal") fit=-.5;
            // On unavoidable overflow prefer a hat/crash over a drum
            // whose identity depends on the pitch of its body.
            if (noiseDrum(w) && w.kind=="metal") fit=-.25;
            if (fit>=0) fit=fit*preference[n.wave]-.65*(1-preference[n.wave]);
            int d=rhythm ? drum(w,n):-1;
            events.push_back({&n,n.start,n.end(),peak,fit,d>=0 ? 10+d:rank,ch});
        }
        if (!peaks.empty()) {
            std::sort(peaks.rbegin(),peaks.rend());
            gain=2200/std::max(1.,peaks[peaks.size()/100]);
        }
        std::stable_sort(events.begin(),events.end(),[](const Event& a,const Event& b){
            if (a.start!=b.start) return a.start<b.start;
            if (a.rank!=b.rank) return a.rank>b.rank;
            return a.fit>b.fit;
        });
        // Allocate physical RAM once, highest priority first. No sample
        // swapping at key-on: the same offsets must work in the S98 stream.
        for (int rank=3;rank>0;--rank) for (auto& e:events) if (e.rank==rank) {
            reserveSample(e.note->slot,raw);
        }
        Lane notes;
        for (auto e:events) {
            if (e.rank>=drums) {
                auto& lane=lanes[e.rank];
                if (!lane.empty() && lane.back().start==e.start) {
                    if (lane.back().peak>=e.peak) continue;
                    lane.pop_back();
                }
                if (!lane.empty()) lane.back().end=std::min(lane.back().end,e.start);
                lane.push_back(e);
                continue;
            }
            if (e.rank && samples[e.note->slot].offset<0) e.rank=0;
            auto& bus=lanes[adpcm];
            if (e.rank && (bus.empty() || bus.back().end<=e.start)) bus.push_back(e);
            else if (e.rank && e.rank>bus.back().rank) {
                auto tail=bus.back();
                bus.back().end=tail.start=e.start;
                bus.push_back(e);
                notes.push_back(tail);
            } else notes.push_back(e);
        }
        // Reserve snares before toms, including their tails and bank space.
        fillDrumGaps(lanes[drums+1],raw);
        const auto allToms=lanes[drums+4];
        fillDrumGaps(lanes[drums+4],raw);
        thinChords(notes);
        route(notes);
        // Only audition voices that really use an OPNA FM lane.
        std::vector<bool> done(song.waves.size());
        for (int i=0;i<ssg;++i) for (auto& e:lanes[i]) {
            int id=e.note->wave;
            if (done[id]) continue;
            done[id]=true;
            adaptNoise(song.waves[id],keys[id]);
        }
        layerToms(allToms);
    }

    bool reserveSample(int slot,const fm::IsolatedSamples& raw) {
        if (slot<0 || slot>=int(raw.size()) || raw[slot].empty()) return false;
        auto& sample=samples[slot];
        if (sample.offset==-1) {
            sample.encode(raw[slot]);
            if (bank.size()+sample.data.size()>256*1024) sample.offset=-2;
            else {
                sample.offset=int(bank.size());
                bank.insert(bank.end(),sample.data.begin(),sample.data.end());
            }
        }
        return sample.offset>=0;
    }

    void fillDrumGaps(Lane& strokes,const fm::IsolatedSamples& raw) {
        // Voice and orchestra hits already own their RAM and playback slots.
        // Keep each stroke on one device, including its attack. Rim stays RHY.
        if (strokes.empty()) return;
        auto& bus=lanes[adpcm];
        Lane fallback,extra;
        auto next=bus.begin();
        for (const auto& original:strokes) {
            auto hit=original;
            while (next!=bus.end() && next->end<=hit.start) ++next;
            int slot=hit.note->slot;
            if (slot>=0 && slot<int(raw.size())) {
                constexpr int frames=32*fm::stepMs;
                hit.end=std::min(hit.end,hit.start+int((raw[slot].size()+frames-1)/frames));
            }
            if (hit.end<=hit.start || (next!=bus.end() && next->start<hit.end) ||
                !reserveSample(slot,raw)) {
                fallback.push_back(original);
            } else {
                hit.rank=1;
                extra.push_back(hit);
            }
        }
        strokes.swap(fallback);
        auto split=bus.size();
        bus.insert(bus.end(),extra.begin(),extra.end());
        std::inplace_merge(bus.begin(),bus.begin()+split,bus.end(),
            [](const Event& a,const Event& b){return a.start<b.start;});
    }

    void layerToms(const Lane& allToms) {
        const auto& toms=lanes[drums+4];
        if (toms.empty() || allToms.size()<2) return;
        // Compare strikes of the same sample at a fixed age. A pitch dive
        // within a single strike (even with different gates) is not a fill.
        struct Range { int low=16384,high=0; };
        std::vector<Range> pitch(song.waves.size());
        constexpr int probe=12/fm::stepMs;
        for (auto& hit:allToms) {
            if (hit.end-hit.start<=probe) continue;
            int p=hit.note->points[probe].pitch;
            if (!p) continue;
            auto& r=pitch[hit.note->wave];
            r.low=std::min(r.low,p);
            r.high=std::max(r.high,p);
        }
        // Only use gaps left by the final FM assignment. The rhythm lane
        // already cuts each hit off at the next one, so layers cannot overlap.
        std::array<Lane,ssg> layers;
        for (auto hit:toms) {
            auto& r=pitch[hit.note->wave];
            if (r.high<r.low*std::exp2(.8/12.) || song.waves[hit.note->wave].root<=0) continue;
            int limit=std::min(hit.end,hit.start+160/fm::stepMs);
            int best=-1,end=hit.start;
            for (int ch=0;ch<ssg;++ch) {
                auto& lane=lanes[ch];
                auto next=std::lower_bound(lane.begin(),lane.end(),hit.start,
                    [](const Event& e,int t){return e.end<=t;});
                int until=next==lane.end() ? limit:std::min(limit,next->start);
                if (until>end) { best=ch; end=until; }
                if (end==limit) break;
            }
            if (end-hit.start<32/fm::stepMs) continue;
            hit.end=end;
            hit.tomBody=true;
            layers[best].push_back(hit);
        }
        for (int ch=0;ch<ssg;++ch) if (!layers[ch].empty()) {
            auto& lane=lanes[ch];
            auto old=lane.size();
            lane.insert(lane.end(),layers[ch].begin(),layers[ch].end());
            std::inplace_merge(lane.begin(),lane.begin()+old,lane.end(),
                [](const Event& a,const Event& b){return a.start<b.start;});
        }
    }

    static const fm::Patch& tomPatch() {
        // Single sine carrier. The built-in rhythm already supplies the attack.
        static const auto body=[] {
            fm::Patch p;
            p.algorithm=7;
            for (int i=0;i<3;++i) p.op[i].level=127;
            p.op[3].release=15;
            return p;
        }();
        return body;
    }

    // A seventh copy of the same soft FM patch stands out distinctly
    // on square wave. Only trim homogeneous overflow, leaving unrelated
    // parts, genuine square patches and ADPCM arbitration alone.
    static void thinChords(Lane& notes) {
        std::array<Event*,8> held{};
        for (auto& e:notes) {
            held[e.track]=&e;
            if (e.fit<0 || e.fit>=.80) continue;
            std::array<Event*,8> group{};
            int n=0;
            for (auto a:held)
                if (a && a->end>e.start && a->note->wave==e.note->wave)
                    group[n++]=a;
            if (n<=ssg) continue;

            // Protect the outer voices and the louder lead. Drop a
            // quieter delayed unison first, otherwise a soft inner part.
            std::array<double,8> pitch{};
            double low=1e9,high=0;
            for (int i=0;i<n;++i) {
                auto note=group[i]->note;
                pitch[i]=note->points[e.start-note->start].pitch;
                low=std::min(low,pitch[i]);
                high=std::max(high,pitch[i]);
            }
            double best=1e30;
            Event* omit=nullptr;
            for (int i=0;i<n;++i) {
                auto a=group[i];
                double cost=a->peak;
                if (pitch[i]==low || pitch[i]==high) cost*=2;
                for (int j=0;j<n;++j) {
                    if (i==j || std::abs(pitch[i]-pitch[j])>.012*pitch[i]) continue;
                    if (a->peak<group[j]->peak ||
                        (a->peak==group[j]->peak && a->start>group[j]->start)) {
                        cost*=.1;
                        break;
                    }
                }
                if (cost<best) {best=cost; omit=a;}
            }
            // Retain the portion already heard before the overlap.
            omit->end=e.start;
        }
        notes.erase(std::remove_if(notes.begin(),notes.end(),
            [](const Event& e){return e.start>=e.end;}),notes.end());
    }

    // Evaluate the actual chords left after ADPCM arbitration. First try a
    // single FM/SSG choice for every instrument for the entire song.
    void route(const Lane& notes) {
        const int waves=int(song.waves.size());
        std::vector<bool> square(waves*8);
        std::vector<double> fit(waves,-1);
        std::vector<int> count(waves);
        std::map<std::vector<int>,int> chords;
        std::array<const Event*,8> active{};
        for (size_t i=0;i<notes.size();++i) {
            const auto& e=notes[i];
            int w=e.note->wave;
            fit[w]=e.fit;
            ++count[w];
            active[e.track]=&e;
            if (i+1<notes.size() && notes[i+1].start==e.start) continue;
            std::vector<int> chord;
            for (auto a:active) if (a && a->end>e.start)
                chord.push_back(a->note->wave*8+a->track);
            if (chord.size()>3) ++chords[chord];
        }

        std::vector<int> tones;
        for (int w=0;w<waves;++w) if (fit[w]>=0) tones.push_back(w);
        auto assign=[&](int w,bool value) {
            std::fill_n(square.begin()+8*w,8,value);
        };
        for (int w:tones) assign(w,fit[w]>=.91);
        auto conflicts=[&]() {
            int loss=0;
            for (auto& [chord,n]:chords) {
                int q=0;
                for (int id:chord) q+=square[id];
                loss+=n*(std::max(0,q-3)+std::max(0,int(chord.size())-q-6));
            }
            return loss;
        };
        // Prefer a fixed solution when possible. For infeasible chords,
        // weigh a few overflow notes against moving a whole unsuitable
        // instrument to square waves. Drums are never nominated for SSG.
        struct Cost {
            int overflow;
            double mismatch;
            bool operator<(const Cost& other) const {
                if ((!overflow)!=(!other.overflow)) return !overflow;
                return overflow+.5*mismatch < other.overflow+.5*other.mismatch;
            }
        };
        auto score=[&]() {
            double cost=0;
            for (int w:tones) if (square[8*w]!=(fit[w]>=.91))
                cost+=std::abs(fit[w]-.91)*std::sqrt(count[w]);
            return Cost{conflicts(),cost};
        };
        auto best=score();
        if (best.overflow && tones.size()<=14 && (chords.size()<<tones.size())<=2000000) {
            auto winner=square;
            for (unsigned mask=0;mask<(1u<<tones.size());++mask) {
                for (size_t i=0;i<tones.size();++i) assign(tones[i],(mask>>i)&1);
                auto trial=score();
                if (trial<best) { best=trial; winner=square; }
            }
            square=winner;
        } else if (best.overflow) {
            // Bound work on large banks. Greedily fix the most conflicts.
            for (int pass=0;pass<16 && best.overflow;++pass) {
                int change=-1;
                for (int w:tones) {
                    assign(w,!square[8*w]);
                    auto trial=score();
                    assign(w,!square[8*w]);
                    if (trial<best) { best=trial; change=w; }
                }
                if (change<0) break;
                assign(change,!square[8*change]);
            }
        }
        // If a polyphonic patch must be split, prefer stable SPC parts,
        // but avoid separating two tracks alternating the same melody.
        if (best.overflow) {
            std::vector<int> previous(waves,-1),alternations(8*waves);
            for (auto& e:notes) {
                int w=e.note->wave,id=8*w+e.track;
                if (previous[w]>=0 && previous[w]!=id) {
                    ++alternations[previous[w]];
                    ++alternations[id];
                }
                previous[w]=id;
            }
            for (int w:tones) for (int id=w*8;id<w*8+8;++id) {
                if (alternations[id]>=best.overflow) continue;
                square[id].flip();
                int trial=conflicts();
                if (trial+alternations[id]<best.overflow) best.overflow=trial;
                else square[id].flip();
            }
        }
        // For the remaining crowded chords, reserve FM for percussion.
        // Plan any exception over its entire note before emitting lanes.
        std::vector<bool> useSquare;
        for (auto& e:notes) useSquare.push_back(square[8*e.note->wave+e.track]);
        if (best.overflow) {
            std::vector<int> total(notes.size()),used(notes.size());
            std::vector<size_t> end;
            for (size_t i=0;i<notes.size();++i) {
                size_t j=i;
                for (;j<notes.size() && notes[j].start<notes[i].end;++j) {
                    ++total[j];
                    used[j]+=useSquare[i];
                }
                end.push_back(j);
            }
            std::array<size_t,8> held;
            held.fill(notes.size());
            for (size_t i=0;i<notes.size();++i) {
                held[notes[i].track]=i;
                bool toSSG=total[i]-used[i]>6;
                if (!toSSG && used[i]<=3) continue;
                size_t pick=i;
                double bestFit=-10;
                for (size_t k:held) {
                    if (k>=notes.size() || end[k]<=i || useSquare[k]==toSSG) continue;
                    double merit=toSSG ? notes[k].fit : -notes[k].fit;
                    if (merit<=bestFit) continue;
                    // Do not undo a previously satisfied capacity limit.
                    size_t j=k;
                    while (j<i && (toSSG ? used[j]<3 : total[j]-used[j]<6)) ++j;
                    if (j==i) { pick=k; bestFit=merit; }
                }
                useSquare[pick]=toSSG;
                for (size_t j=pick;j<end[pick];++j) used[j]+=toSSG ? 1:-1;
            }
        }

        // Each note now fits on a free lane until key-off.
        for (size_t i=0;i<notes.size();++i) {
            int first=useSquare[i] ? ssg:0;
            int last=useSquare[i] ? adpcm:ssg;
            for (int ch=first;ch<last;++ch) {
                auto& lane=lanes[ch];
                if (!lane.empty() && lane.back().end>notes[i].start) continue;
                lane.push_back(notes[i]);
                break;
            }
        }
    }
    // YM2608 has no DT2. Rounding ratios can turn an OPM noise patch
    // into a stable comb. Measure the actual chip, including its feedback,
    // rather than approximating its noise spectrum from the OPM registers.
    void adaptNoise(fm::Wave& w,const std::vector<double>& keys) {
        if (w.strikeAudio.size()<512 || keys.empty()) return;
        using Bands=std::array<double,7>;
        auto profile=[](const auto& sample,double hz) {
            std::array<std::complex<double>,512> bins;
            for (int j=0;j<512;++j) bins[j]=sample(j)*(.5-.5*std::cos(2*fm::pi*j/511));
            fm::fft(bins.data(),512);
            Bands b{};
            double sum=0;
            for (int j=1;j<256;++j) {
                double power=std::norm(bins[j]);
                int k=std::clamp(int(std::floor(std::log2(j*hz/512/500.)))+1,0,5);
                b[k]+=power;
                b[6]=std::max(b[6],power);
                sum+=power;
            }
            for (auto& v:b) v=std::sqrt(v/std::max(1.,sum));
            return b;
        };
        int start=std::min(768,int(w.strikeAudio.size())-512);
        auto target=profile([&](int j){return w.strikeAudio[start+j];},32000.);
        double noise=(1-w.pitchTrust)*(1-w.harmonicWeight)*(1-target[6])*(1-target[0]*target[0]-target[1]*target[1]);
        if (noise<.15) return;
        auto loss=[&](const fm::Patch& p) {
            double total=0;
            for (double hz:{keys[keys.size()/4],keys[keys.size()*3/4]}) {
                chip.reset();
                reg(0x29,0x80);
                reg(0xb0,p.feedback*8+p.algorithm);
                reg(0xb4,0xc0);
                hz=w.playbackHz(hz);
                frequency(0,hz,p);
                for (int i=0;i<4;++i) {
                    setup(i*4,p.op[i]);
                    reg(0x40+i*4,std::min(127,p.op[i].level+(p.carrier(i) ? 8:0)));
                }
                reg(0x28,0xf0);
                std::array<ymfm::ym2608::output_data,3072> data;
                for (int t=0;t<3;++t) {
                    chip.generate(data.data(),int(data.size()));
                    if (t==1) continue;
                    double power=0;
                    auto b=profile([&](int j) {
                        double x=data[1536+3*j].data[0];
                        power+=x*x;
                        return x;
                    },chipRate/3.);
                    for (int k=0;k<6;++k) total+=std::pow(b[k]-target[k],2);
                    total+=8*std::max(0.,b[6]-std::min(.20,target[6]));
                    // Several evenly spaced lines can sound pitched even
                    // when none dominates. Penalize repeated waveform cycles.
                    std::array<std::complex<double>,2048> corr{};
                    for (int j=0;j<1024;++j) corr[j]=data[j*3].data[0];
                    fm::fft(corr.data(),2048);
                    for (auto& v:corr) v=std::norm(v);
                    fm::fft(corr.data(),2048);
                    double periodic=0;
                    for (int lag=16;lag<512;++lag)
                        periodic=std::max(periodic,std::abs(corr[lag].real())/
                                                  std::max(1.,corr[0].real()));
                    total+=7*std::max(0.,periodic-.18);
                    total+=std::max(0.,1-power/(512*100.*100.));
                }
            }
            return total;
        };
        auto best=w.patch;
        double score=loss(best);
        std::minstd_rand rng(2608);
        for (int n=0;n<48;++n) {
            fm::Patch p;
            p.algorithm=n%4;
            p.feedback=7;
            for (int i=0;i<3;++i) {
                p.op[i].mul=1+rng()%15;
                p.op[i].dt1=rng()%8;
                p.op[i].level=i ? 8+rng()%27 : rng()%12;
                p.op[i].release=2;
            }
            p.op[3]=w.patch.mainCarrier();
            p.op[3].mul=1+rng()%15;
            p.op[3].level=0;
            p.op[3].dt2=0;
            double cost=loss(p)+2*(1-noise);
            if (cost<score) {score=cost; best=p;}
        }
        w.patch=best;
    }

    void frequency(int port,double hz,const fm::Patch& patch) {
        double fnum=hz*std::exp2(patch.keyShift/12.)*144*2097152/clockHz;
        int block=0;
        while (fnum>2047 && block<7) {fnum*=.5; ++block;}
        int f=std::clamp(int(fnum+.5),1,2047);
        reg(0xa4+port,block*8+(f>>8)); reg(0xa0+port,f);
    }
    void setup(int addr,const fm::Operator& o) {
        constexpr double ratio[]={1,1.4142,1.5708,1.7300};
        int mul=o.mul;
        if (o.dt2) mul=std::min(15,int(std::round((mul ? mul:.5)*ratio[o.dt2])));
        reg(0x30+addr,o.dt1*16+mul);
        reg(0x50+addr,o.keyScale*64+o.attack);
        reg(0x60+addr,o.decay);
        reg(0x70+addr,o.sustain);
        reg(0x80+addr,o.sl*16+o.release);
    }

    static int key(int ch) { return ch<3 ? ch:ch+1; }
    void release(int ch) {
        if (ch>=drums) reg(0x10,0x80|(1<<(ch-drums)));
        else if (ch<ssg) reg(0x28,key(ch));
        else if (ch<adpcm) {
            reg(8+ch-ssg,0);
            noiseBias[ch-ssg]=0;
        }
        else {reg(0x100,1); reg(0x10b,0);}
        view.track[ch].key_on=0;
        view.track[ch].note=-1;
    }

    void control(int ch,const Event& e,int step,bool onset) {
        const auto& note=*e.note;
        const auto& w=song.waves[note.wave];
        const auto& patch=e.tomBody ? tomPatch():w.patch;
        int j=step-note.start;
        auto point=note.points[j];
        double hz=std::max(1.,w.root*point.pitch/4096.);
        if (ch>=ssg && ch<adpcm && !noiseDrum(w)) hz*=multiples[note.wave];
        if (e.tomBody) {
            // Follow the SPC pitch curve, adding a small falling transient
            // only when the source has no appreciable downward bend.
            int tail=note.points[std::min(size_t(20),note.points.size()-1)].pitch;
            if (tail>=note.points.front().pitch*.97)
                hz*=std::exp2(.18*std::exp(-j*fm::stepMs/15.));
        } else hz=w.playbackHz(hz);
        int pan=(point.pan&1 ? 128:0)|(point.pan&2 ? 64:0);
        int lo=std::max(0,j-3),hi=std::min(int(note.points.size()),j+4);
        double sum=0;
        for (int i=lo;i<hi;++i) sum+=note.fmPower(i);
        double fade=song.fade ? std::clamp(double(song.duration-step*fm::stepMs)/song.fade,0.,1.):1.;
        double rms=std::sqrt(sum/(hi-lo))*gain*fade;
        if (e.tomBody) {
            double age=j*fm::stepMs;
            double release=std::min(1.,(e.end-step)*fm::stepMs/20.);
            rms=.62*gain*fade*e.peak*std::exp(-age/78.)*release;
        }
        if (point.pan!=3) rms*=1.414;
        auto& t=view.track[ch];
        t.note=t.last_note=std::clamp(int(std::round(fm::midi(hz)-fm::mdxZero)),0,95);
        t.pan=ch>=ssg && ch<adpcm ? 3:point.pan;
        t.key_on=1;
        t.voice=note.wave;
        t.volume=std::clamp(int(127*std::sqrt(rms/2600)),0,127);
        t.mml_ptr=j;
        if (ch>=drums) {
            constexpr double level[]={8273,7151,4465,5291,4321,4409};
            int d=ch-drums;
            int volume=std::clamp(int(std::round(31+8*std::log2(std::max(.01,gain*fade*e.peak)/level[d]))),0,31);
            reg(0x18+d,pan|volume);
            if (onset) reg(0x10,1<<d);
        } else if (ch==adpcm) {
            const auto& sample=samples[note.slot];
            if (onset) {
                int start=sample.offset/4, end=start+int(sample.data.size()/4)-1;
                constexpr int delta=int(65536.*32000*144/clockHz+.5);
                reg(0x100,1);
                reg(0x101,pan);
                reg(0x102,start); reg(0x103,start>>8);
                reg(0x104,end); reg(0x105,end>>8);
                reg(0x10c,255); reg(0x10d,255);
                reg(0x109,delta); reg(0x10a,delta>>8);
                reg(0x100,0xa0);
            }
            reg(0x10b,std::clamp(int(512*gain*fade*e.peak/sample.rms+.5),0,255));
        } else if (ch>=ssg) {
            int q=ch-ssg;
            if (onset) {
                if (noiseDrum(w)) noiseMask|=1<<q;
                else noiseMask&=~(1<<q);
                // R7 uses active-low enables. Select exactly one source
                // per lane without changing the other two SSG voices.
                reg(7,noiseMask|((7^noiseMask)<<3));
            }
            if (noiseMask&(1<<q)) {
                t.note=t.last_note=-1;
            } else {
                int period=std::clamp(int(clockHz/(64*hz)+.5),1,4095);
                reg(q*2,period); reg(q*2+1,period>>8);
            }
            int level=int(std::round(15+2*std::log2(std::max(1.,rms)/2700)));
            level=std::clamp(level,0,15);
            reg(8+q,level);
            // ymfm outputs unipolar SSG noise. Subtract its expected DC
            // at each volume step so the envelope does not create a thump.
            // Fixed-level entries from ssg_engine::output, half duty times
            // the YM2608 SSG mix factor of 2/3.
            constexpr int amplitude[]={0,141,222,306,441,585,836,1112,
                                       1595,2146,3081,4135,6006,8155,11976,16382};
            noiseBias[q]=(noiseMask&(1<<q)) ? amplitude[level]/3.:0.;
        } else {
            int port=(ch>=3 ? 256:0)+ch%3;
            if (onset) reg(0xb0+port,patch.feedback*8+patch.algorithm);
            reg(0xb4+port,pan);
            // OPN phase increment is FNUM * 2^(BLOCK-1) at clock/144.
            frequency(port,hz,patch);
            double level=fm::tl(std::max(.00001,rms/2896))+patch.trim;
            for (int i=0;i<4;++i) {
                auto& o=patch.op[i];
                int addr=port+4*i;
                if (onset) setup(addr,o);
                if (patch.carrier(i)) {
                    double age=j*fm::stepMs;
                    double decay=std::min(4.*o.sl,16*age/(130*std::exp2((14-o.decay)*.5)));
                    reg(0x40+addr,std::clamp(int(o.level+level-decay+.5),0,127));
                } else if (onset) reg(0x40+addr,o.level);
            }
            if (onset) reg(0x28,0xf0|key(ch));
        }
    }

    void tick(int step) {
        bool retrigger=false;
        for (int i=0;i<channels;++i) {
            if (playing[i] && playing[i]->end<=step) {
                release(i);
                retrigger|=i<ssg;
                playing[i]=nullptr;
            }
        }
        if (retrigger && !log) {
            // Let the FM key-off latch before a same-step key-on.
            ymfm::ym2608::output_data discard[3];
            chip.generate(discard,3);
        }
        for (int i=0;i<channels;++i) {
            const auto& lane=lanes[i];
            auto& k=index[i];
            while (k<lane.size() && lane[k].end<=step) ++k;
            if (k==lane.size() || lane[k].start>step) continue;
            if (!playing[i] || step%3==0) control(i,lane[k],step,!playing[i]);
            playing[i]=&lane[k];
        }
    }

    void seek(int ms) {
        chip.reset();
        reg(0x29,0x80);
        noiseMask=0;
        noiseBias.fill(0);
        reg(6,1); // Fastest shared YM2608 noise clock, independent of pitch.
        reg(7,0x38);
        playing.fill(nullptr);
        reg(0x10,0xbf); reg(0x11,63);
        phase=0; dc=0;
        view={}; view.tracks=channels; view.tempo=235;
        for (auto& t:view.track) t.note=t.last_note=-1;
        int target=std::clamp(ms,0,song.duration);
        int from=std::max(0,target-120);
        // Prime an in-progress ADPCM predictor from its actual attack.
        for (int i=adpcm;i<channels;++i) for (auto& e:lanes[i]) {
            if (e.start*fm::stepMs>target) break;
            if (e.end*fm::stepMs>target) from=std::min(from,e.start*fm::stepMs);
        }
        nextStep=from/fm::stepMs;
        for (int i=0;i<channels;++i) {
            auto& lane=lanes[i];
            index[i]=std::lower_bound(lane.begin(),lane.end(),nextStep,
                [](const Event& e,int time){return e.end<time;})-lane.begin();
        }
        frame=int64_t(nextStep)*fm::stepMs*rate/1000;
        render(nullptr,int(int64_t(target)*rate/1000-frame));
    }

    // Private playhead for export. Event pointers refer to the immutable
    // notes owned by the live instance, which stays alive during export.
    explicit Impl(const Impl& src):samples(src.samples),multiples(src.multiples),
            lanes(src.lanes),chip(*this),gain(src.gain) {
        song.duration=src.song.duration;
        song.fade=src.song.fade;
        song.waves=src.song.waves;
    }
    fm::Bytes dump(const fm::Bytes& ram) {
        S98 stream(clockHz);
        log=&stream;
        seek(0);
        for (int i=0;i<drums;++i) release(i);
        stream.upload(ram);
        for (int ms=0;ms<song.duration;ms+=fm::stepMs) {
            tick(ms/fm::stepMs);
            stream.wait(std::min(fm::stepMs,song.duration-ms));
        }
        for (int i=0;i<channels;++i) release(i);
        return stream.finish();
    }

    bool render(short* out,int frames) {
        for (int n=0;n<frames;++n,++frame) {
            if (frame*1000>=int64_t(song.duration)*rate) {
                if (out) std::fill(out+2*n,out+2*frames,0);
                break;
            }
            if (frame*1000>=int64_t(nextStep)*fm::stepMs*rate) tick(nextStep++);
            phase+=chipRate;
            int count=phase/rate;
            phase%=rate;
            ymfm::ym2608::output_data data[4];
            chip.generate(data,count);
            double mix[3]{};
            for (int i=0;i<count;++i) for (int j=0;j<3;++j) mix[j]+=data[i].data[j];
            double psg=mix[2]/count-noiseBias[0]-noiseBias[1]-noiseBias[2];
            dc+=.003*(psg-dc);
            if (!out) continue;
            for (int i=0;i<2;++i)
                out[2*n+i]=short(std::clamp(mix[i]/count+.50*(psg-dc),-32767.,32767.));
        }
        view.elapsed_ms=long(frame*1000/rate);
        view.total_count=long(view.elapsed_ms/fm::tickMs);
        return view.elapsed_ms<song.duration;
    }
};

Opna::Opna(fm::Song&& s,const fm::IsolatedSamples& samples,bool rhythm)
    :impl(std::make_unique<Impl>(std::move(s),samples,rhythm)) { seek(0); }
fm::Bytes Opna::s98() const { return Impl(*impl).dump(impl->bank); }
Opna::~Opna()=default;
void Opna::seek(int ms) { impl->seek(ms); }
bool Opna::render(short* out,int frames) { return impl->render(out,frames); }
MdxPlayerState Opna::state() const { return impl->view; }
}
