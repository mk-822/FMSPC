#pragma once
#include "fmspc.hpp"
#include <complex>

namespace fm {
// In-place forward transform. The input size must be a power of two.
inline void fft(std::complex<double>* a,int size) {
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
}
} // namespace fm
