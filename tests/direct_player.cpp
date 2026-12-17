// Run against a long SPC which splits on standard MDX export.
#include "fmspc.hpp"
#include "mdx_mem.h"
#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>

int main(int argc,char** argv) {
    assert(argc==2);
    std::ifstream input(argv[1],std::ios::binary);
    fm::Bytes source(std::istreambuf_iterator<char>{input},{});
    assert(!source.empty());
    fm::Options opt;
    auto song=fm::trace(source,opt);
    fm::fit(song);
    fm::preparePcm(song,source,opt);
    auto files=fm::encode(song);
    auto bytes=fm::encodeDirect(song);
    std::cout<<argv[1]<<" parts="<<files.size()<<" direct="<<bytes.size()
             <<" duration="<<song.duration<<std::endl;
    assert(files.size()>1 && bytes.size()>65535);
    auto open=[&](const fm::Bytes& b) {
        return mdx_mem_open(b.data(),int(b.size()),song.pdx.data(),int(song.pdx.size()),44100,2);
    };
    auto h=open(files[0].mdx);
    assert(h);
    mdx_mem_close(h);
    h=open(bytes);
    assert(h);
    MdxPlayerState state{};
    short block[2048]{};
    long prev=0;
    int boundary=int(files[1].first*fm::tickMs);
    bool audible=false;
    for (int i=0;i<song.duration/20+200;++i) {
        int more=mdx_mem_calc_sample(h,block,1024);
        mdx_mem_get_state(h,&state);
        assert(state.elapsed_ms>=prev && state.elapsed_ms-prev<50);
        prev=state.elapsed_ms;
        if (prev>boundary && prev<boundary+2000)
            for (auto x:block) if (x) audible=true;
        if (!more) break;
    }
    std::cout<<"tracks="<<state.tracks<<" pdx="<<state.has_pdx<<" boundary="
             <<boundary<<" end="<<prev<<std::endl;
    assert(audible && std::abs(prev-song.duration)<100);
    assert(song.pdx.empty() || state.has_pdx);
    mdx_mem_close(h);
    h=open(bytes);
    assert(h && mdx_mem_skip_ms(h,boundary+500));
    mdx_mem_get_state(h,&state);
    assert(std::abs(state.elapsed_ms-boundary-500)<40);
    mdx_mem_close(h);
    size_t first=song.title.size()+3+song.pdxName.size()+1+6;
    bytes[first]=255;
    assert(!open(bytes));

    // 32-bit long wraps at about 35:47 when counted in microseconds.
    song.duration=2400000;
    auto extended=fm::encodeDirect(song);
    h=open(extended);
    assert(h && mdx_mem_skip_ms(h,2300000));
    mdx_mem_get_state(h,&state);
    assert(std::abs(state.elapsed_ms-2300000)<40);
    mdx_mem_close(h);
    std::cout<<"seek="<<state.elapsed_ms<<" OK"<<std::endl;
}
