// wav_io.h - minimal 16-bit PCM WAV reader for the PC tools (not used on the device).
#pragma once

#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

// Reads a 16-bit PCM WAV file, one vector per channel. Returns false and sets err on failure.
inline bool readWavChannels(const char* path, std::vector<std::vector<int16_t>>& out, int& fs,
                            std::string& err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "cannot open file"; return false; }
    char id[4];
    uint32_t size = 0;
    f.read(id, 4); f.read(reinterpret_cast<char*>(&size), 4);
    if (!f || std::memcmp(id, "RIFF", 4) != 0) { err = "not a RIFF file"; return false; }
    f.read(id, 4);
    if (!f || std::memcmp(id, "WAVE", 4) != 0) { err = "not a WAVE file"; return false; }

    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    bool haveFmt = false;
    while (f.read(id, 4) && f.read(reinterpret_cast<char*>(&size), 4)) {
        if (std::memcmp(id, "fmt ", 4) == 0) {
            std::vector<char> b(size);
            f.read(b.data(), size);
            std::memcpy(&format, &b[0], 2);
            std::memcpy(&channels, &b[2], 2);
            std::memcpy(&rate, &b[4], 4);
            std::memcpy(&bits, &b[14], 2);
            if (format == 0xFFFE && size >= 26) std::memcpy(&format, &b[24], 2);  // extensible
            haveFmt = true;
        } else if (std::memcmp(id, "data", 4) == 0) {
            if (!haveFmt) { err = "data before fmt"; return false; }
            if (format != 1 || bits != 16 || channels == 0) { err = "need 16-bit PCM"; return false; }
            const size_t frames = size / (2u * channels);
            std::vector<int16_t> inter(frames * channels);
            f.read(reinterpret_cast<char*>(inter.data()), static_cast<std::streamsize>(inter.size() * 2));
            out.assign(channels, std::vector<int16_t>(frames));
            for (size_t i = 0; i < frames; ++i)
                for (int c = 0; c < channels; ++c) out[c][i] = inter[i * channels + c];
            fs = static_cast<int>(rate);
            return true;
        } else {
            f.seekg(size + (size & 1u), std::ios::cur);   // skip other chunks (padded to even)
        }
    }
    err = "no data chunk";
    return false;
}

// Reads a 16-bit PCM WAV file, averaging channels to mono. Returns false and sets err on failure.
inline bool readWav(const char* path, std::vector<int16_t>& out, int& fs, std::string& err) {
    std::vector<std::vector<int16_t>> ch;
    if (!readWavChannels(path, ch, fs, err)) return false;
    out.assign(ch[0].size(), 0);
    for (size_t i = 0; i < out.size(); ++i) {
        int acc = 0;
        for (const auto& c : ch) acc += c[i];
        out[i] = static_cast<int16_t>(acc / static_cast<int>(ch.size()));
    }
    return true;
}
