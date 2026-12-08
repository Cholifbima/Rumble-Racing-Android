#pragma once
// local: the phone's own copy of tools/rrpack.py, so a disc image can be packed while it is installed.
// Same file format (RRPK1), read by rr_pack.inl: 64 KB chunks, repeated chunks stored once, 16 chunks per LZMA1 block,
// the best of three literal settings per block. An .AV2 file may borrow chunks of its .AV partner ("base").
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
extern "C" {
#include "LzmaEnc.h"
}

namespace rr_pack_make
{
    inline constexpr uint32_t kChunk = 65536, kPer = 16;
    inline void *lzAlloc(ISzAllocPtr, size_t n) { return ::operator new(n, std::nothrow); }
    inline void lzFree(ISzAllocPtr, void *p) { ::operator delete(p); }
    inline const ISzAlloc kAlloc{lzAlloc, lzFree};

    // Smallest of the three settings rrpack tries; raw (props 0xffffffff) when none saves 3 %.
    inline std::vector<uint8_t> best(const std::vector<uint8_t> &raw, uint32_t &props)
    {
        std::vector<uint8_t> out = raw, z(raw.size() + raw.size() / 2 + 4096); props = 0xffffffffu;
        static constexpr int settings[3][3] = {{3, 0, 2}, {0, 4, 4}, {0, 2, 2}};
        for (const auto &s : settings)
        {
            CLzmaEncProps p; LzmaEncProps_Init(&p);
            p.level = 9; p.dictSize = 1 << 20; p.lc = s[0]; p.lp = s[1]; p.pb = s[2]; p.fb = 273; p.writeEndMark = 0; p.numThreads = 1;
            SizeT length = z.size(); Byte header[5]; SizeT headerSize = 5;
            if (LzmaEncode(z.data(), &length, raw.data(), raw.size(), &p, header, &headerSize, 0, nullptr, &kAlloc, &kAlloc) != SZ_OK) continue;
            if (length < std::min<size_t>(out.size(), size_t(double(raw.size()) * 0.97))) { out.assign(z.begin(), z.begin() + length); props = uint32_t(s[0] | s[1] << 8 | s[2] << 16); }
        }
        return out;
    }
    inline uint64_t hash(const uint8_t *d, size_t n) { uint64_t h = 1469598103934665603ull; for (size_t i = 0; i < n; ++i) h = (h ^ d[i]) * 1099511628211ull; return h; }

    // data: the whole file. Writes `to`, packed when that saves 3 %, else plain. done grows with the bytes handled.
    inline bool pack(const std::vector<uint8_t> &data, const std::string &name, const std::vector<uint8_t> *base, const std::string &baseName,
                     const std::string &to, std::atomic<uint64_t> &done)
    {
        const auto plain = [&] {
            FILE *f = std::fopen(to.c_str(), "wb"); if (!f) return false;
            const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size(); done += data.size();
            return std::fclose(f) == 0 && ok;
        };
        std::string upper = name; for (char &c : upper) c = char(std::toupper(uint8_t(c)));
        if (data.size() < (1u << 20) || upper.rfind("SLUS", 0) == 0) return plain();

        std::unordered_multimap<uint64_t, uint32_t> known; // hash -> table value
        std::vector<std::vector<uint8_t>> unique; std::vector<uint32_t> table; std::vector<const uint8_t *> baseChunks;
        const auto find = [&](const std::vector<uint8_t> &b, uint64_t h) -> int64_t {
            for (auto [i, e] = known.equal_range(h); i != e; ++i)
            {
                const uint8_t *other = i->second & 0x80000000u ? baseChunks[i->second & 0x7fffffffu] : unique[i->second].data();
                if (!std::memcmp(other, b.data(), kChunk)) return i->second;
            }
            return -1;
        };
        const bool shares = base && !baseName.empty();
        if (shares)
            for (size_t i = 0; i + kChunk <= base->size(); i += kChunk)
            {
                std::vector<uint8_t> b(base->begin() + i, base->begin() + i + kChunk); const uint64_t h = hash(b.data(), kChunk);
                baseChunks.push_back(base->data() + i);
                if (find(b, h) < 0) known.emplace(h, 0x80000000u | uint32_t(baseChunks.size() - 1));
            }
        for (size_t i = 0; i < data.size(); i += kChunk)
        {
            std::vector<uint8_t> b(kChunk, 0); std::memcpy(b.data(), data.data() + i, std::min<size_t>(kChunk, data.size() - i));
            const uint64_t h = hash(b.data(), kChunk); int64_t at = find(b, h);
            if (at < 0) { at = int64_t(unique.size()); known.emplace(h, uint32_t(at)); unique.push_back(std::move(b)); }
            table.push_back(uint32_t(at));
        }
        const size_t count = (unique.size() + kPer - 1) / kPer;
        std::vector<std::vector<uint8_t>> blocks(count); std::vector<uint32_t> props(count); std::atomic<size_t> next{0};
        std::vector<std::thread> workers; const unsigned threads = std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
        const uint64_t per = data.size() / std::max<size_t>(count, 1);
        for (unsigned t = 0; t < threads; ++t)
            workers.emplace_back([&] {
                for (size_t k; (k = next++) < count;)
                {
                    std::vector<uint8_t> raw; raw.reserve(kChunk * kPer);
                    for (size_t j = k * kPer; j < std::min(unique.size(), (k + 1) * kPer); ++j) raw.insert(raw.end(), unique[j].begin(), unique[j].end());
                    blocks[k] = best(raw, props[k]); done += per;
                }
            });
        for (auto &w : workers) w.join();

        std::vector<uint8_t> head(8 + 24); std::memcpy(head.data(), "RRPK1\0\0\0", 8);
        const auto put32 = [](std::vector<uint8_t> &v, size_t at, uint32_t x) { std::memcpy(v.data() + at, &x, 4); };
        const uint64_t size = data.size(); std::memcpy(head.data() + 8, &size, 8);
        put32(head, 16, uint32_t(table.size())); put32(head, 20, uint32_t(unique.size())); put32(head, 24, uint32_t(count)); put32(head, 28, shares ? uint32_t(baseName.size()) : 0);
        if (shares) head.insert(head.end(), baseName.begin(), baseName.end());
        for (const uint32_t v : table) { head.resize(head.size() + 4); put32(head, head.size() - 4, v); }
        uint64_t at = head.size() + 16 * count; std::vector<uint8_t> rows(16 * count);
        for (size_t k = 0; k < count; ++k) { std::memcpy(rows.data() + 16 * k, &at, 8); put32(rows, 16 * k + 8, uint32_t(blocks[k].size())); put32(rows, 16 * k + 12, props[k]); at += blocks[k].size(); }
        if (double(at) > double(data.size()) * 0.97) { done -= std::min<uint64_t>(done, per * count); return plain(); }
        FILE *f = std::fopen(to.c_str(), "wb"); if (!f) return false;
        bool ok = std::fwrite(head.data(), 1, head.size(), f) == head.size() && std::fwrite(rows.data(), 1, rows.size(), f) == rows.size();
        for (const auto &b : blocks) ok = ok && std::fwrite(b.data(), 1, b.size(), f) == b.size();
        if (const uint64_t rest = data.size() - std::min<uint64_t>(data.size(), per * count)) done += rest;
        return std::fclose(f) == 0 && ok;
    }
}
