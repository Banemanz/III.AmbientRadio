#pragma once
#include "ImaWave.h"
#include "bass/bass.h"
#include <atomic>
#include <memory>
#include <cmath>
#include <string>

extern void QueueRadioWorkerLog(const std::string& message);

// The creator and the BASS close callback own separate references. A failed
// create may already have called close; the idempotent close handles both cases.
struct ImaBassFile {
    ImaWave wave;
    std::atomic<int> refs{2};
    std::atomic<bool> closed{false};
    static void Release(ImaBassFile* f) { if (f->refs.fetch_sub(1) == 1) delete f; }
    static void CALLBACK Close(void* user) {
        auto* f = static_cast<ImaBassFile*>(user);
        if (!f->closed.exchange(true)) Release(f);
    }
    static QWORD CALLBACK Length(void* user) { return static_cast<ImaBassFile*>(user)->wave.Length(); }
    static DWORD CALLBACK Read(void* buffer, DWORD len, void* user) {
        const auto n = static_cast<ImaBassFile*>(user)->wave.Read(buffer, len);
        return n ? DWORD(n) : DWORD(-1);
    }
    static BOOL CALLBACK Seek(QWORD pos, void* user) {
        return static_cast<ImaBassFile*>(user)->wave.Seek(pos) ? TRUE : FALSE;
    }
};

inline HSTREAM OpenBroadcastFile(const std::string& path, DWORD flags = BASS_SAMPLE_LOOP) {
    // Inspect the WAV header rather than infer the codec from the file name.
    // Non-IMA formats retain BASS's existing exact-path decoder.
    auto f = std::make_unique<ImaBassFile>();
    if (f->wave.Open(path)) {
        const bool badFact = f->wave.IgnoredFact();
        const BASS_FILEPROCS procs{ImaBassFile::Close, ImaBassFile::Length, ImaBassFile::Read, ImaBassFile::Seek};
        auto* raw = f.release();
        HSTREAM stream = BASS_StreamCreateFileUser(STREAMFILE_NOBUFFER, flags, &procs, raw);
        if (!stream) ImaBassFile::Close(raw);
        ImaBassFile::Release(raw);
        if (stream) {
            QueueRadioWorkerLog("IMA ADPCM: seekable PCM block stream (" + path +
                (badFact ? "; ignored invalid fact sample count)" : ")"));
            return stream;
        }
    }
    return BASS_StreamCreateFile(FALSE, path.c_str(), 0, 0, flags);
}

inline double WrapBroadcastMs(double ms, double duration) {
    if (!std::isfinite(ms) || !std::isfinite(duration) || duration <= 0) return 0;
    ms = std::fmod(ms, duration);
    return ms < 0 ? ms+duration : ms;
}

// BASS positions are decoded PCM bytes (NOT compressed WAV bytes). Explicitly
// clear trim/loop markers; the entire broadcast is the loop. Verify each seek.
inline bool SeekBroadcast(HSTREAM stream, double timeline, const std::string& label) {
    BASS_ChannelSetPosition(stream, 0, BASS_POS_LOOP);
    BASS_ChannelSetPosition(stream, 0, BASS_POS_END);
    const QWORD length = BASS_ChannelGetLength(stream, BASS_POS_BYTE);
    if (length == QWORD(-1) || !length) {
        QueueRadioWorkerLog("Radio: invalid stream length (" + label + ")");
        return false;
    }
    const double duration = BASS_ChannelBytes2Seconds(stream, length)*1000.0;
    if (!std::isfinite(duration) || duration <= 0) return false;
    const double ms = WrapBroadcastMs(timeline, duration);
    const QWORD pos = BASS_ChannelSeconds2Bytes(stream, ms/1000.0);
    if (pos == QWORD(-1) || !BASS_ChannelSetPosition(stream, pos, BASS_POS_BYTE)) {
        QueueRadioWorkerLog("Radio: seek failed (" + label + "), requested " +
            std::to_string(ms) + " ms; BASS error " + std::to_string(BASS_ErrorGetCode()));
        return false;
    }
    const QWORD actual = BASS_ChannelGetPosition(stream, BASS_POS_BYTE);
    QueueRadioWorkerLog("Radio: [" + label + "] seek " + std::to_string(ms) +
        " / " + std::to_string(duration) + " ms (full-file loop)");
    if (actual != QWORD(-1)) {
        const double actualMs = BASS_ChannelBytes2Seconds(stream, actual)*1000.0;
        if (std::fabs(actualMs-ms) > 250)
            QueueRadioWorkerLog("Radio: seek mismatch (" + label + ") " +
                std::to_string(ms) + " -> " + std::to_string(actualMs) + " ms");
    }
    return true;
}
