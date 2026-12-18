// Build together with player/opna.cpp and ymfm_{opn,ssg,adpcm}.cpp.
#include "opna.hpp"
#include <cassert>
#include <cstdio>

namespace {
void add(fm::Song& s,int ch,int start,const std::string& route,bool square=false) {
    fm::Wave w;
    w.root=440;
    w.periodicity=1;
    w.kind="tone";
    w.route=route;
    w.patch.algorithm=7;
    for (int i=0;i<3;++i) w.patch.op[i].level=127;
    if (square) for (int i=0;i<fm::harmonics;i+=2) w.spectrum[i]=.92/(i+1);
    fm::Note n;
    n.wave=int(s.waves.size());
    n.slot=route=="FM" ? -1:0;
    n.start=start;
    n.points.assign(250,{4096,3,1000000});
    s.tracks[ch].push_back(n);
    s.waves.push_back(w);
}
}

int main() {
    fm::IsolatedSamples raw(1);
    for (int i=0;i<16000;++i)
        raw[0].push_back(short(20000*std::sin(2*fm::pi*440*i/32000)));
    {
        fm::Song song;
        song.duration=500;
        add(song,0,0,"FM",true);
        song.waves[0].root=82.4;
        player::Opna op(std::move(song),raw);
        op.seek(100);
        assert(op.state().track[0].key_on && !op.state().track[6].key_on);
    }
    {
        // A noisy strike with a periodic FM fallback should not ring as
        // a sustained pitch when the SSG lanes are unused.
        fm::Song song;
        song.duration=500;
        add(song,0,0,"FM");
        auto& w=song.waves[0];
        w.kind="metal";
        w.root=220;
        w.periodicity=0;
        w.patch.op[3].dt2=2;
        uint32_t x=1;
        for (int j=0;j<4096;++j) {
            x=x*1664525+1013904223;
            w.strikeAudio.push_back(short(x>>16));
        }
        player::Opna op(std::move(song),raw);
        short out[44100]{};
        op.render(out,22050);
        assert(op.state().track[0].key_on && !op.state().track[6].key_on);
        double energy=0,peak=0;
        for (int i=3000;i<12000;++i) energy+=double(out[2*i])*out[2*i];
        for (int lag=16;lag<400;++lag) {
            double dot=0;
            for (int i=3000;i<12000;++i) dot+=double(out[2*i])*out[2*(i+lag)];
            peak=std::max(peak,std::abs(dot));
        }
        std::fprintf(stderr,"OPNA FM noise correlation %.3f\n",peak/energy);
        assert(energy>1e6 && peak<.4*energy);
    }
    for (int lane:{0,6,9}) {
        fm::Song s;
        s.duration=500;
        add(s,0,0,lane==9 ? "PCM-voice":"FM",lane==6);
        player::Opna op(std::move(s),raw);
        short out[44100]{};
        op.render(out,22050);
        int rises=0;
        double power=0;
        for (int i=4410;i<22050;++i) {
            power+=double(out[2*i])*out[2*i];
            if (out[2*i-2]<=0 && out[2*i]>0) ++rises;
        }
        std::fprintf(stderr,"lane %d: %.1f Hz, rms %.1f\n",lane,rises/.4,std::sqrt(power/17640));
        assert(op.state().track[lane].key_on);
        assert(power>17640*10000 && std::abs(rises-176)<=2);
    }
    {
        // A seventh voice enters halfway through a held note. Its timbre
        // must be the same before, during and after the busy section.
        fm::Song song;
        song.duration=1100;
        add(song,0,0,"FM",true);
        song.waves[0].spectrum[2]=.15; // weaker than a pure square
        for (int ch=1;ch<=6;++ch) {
            add(song,ch,100,"FM");
            song.waves[ch].kind="guitar";
        }
        auto repeat=song.tracks[0].front();
        repeat.start=300;
        song.tracks[0].push_back(repeat);
        player::Opna player(std::move(song),raw);
        for (int ms:{80,300,720}) {
            player.seek(ms);
            auto state=player.state();
            assert(state.track[6].key_on && state.track[6].voice==0);
            if (ms==300) for (int i=0;i<6;++i)
                assert(state.track[i].key_on && state.track[i].voice!=0);
        }
    }
    {
        // Six notes using the same patch plus a later drum cannot have
        // one global assignment. Keep the drum on FM and every note on
        // the same chip section for its entire duration.
        fm::Song song;
        song.duration=800;
        for (int ch=0;ch<6;++ch) {
            add(song,ch,0,"FM");
            song.tracks[ch].back().wave=0;
        }
        add(song,6,100,"FM");
        song.waves.back().kind="metal";
        player::Opna player(std::move(song),raw);
        for (int ms:{100,300}) {
            player.seek(ms);
            auto st=player.state();
            assert(st.track[6].key_on && st.track[6].voice==0);
            if (ms==300) assert(st.track[5].key_on && st.track[5].voice==6);
        }
    }
    {
        // Force a hat onto SSG, then reuse the same lane for a melody.
        // Keep the six FM voices silent to measure only the SSG output.
        fm::Song song;
        song.duration=1000;
        for (int ch=0;ch<6;++ch) {
            add(song,ch,0,"FM");
            song.waves.back().kind="kick";
            for (auto& p:song.tracks[ch].front().points) p.power=0;
        }
        add(song,6,0,"FM");
        song.waves.back().kind="metal";
        song.waves.back().root=90;
        add(song,6,250,"FM",true);
        player::Opna op(std::move(song),raw);
        short out[44100]{};
        op.render(out,22050);
        auto hat=op.state().track[6];
        assert(hat.key_on && hat.voice==6 && hat.note<0);
        double energy=0,diff=0;
        for (int i=4410;i<22050;++i) {
            double x=out[2*i],d=x-out[2*i-2];
            energy+=x*x;
            diff+=d*d;
        }
        // Fast white noise has a high first-difference energy. A low
        // square or slow clocked noise would have long constant runs.
        std::fprintf(stderr,"noise rms %.1f, diff/power %.3f\n",
                     std::sqrt(energy/17640),diff/energy);
        assert(energy>17640*10000 && diff>energy);
        op.render(out,22050);
        assert(op.state().track[6].note>=0);
        int rises=0;
        for (int i=4410;i<22050;++i)
            if (out[2*i-2]<=0 && out[2*i]>0) ++rises;
        assert(std::abs(rises-176)<=2);
        op.seek(200);
        assert(op.state().track[6].note<0 && op.state().track[6].key_on);
    }
    {
        // One square melody alongside a forced SSG drum. Changing the
        // drum's pitch must not modulate either the noise or the melody.
        auto mix=[&](double hz) {
            fm::Song song;
            song.duration=500;
            add(song,0,0,"FM",true);
            for (int ch=1;ch<7;++ch) {
                add(song,ch,0,"FM");
                song.waves.back().kind="kick";
                for (auto& p:song.tracks[ch].front().points) p.power=0;
            }
            add(song,7,0,"FM");
            song.waves.back().kind="metal";
            song.waves.back().root=hz;
            player::Opna op(std::move(song),raw);
            std::vector<short> out(44100);
            op.render(out.data(),22050);
            assert(op.state().track[6].note>=0 && op.state().track[7].note<0);
            double re=0,im=0;
            for (int i=0;i<22050;++i) {
                double angle=2*fm::pi*440*i/44100;
                re+=out[2*i]*std::cos(angle);
                im+=out[2*i]*std::sin(angle);
            }
            assert(std::hypot(re,im)>22050*500);
            return out;
        };
        assert(mix(90)==mix(260));
    }
    {
        // An almost pure third partial should sound at 3x the estimated
        // repetition rate when the patch is assigned to SSG.
        fm::Song song;
        song.duration=500;
        for (int ch=0;ch<6;++ch) {
            add(song,ch,0,"FM");
            song.waves.back().kind="guitar";
            for (auto& p:song.tracks[ch].front().points) p.power=0;
        }
        add(song,6,0,"FM");
        auto& w=song.waves.back();
        w.root=100;
        w.spectrum[2]=1;
        player::Opna op(std::move(song),raw);
        short out[44100]{};
        op.render(out,22050);
        assert(op.state().track[6].voice==6);
        int rises=0;
        for (int i=4410;i<22050;++i)
            if (out[2*i-2]<=0 && out[2*i]>0) ++rises;
        assert(std::abs(rises-120)<=1);
    }
    {
        // A quieter delayed unison should not turn into a lone square
        // among six sustained notes of the same soft patch.
        fm::Song song;
        song.duration=800;
        for (int ch=0;ch<7;++ch) {
            add(song,ch,ch==6 ? 50:0,"FM");
            auto& note=song.tracks[ch].back();
            note.wave=0;
            for (auto& p:note.points) {
                p.pitch=ch==6 ? 4096:4096+ch*500;
                if (ch==6) p.power*=.25;
            }
        }
        song.waves[0].spectrum[0]=1;
        player::Opna op(std::move(song),raw);
        op.seek(200);
        auto st=op.state();
        for (int i=0;i<6;++i) assert(st.track[i].key_on);
        for (int i=6;i<9;++i) assert(!st.track[i].key_on);
    }
    fm::Song s;
    s.duration=700;
    add(s,0,0,"PCM-kick");
    add(s,1,25,"PCM-snare");
    add(s,2,50,"PCM-voice?");
    add(s,3,50,"PCM-kick");
    player::Opna op(std::move(s),raw);
    short block[4410]{};
    for (int id=0;id<3;++id) {
        op.render(block,2205);
        auto st=op.state();
        assert(st.track[9].key_on && st.track[9].voice==id);
    }
    for (int i=0;i<3;++i) assert(op.state().track[i].key_on);
    op.seek(200);
    assert(op.state().elapsed_ms==200 && op.state().track[9].voice==2);
}
