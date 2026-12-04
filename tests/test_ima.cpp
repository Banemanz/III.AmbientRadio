#include "../source/ImaWave.h"
#include <cassert>
#include <cstdio>
#include <iostream>
#include <fstream>
#include <vector>

#include "ima_fixture.h"
static int pcm(const Bytes& data,size_t frame,size_t ch,size_t channels) {
    const size_t i=44+(frame*channels+ch)*2;
    return int(data[i])|(int(data[i+1])<<8);
}
int main(int argc, char** argv) {
    // Optional external fixture: emit virtual PCM WAV for ffmpeg comparison.
    if (argc==3) {
        ImaWave w; if (!w.Open(argv[1])) return 2;
        std::ofstream output(argv[2],std::ios::binary);
        Bytes block(32768);
        for (;;) {
            size_t n=w.Read(block.data(),block.size());
            if (!n) break;
            output.write(reinterpret_cast<const char*>(block.data()),n);
        }
        return 0;
    }
    const char* path="radio-test-ima.wav";
    for(int channels : {1,2}) for(unsigned fact : {0u,2u,16u,18u,1000u}) {
        fixture(path,channels,fact);
        {
            ImaWave w; assert(w.Open(path));
            const size_t frames = fact==16 ? 16 : 18;
            assert(w.IgnoredFact() == (fact==2 || fact==1000));
            assert(w.Length() == 44+frames*channels*2);
            Bytes full(size_t(w.Length())); assert(w.Read(full.data(),full.size())==full.size());
            assert(w.Read(full.data(),1)==0);
            assert(pcm(full,0,0,channels)==0 && pcm(full,8,0,channels)==8);
            assert(pcm(full,9,0,channels)==100 && pcm(full,15,0,channels)==106);
            if(channels==2) assert(pcm(full,8,1,channels)==992 && pcm(full,9,1,channels)==1100);
            // Every possible byte offset, including odd PCM bytes and block
            // boundaries, yields exactly the sequentially decoded data.
            for(size_t pos=0;pos<=full.size();++pos) {
                assert(w.Seek(pos)); Bytes slice(full.size()-pos);
                assert(w.Read(slice.data(),slice.size())==slice.size());
                assert(std::equal(slice.begin(),slice.end(),full.begin()+pos));
            }
            // Repeat an entire broadcast after EOF, as the BASS loop does.
            assert(w.Seek(44)); Bytes loop(full.size()-44);
            assert(w.Read(loop.data(),loop.size())==loop.size());
            assert(std::equal(loop.begin(),loop.end(),full.begin()+44));
            assert(!w.Seek(w.Length()+1));
        }
        std::remove(path);
    }
    fixture(path,2,0,true);
    { ImaWave w; assert(w.Open(path)); assert(w.Length()==44+10*4); Bytes full(size_t(w.Length()));
      assert(w.Read(full.data(),full.size())==full.size()); assert(pcm(full,9,1,2)==1100); }
    std::remove(path);
    std::cout<<"PASS: IMA ADPCM mono/stereo, block seeks, invalid fact, tail block and full-file loop\n";
}
