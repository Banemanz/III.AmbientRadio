#pragma once
#include <fstream>
#include <vector>
#include <string>
#include <algorithm>
#include <cctype>

// Explicit station files keep priority. If a WAV or ADF entry is missing,
// accept an MP3 with the same basename. Resolve once at INI load time so the
// interior and exterior streams always open the same file. The MP3 PLAYER
// playlist is separate; it is not a single broadcast file.
template<class FileExists>
std::string ResolveStationFile(const std::string& gameFolder,
    const std::string& configuredFile, FileExists exists)
{
    if (configuredFile.empty() || exists(gameFolder + configuredFile))
        return configuredFile;

    const auto dot = configuredFile.find_last_of('.');
    const auto slash = configuredFile.find_last_of("\\/");
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return configuredFile;

    std::string extension = configuredFile.substr(dot);
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension != ".wav" && extension != ".adf")
        return configuredFile;

    const std::string mp3 = configuredFile.substr(0, dot) + ".mp3";
    return exists(gameFolder + mp3) ? mp3 : configuredFile;
}


// ADF is bytewise XOR, not a separate codec. Read/decrypt in large chunks,
// cancel obsolete workers before allocation/each chunk, and reject short reads.
template<class Byte, class Cancelled>
bool LoadDecryptedAdf(const std::string& path, std::vector<Byte>& output, Cancelled cancelled)
{
    if (cancelled()) return false;
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return false;
    const std::streamoff length = file.tellg();
    if (length <= 0 || static_cast<unsigned long long>(length) > output.max_size() ||
        cancelled()) return false;
    file.seekg(0);
    try { output.resize(static_cast<size_t>(length)); }
    catch (...) { return false; }
    const size_t chunkSize = 1024 * 1024;
    for (size_t offset = 0; offset < output.size();) {
        if (cancelled()) { output.clear(); return false; }
        const size_t count = (std::min)(chunkSize, output.size() - offset);
        if (!file.read(reinterpret_cast<char*>(output.data() + offset),
            static_cast<std::streamsize>(count))) {
            output.clear(); return false;
        }
        for (size_t i = offset; i < offset + count; ++i) output[i] ^= 0x22;
        offset += count;
    }
    return !cancelled();
}
