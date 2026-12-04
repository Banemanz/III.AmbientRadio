#pragma once
// Microsoft IMA/DVI ADPCM WAV -> seekable virtual PCM WAV.
// Decode one block at a time; no full-station PCM allocation or disk conversion.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

class ImaWave {
    using U8 = std::uint8_t;
    using U16 = std::uint16_t;
    using U32 = std::uint32_t;
    using U64 = std::uint64_t;
    std::ifstream file;
    std::array<U8, 44> header{};
    std::vector<U8> compressed, pcm;
    U64 dataOffset = 0, dataSize = 0, pcmSize = 0, cursor = 0, cachedBlock = ~U64(0);
    U32 rate = 0, channels = 0, blockBytes = 0, samples = 0;
    bool badFact = false;

    static U16 Read16(const U8* p) { return U16(p[0] | (U16(p[1]) << 8)); }
    static U32 Read32(const U8* p) { return U32(Read16(p)) | (U32(Read16(p+2)) << 16); }
    static void Put16(U8* p, U16 n) { p[0] = U8(n); p[1] = U8(n >> 8); }
    static void Put32(U8* p, U32 n) { Put16(p, U16(n)); Put16(p+2, U16(n >> 16)); }
    bool ReadAt(U64 pos, U8* out, size_t count) {
        file.clear();
        file.seekg(static_cast<std::streamoff>(pos));
        return bool(file.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(count)));
    }
    U64 FramesInBlock(U64 bytes) const {
        if (bytes < channels * 4) return 0;
        // WAV interleaves four-byte (eight-sample) groups per channel.
        return 1 + ((bytes - channels*4) / (channels*4)) * 8;
    }
    static int DecodeNibble(int nibble, int& predictor, int& index) {
        static constexpr int steps[] = {
            7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,
            50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,
            253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,
            1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,
            3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,
            8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,
            22385,24623,27086,29794,32767
        };
        static constexpr int adjustment[] = {-1,-1,-1,-1,2,4,6,8};
        const int step = steps[index];
        int diff = step >> 3;
        if (nibble & 1) diff += step >> 2;
        if (nibble & 2) diff += step >> 1;
        if (nibble & 4) diff += step;
        predictor = (std::max)(-32768, (std::min)(32767, predictor + ((nibble & 8) ? -diff : diff)));
        index = (std::max)(0, (std::min)(88, index + adjustment[nibble & 7]));
        return predictor;
    }
    bool DecodeBlock(U64 block) {
        if (block == cachedBlock) return true;
        const U64 offset = block * blockBytes;
        if (offset >= dataSize) return false;
        const size_t bytes = size_t((std::min)(U64(blockBytes), dataSize - offset));
        const size_t frames = size_t((std::min)(U64(samples), FramesInBlock(bytes)));
        if (!frames || !ReadAt(dataOffset + offset, compressed.data(), bytes)) return false;
        int predictor[2]{}, index[2]{};
        for (U32 ch = 0; ch < channels; ++ch) {
            const U16 initial = Read16(compressed.data() + ch*4);
            predictor[ch] = initial >= 32768 ? int(initial)-65536 : int(initial);
            index[ch] = (std::min)(88, int(compressed[ch*4+2]));
            Put16(pcm.data()+ch*2, U16(predictor[ch]));
        }
        for (size_t frame = 1, group = channels*4; frame < frames; frame += 8, group += channels*4) {
            for (U32 ch = 0; ch < channels; ++ch) {
                const U8* p = compressed.data() + group + ch*4;
                for (size_t i = 0; i < 8 && frame+i < frames; ++i) {
                    const int nibble = (p[i/2] >> (4*(i%2))) & 15;
                    Put16(pcm.data() + ((frame+i)*channels+ch)*2,
                        U16(DecodeNibble(nibble, predictor[ch], index[ch])));
                }
            }
        }
        cachedBlock = block;
        return true;
    }
