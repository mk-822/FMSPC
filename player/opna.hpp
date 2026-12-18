#pragma once
#include "fmspc.hpp"
#include "mdx_mem.h"
#include <memory>

namespace player {
// One YM2608 per SPC, owned by the audio thread after conversion.
class Opna {
public:
    Opna(fm::Song&& song, const fm::IsolatedSamples& samples, bool rhythm=true);
    ~Opna();
    fm::Bytes s98() const;
    void seek(int ms);
    bool render(short* stereo, int frames);
    MdxPlayerState state() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
