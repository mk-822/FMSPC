#include "fmspc.hpp"
#include <algorithm>
#include <complex>
#include <numeric>

namespace fm {
namespace {
constexpr int size=4096;  // 128 ms at the native BRR rate, 7.8125 Hz per bin
constexpr double binHz=32000./size;
using Bins=std::vector<double>;

// Hann window and in-place radix-2 FFT. Only needed for short, non-looping
// samples whose autocorrelation is too weak for an ordinary pitched tone.
Bins magnitudes(const Bins& x,int first) {
    int n=std::min(size,int(x.size())-first);
    std::vector<std::complex<double>> a(size);
    for (int i=0;i<n;++i)
        a[i]=x[first+i]*(.5-.5*std::cos(2*pi*i/(n-1)));
    for (int i=1,j=0;i<size;++i) {
        int bit=size/2;
        while (j&bit) {j^=bit; bit>>=1;}
        j^=bit;
        if (i<j) std::swap(a[i],a[j]);
    }
    for (int step=2;step<=size;step*=2) {
        auto rotation=std::polar(1.,-2*pi/step);
        for (int i=0;i<size;i+=step) {
            std::complex<double> phase=1.;
            for (int j=i;j<i+step/2;++j) {
                auto term=a[j+step/2]*phase;
                a[j+step/2]=a[j]-term;
                a[j]+=term;
                phase*=rotation;
            }
        }
    }
    Bins out(size/2);
    for (int i=0;i<size/2;++i) out[i]=std::abs(a[i]);
    return out;
}

// Measure how far each partial stands above the surrounding texture. Ignore
// the central lobe and a few adjacent bins for detuning within the ensemble.
double prominence(const Bins& a,int bin) {
    int count=0;
    double power=0;
    for (int i=std::max(0,bin-25);i<=std::min(int(a.size())-1,bin+25);++i) {
        if (std::abs(i-bin)<=3) continue;
        power+=a[i]*a[i];
        ++count;
    }
    return a[bin]/std::max(1.,std::sqrt(power/count));
}
int median(std::vector<int>& v) {
    auto mid=v.begin()+v.size()/2;
    std::nth_element(v.begin(),mid,v.end());
    return *mid;
}
} // anonymous

HitCandidate findHit(const std::vector<double>& samples,int first) {
    HitCandidate best;
    // Too short for a reliable octave estimate, or a long sustained effect.
    if (int(samples.size())-first<2560 || samples.size()>24000) return best;
    auto a=magnitudes(samples,first);
    double peak=*std::max_element(a.begin()+2,a.end());
    double energy=std::inner_product(a.begin(),a.end(),a.begin(),0.);
    if (peak<1) return best;
    std::vector<int> peaks;
    for (int i=3;i+2<int(a.size());++i)
        if (a[i]>.2*peak && a[i-1]<a[i] && a[i]>=a[i+1]) peaks.push_back(i);
    // Require a complex spectrum, without the many equal peaks of noise.
    if (peaks.size()<10 || peaks.size()>140) return best;
    auto closest=[&](int target) {
        int bin=0;
        for (int j:peaks) {
            if (std::abs(j-target)>std::max(2.,.016*target)) continue;
            if (!bin || a[j]>a[bin]) bin=j;
        }
        return bin;
    };
    for (int i:peaks) {
        if (i*binHz<260) continue;
        int j=closest(2*i), k=closest(4*i);
        if (!j || !k) continue;
        double product=1, power=0;
        for (int r:{i,j,k}) {
            product*=a[r]/peak*std::min(6.,prominence(a,r));
            for (int l=r-2;l<=r+2;++l) power+=a[l]*a[l];
        }
        // Keep a clear octave stack with substantial energy outside the stack.
        double strength=std::cbrt(product);
        if (power<.06*energy || power>.45*energy || strength<1.9 || strength<=best.strength)
            continue;
        best.strength=strength;
        // Estimate an FM harmonic grid from all three peaks. Include a lower
        // octave when the sample also has a strong bass section.
        double low=std::inner_product(a.begin(),a.begin()+i/3,a.begin(),0.);
        best.root=(i+j*.5+k*.25)*binHz/3/(low>.15*energy ? 8:4);
    }
    return best;
}

bool usedAsHit(const Song& song,int id) {
    const auto& hit=song.waves[id].hit;
    if (!hit.root) return false;
    std::vector<int> length,attack,peak;
    int low=16384,high=0,slides=0;
    for (auto& track:song.tracks) for (auto& n:track) {
        if (n.wave!=id) continue;
        int count=int(n.points.size());
        if (count*stepMs>800) return false;
        int key=n.points[count/3].pitch;
        low=std::min(low,key); high=std::max(high,key);
        // Smooth 12 ms of the actual S-DSP envelope, including the driver's
        // volume changes. Reject slow swells, clicks and pitch sweeps.
        std::vector<double> power(count);
        double sum=0;
        int lo=key,hi=key;
        constexpr int window=12/stepMs;
        for (int j=0;j<count;++j) {
            lo=std::min(lo,int(n.points[j].pitch));
            hi=std::max(hi,int(n.points[j].pitch));
            sum+=n.points[j].power;
            if (j>=window) sum-=n.points[j-window].power;
            power[j]=sum;
        }
        if (hi>lo*1.05) ++slides;
        auto top=std::max_element(power.begin(),power.end());
        auto start=std::find_if(power.begin(),top,[&](double e){return e>=*top*.2;});
        length.push_back(count*stepMs);
        peak.push_back(int(top-power.begin())*stepMs);
        attack.push_back(int(start-power.begin())*stepMs);
    }
    if (length.empty() || slides*4>int(length.size())) return false;
    int duration=median(length), loudest=median(peak), onset=median(attack);
    if (duration<48 || duration>460 || loudest<18 || loudest>145 || onset>32) return false;
    // Single-pitch percussion and calls require much stronger evidence.
    return high>low*1.04 || (hit.strength>=3 && onset<=18);
}
} // namespace fm
