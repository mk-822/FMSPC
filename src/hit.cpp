#include "fmspc.hpp"
#include <algorithm>
#include "fft.hpp"
#include <numeric>

namespace fm {
namespace {
constexpr int size=4096;  // 128 ms at the native BRR rate, 7.8125 Hz per bin
constexpr double binHz=32000./size;
using Bins=std::vector<double>;

// Hann window and in-place radix-2 FFT of the opening of the sample.
Bins magnitudes(const Bins& x,int first) {
    int n=std::min(size,int(x.size())-first);
    std::vector<std::complex<double>> a(size);
    for (int i=0;i<n;++i)
        a[i]=x[first+i]*(.5-.5*std::cos(2*pi*i/(n-1)));
    fft(a.data(),size);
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

double guitarFundamental(const Bins& x,int first,const Wave& w) {
    double root=w.root;
    if (int(x.size())-first<size || root<90 || root>480) return 0;
    if (w.periodicity<.22 || w.brightness<=.58) return 0;
    bool periodic=w.periodicity>=.5;
    if (periodic && (!w.looped || w.periodicity>=.9 || w.brightness<.95)) return 0;
    auto a=magnitudes(x,first);
    double peak=*std::max_element(a.begin()+2,a.end());
    if (peak<1) return 0;
    if (periodic) {
        // A distorted loop can still repeat cleanly at the true pitch.
        // Require a dense low series and a second band of high harmonics.
        int low=0,high=0,oddHigh=0;
        for (int h=2;h<=26;++h) {
            if (h>6 && h<14) continue;
            int center=int(std::round(h*root/binHz));
            int k=int(std::max_element(a.begin()+center-2,a.begin()+center+3)-a.begin());
            if (prominence(a,k)<3) continue;
            if (h<=6 && a[k]>=.4*peak) ++low;
            if (h>=14 && a[k]>=.28*peak) {
                ++high;
                oddHigh+=h%2;
            }
        }
        return low>=4 && high>=4 && oddHigh>=2 ? root : 0;
    }
    // Noisier strings often correlate over two periods. Check the upper
    // partials against the shorter period before accepting a pitch from noise.
    int strong=0,upper=0,odd=0;
    for (int h=3;h<=17;++h) {
        double center=h*2*root/binHz;
        int radius=std::max(2,int(center*.012));
        int lo=int(std::round(center))-radius, hi=lo+2*radius;
        if (hi>=int(a.size())) break;
        int k=int(std::max_element(a.begin()+lo,a.begin()+hi+1)-a.begin());
        if (a[k]<.32*peak || prominence(a,k)<1.8) continue;
        ++strong;
        if (h>=8) ++upper;
        if (h%2) ++odd;
    }
    return strong>=6 && upper>=3 && odd>=2 ? root*2 : 0;
}

HitCandidate findHit(const std::vector<double>& samples,int first) {
    HitCandidate best;
    // Too short for a reliable octave estimate, or a long sustained effect.
    if (int(samples.size())-first<2560 || samples.size()>24000) return best;
    auto a=magnitudes(samples,first);
    double peak=*std::max_element(a.begin()+2,a.end());
    double energy=std::inner_product(a.begin(),a.end(),a.begin(),0.);
    if (peak<1) return best;
    std::vector<int> peaks;
    int strong=0;
    for (int i=3;i+2<int(a.size());++i)
        if (a[i]>.12*peak && a[i-1]<a[i] && a[i]>=a[i+1]) {
            peaks.push_back(i);
            if (a[i]>.2*peak) ++strong;
        }
    // Require a complex spectrum, without the many equal peaks of noise.
    if (strong<10 || strong>140) return best;
    auto closest=[&](int target,double tolerance) {
        int bin=0;
        for (int j:peaks) {
            if (std::abs(j-target)>std::max(2.,tolerance*target)) continue;
            if (!bin || a[j]>a[bin]) bin=j;
        }
        return bin;
    };
    for (int i:peaks) {
        if (i*binHz<260) continue;
        // A detuned ensemble can spread the fourth partial farther than
        // the octave. Keep the lower pair tight to reject unrelated peaks.
        int j=closest(2*i,.016), k=closest(4*i,.024);
        if (!j || !k) continue;
        double product=1, promProduct=1, power=0;
        for (int r:{i,j,k}) {
            double pr=std::min(6.,prominence(a,r));
            product*=a[r]/peak*pr;
            promProduct*=pr;
            for (int l=r-2;l<=r+2;++l) power+=a[l]*a[l];
        }
        // Keep a clear octave stack with substantial energy outside the stack.
        double strength=std::cbrt(product);
        double promMean=std::cbrt(promProduct);
        bool clear=strength>=1.9 || (strength>=1.3 && promMean>=3.5 && power>=.2*energy);
        if (power<.06*energy || power>.45*energy || !clear || strength<=best.strength)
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
    const auto& wave=song.waves[id];
    const auto& hit=wave.hit;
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
    if (duration<48 || duration>460 || loudest>145 || onset>32) return false;
    // More periodic samples and very sharp stabs must have both a clear
    // octave stack and a short, pitched pattern. Exclude sustained vocals.
    if (wave.periodicity>=.5 || loudest<18)
        return !wave.looped && hit.strength>=2.6 && high>low*1.04 &&
               onset<=16 && loudest>=10 && loudest<=90 && duration<=320;
    // Single-pitch percussion and calls require much stronger evidence.
    return high>low*1.04 || (hit.strength>=3 && onset<=18);
}
} // namespace fm
