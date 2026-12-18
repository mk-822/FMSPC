#pragma once
#include "fmspc.hpp"

namespace player {
// S98 v3, one YM2608, 1 ms timebase. Keep the register stream sparse
// enough for hardware players. FNUM high is a shared latch, not per channel.
class S98 {
    fm::Bytes data;
    std::array<int,512> last;
    int pending=0, high=0;
    void flush() {
        if (pending==1) data.push_back(0xff);
        else if (pending>=2) {
            data.push_back(0xfe);
            for (int n=pending-2;;n>>=7) {
                data.push_back((n&127)|(n>=128 ? 128:0));
                if (n<128) break;
            }
        }
        pending=0;
    }
    void emit(int a,int v) {
        flush();
        data.push_back(uint8_t(a>>8));
        data.push_back(uint8_t(a));
        data.push_back(uint8_t(v));
    }
public:
    explicit S98(int clock):data(48) {
        last.fill(-1);
        data[0]='S'; data[1]='9'; data[2]='8'; data[3]='3';
        data[4]=1; data[8]=0xe8; data[9]=3;
        data[0x14]=48; data[0x1c]=1; data[0x20]=4;
        for (int i=0;i<4;++i) data[0x24+i]=uint8_t(clock>>(8*i));
    }
    void wait(int ms) { pending+=ms; }
    void write(int a,int v) {
        v&=255;
        int r=a&255;
        if (r>=0xa4 && r<=0xa6) { high=v; return; }
        if (r>=0xa0 && r<=0xa2) {
            if (last[a+4]==high && last[a]==v) return;
            emit(a+4,high);
            last[a+4]=high;
        } else if (last[a]==v && a!=0x28 && a!=0x10 && a!=0x100 && a!=0x108) return;
        last[a]=v;
        emit(a,v);
    }
    void upload(const fm::Bytes& bank) {
        if (bank.empty()) return;
        // PC-98 Speak Board: 256 KiB x1 organization, four-byte address units.
        int end=int(bank.size()/4)-1;
        write(0x100,1); write(0x101,0);
        write(0x102,0); write(0x103,0);
        write(0x104,end); write(0x105,end>>8);
        write(0x10c,255); write(0x10d,255);
        write(0x100,0x60);
        wait(1);
        int count=0;
        for (auto b:bank) {
            write(0x108,b);
            if (++count%32==0) wait(1);
        }
        write(0x100,1);
        wait(1);
    }
    fm::Bytes finish() {
        flush();
        data.push_back(0xfd);
        return std::move(data);
    }
};
}