public:
    bool Open(const std::string& path) {
        file.open(path, std::ios::binary | std::ios::ate);
        if (!file) return false;
        const auto realSize = file.tellg();
        U8 buf[20]{};
        if (realSize < 12 || !ReadAt(0, buf, 12) ||
            std::memcmp(buf, "RIFF", 4) || std::memcmp(buf+8, "WAVE", 4)) return false;
        const U64 limit = (std::min)(U64(realSize), U64(Read32(buf+4))+8);
        U32 fact = 0;
        bool format = false;
        for (U64 pos = 12; pos+8 <= limit;) {
            if (!ReadAt(pos, buf, 8)) return false;
            const U32 length = Read32(buf+4);
            const U64 start = pos+8;
            if (length > limit-start) return false;
            if (!std::memcmp(buf, "fmt ", 4)) {
                if (length < 20 || !ReadAt(start, buf, 20) || Read16(buf) != 0x11 ||
                    Read16(buf+14) != 4 || Read16(buf+16) < 2) return false;
                channels = Read16(buf+2); rate = Read32(buf+4);
                blockBytes = Read16(buf+12); samples = Read16(buf+18);
                if ((channels != 1 && channels != 2) || !rate || rate > 384000 ||
                    blockBytes < channels*4 || (blockBytes-channels*4)%(channels*4) ||
                    samples != FramesInBlock(blockBytes)) return false;
                format = true;
            } else if (!std::memcmp(buf, "fact", 4) && length >= 4) {
                if (!ReadAt(start, buf, 4)) return false;
                fact = Read32(buf);
            } else if (!std::memcmp(buf, "data", 4) && !dataOffset) {
                dataOffset = start; dataSize = length;
            }
            pos = start + length + (length & 1);
        }
        if (!format || !dataSize) return false;
        const U64 frames = dataSize/blockBytes*samples + FramesInBlock(dataSize%blockBytes);
        if (!frames) return false;
        // Valid fact counts may trim padding in the last block, never whole
        // earlier blocks. Some radio rips have stale/truncated fact values.
        const U64 lastFrames = dataSize%blockBytes ? FramesInBlock(dataSize%blockBytes) : samples;
        const bool validFact = fact && U64(fact) <= frames && U64(fact) > frames-lastFrames;
        badFact = fact && !validFact;
        pcmSize = (validFact ? U64(fact) : frames)*channels*2;
        if (pcmSize > 0xFFFFFFFFull-36) return false;
        compressed.resize(blockBytes);
        pcm.resize(size_t(samples)*channels*2);
        std::memcpy(header.data(), "RIFF", 4); Put32(header.data()+4, U32(pcmSize+36));
        std::memcpy(header.data()+8, "WAVEfmt ", 8); Put32(header.data()+16, 16);
        Put16(header.data()+20, 1); Put16(header.data()+22, U16(channels));
        Put32(header.data()+24, rate); Put32(header.data()+28, rate*channels*2);
        Put16(header.data()+32, U16(channels*2)); Put16(header.data()+34, 16);
        std::memcpy(header.data()+36, "data", 4); Put32(header.data()+40, U32(pcmSize));
        return true;
    }
    bool IgnoredFact() const { return badFact; }
    U64 Length() const { return header.size()+pcmSize; }
    bool Seek(U64 pos) { if (pos > Length()) return false; cursor = pos; return true; }
    size_t Read(void* buffer, size_t requested) {
        auto* out = static_cast<U8*>(buffer);
        size_t written = 0;
        requested = size_t((std::min)(U64(requested), Length()-cursor));
        if (cursor < header.size()) {
            const size_t count = (std::min)(requested, header.size()-size_t(cursor));
            std::memcpy(out, header.data()+size_t(cursor), count);
            written += count; cursor += count;
        }
        const U64 blockPcmBytes = U64(samples)*channels*2;
        while (written < requested) {
            const U64 pos = cursor-header.size();
            const U64 block = pos/blockPcmBytes;
            const size_t within = size_t(pos%blockPcmBytes);
            if (!DecodeBlock(block)) break;
            const size_t count = (std::min)(requested-written, size_t(blockPcmBytes)-within);
            std::memcpy(out+written, pcm.data()+within, count);
            written += count; cursor += count;
        }
        return written;
    }
};
