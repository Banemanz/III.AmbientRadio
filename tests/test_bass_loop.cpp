// Exercise the production BASS file callbacks, not just the PCM reader.
#include "../source/RadioStream.h"
#include "ima_fixture.h"
#include <cassert>
#include <cstdio>
#include <iostream>
#include <vector>

void QueueRadioWorkerLog(const std::string& s) { std::cout << s << '\n'; }

int main() {
    assert(BASS_Init(0,44100,0,0,nullptr)); // decode-only device, no speakers/game needed
    const char* path = "radio-test-bass.wav";
    for (int channels : {1,2}) for (unsigned fact : {2u,16u,18u}) {
        fixture(path,channels,fact);
        {
            ImaWave w; assert(w.Open(path));
            const HSTREAM stream=OpenBroadcastFile(path,BASS_SAMPLE_LOOP|BASS_STREAM_DECODE);
            assert(stream);
            const QWORD length=BASS_ChannelGetLength(stream,BASS_POS_BYTE);
            assert(length==w.Length()-44);
            BASS_CHANNELINFO info{}; assert(BASS_ChannelGetInfo(stream,&info));
            assert(info.chans==DWORD(channels) && info.freq==8000);
            assert(SeekBroadcast(stream,0,"start"));
            const DWORD tail=DWORD(channels)*2*3; // 3 frames on either side of EOF
            Bytes expected(tail*2), actual(tail*2);
            assert(BASS_ChannelSetPosition(stream,length-tail,BASS_POS_BYTE));
            assert(w.Seek(44+length-tail));
            assert(w.Read(expected.data(),tail)==tail);
            assert(w.Seek(44));
            assert(w.Read(expected.data()+tail,tail)==tail);
            assert(BASS_ChannelGetData(stream,actual.data(),tail*2)==tail*2);
            assert(expected==actual); // real BASS looping and byte-perfect seek
            assert(BASS_ChannelGetPosition(stream,BASS_POS_BYTE)==tail);
            assert(BASS_StreamFree(stream));
        }
        std::remove(path);
    }
    assert(BASS_Free());
    std::cout << "PASS: BASS virtual PCM callbacks, full-file seek and real EOF looping\n";
}
