#pragma once
#include <cstdint>
#include <fstream>
#include <vector>

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;
static void word(Bytes& b, unsigned n) { b.push_back(Byte(n)); b.push_back(Byte(n>>8)); }
static void dword(Bytes& b, unsigned n) { word(b,n); word(b,n>>16); }
static void tag(Bytes& b, const char* t) { b.insert(b.end(), t,t+4); }
static void chunk(Bytes& b, const char* t, const Bytes& data) {
    tag(b,t); dword(b,unsigned(data.size()));
    b.insert(b.end(),data.begin(),data.end());
    if (data.size()%2) b.push_back(0);
}
static void fixture(const char* path, int channels, unsigned fact, bool partial=false) {
    Bytes fmt, data, body, value;
    word(fmt,17); word(fmt,channels); dword(fmt,8000); dword(fmt,8000);
    word(fmt,channels*8); word(fmt,4); word(fmt,2); word(fmt,9);
    tag(body,"WAVE"); chunk(body,"fmt ",fmt); chunk(body,"JUNK",{1,2,3});
    if (fact) { dword(value,fact); chunk(body,"fact",value); }
    for (int block=0; block<2; ++block) {
        for (int ch=0;ch<channels;++ch) {
            word(data, 100*block+1000*ch); data.push_back(0); data.push_back(0);
        }
        if (partial && block==1) break; // final predictor-only block
        for(int ch=0;ch<channels;++ch)
            for(int n=0;n<4;++n) data.push_back(ch==0 ? 0x11 : 0x99);
    }
    chunk(body,"data",data);
    Bytes wav; tag(wav,"RIFF"); dword(wav,unsigned(body.size()));
    wav.insert(wav.end(),body.begin(),body.end());
    std::ofstream file(path,std::ios::binary);
    file.write(reinterpret_cast<const char*>(wav.data()),wav.size());
}
