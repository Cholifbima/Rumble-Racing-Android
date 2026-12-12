// local: reader for tools/rrpack.py files; included by graphics_thread.cpp.
#include "rr_pack.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#if defined(__ANDROID__)
#include <sys/resource.h>
#include <android_native_app_glue.h>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
extern "C" struct android_app *GetAndroidApp(void);
#endif
namespace rr_pack
{
namespace
{
    constexpr uint32_t Chunk = 65536, PerBlock = 16;

    // LZMA1 raw stream of known output size, written from the public format description.
    class Lzma
    {
        const uint8_t *in, *end;
        uint32_t range = 0xffffffffu, code = 0;
        bool bad = false;
        void normalize() { if (range < 0x1000000u) { range <<= 8; code = code << 8 | (in < end ? *in++ : (bad = true, 0)); } }
        uint32_t bit(uint16_t &p)
        {
            const uint32_t bound = (range >> 11) * p;
            uint32_t v;
            if (code < bound) { range = bound; p += (2048 - p) >> 5; v = 0; }
            else { range -= bound; code -= bound; p -= p >> 5; v = 1; }
            normalize();
            return v;
        }
        uint32_t tree(uint16_t *p, unsigned bits)
        { uint32_t m = 1; for (unsigned i = 0; i < bits; ++i) m = m << 1 | bit(p[m]); return m - (1u << bits); }
        uint32_t reverse(uint16_t *p, unsigned bits)
        { uint32_t m = 1, v = 0; for (unsigned i = 0; i < bits; ++i) { const uint32_t b = bit(p[m]); m = m << 1 | b; v |= b << i; } return v; }
        struct Length { uint16_t choice, choice2, low[16][8], mid[16][8], high[256]; };
        uint32_t length(Length &l, uint32_t s)
        {
            if (!bit(l.choice)) return 2 + tree(l.low[s], 3);
            if (!bit(l.choice2)) return 10 + tree(l.mid[s], 3);
            return 18 + tree(l.high, 8);
        }
        struct Model
        {
            uint16_t match[12][16], rep[12], rep0[12], rep1[12], rep2[12], rep0Long[12][16], slot[4][64], special[128], align[16];
            Length len, repLen;
            uint16_t literal[0x300 << 4];
        };
    public:
        bool decode(const uint8_t *source, size_t sourceSize, uint8_t *out, size_t size, unsigned lc, unsigned lp, unsigned pb)
        {
            if (sourceSize < 5 || lc + lp > 4 || pb > 4) return false;
            in = source + 1; end = source + sourceSize;
            for (int i = 0; i < 4; ++i) code = code << 8 | *in++;
            auto model = std::make_unique<Model>();
            for (uint16_t *p = reinterpret_cast<uint16_t *>(model.get()), *e = p + sizeof(Model) / 2; p < e; ++p) *p = 1024;
            auto &m = *model;
            uint32_t state = 0, r0 = 0, r1 = 0, r2 = 0, r3 = 0;
            size_t at = 0;
            while (at < size && !bad)
            {
                const uint32_t ps = at & ((1u << pb) - 1);
                if (!bit(m.match[state][ps]))
                {
                    const uint32_t prev = at ? out[at - 1] : 0;
                    uint16_t *p = m.literal + 0x300 * (((at & ((1u << lp) - 1)) << lc) + (prev >> (8 - lc)));
                    uint32_t symbol = 1;
                    if (state >= 7)
                    {
                        if (r0 >= at) return false;
                        uint32_t expect = out[at - r0 - 1];
                        do
                        {
                            const uint32_t b = expect >> 7 & 1; expect <<= 1;
                            const uint32_t v = bit(p[((1 + b) << 8) + symbol]);
                            symbol = symbol << 1 | v;
                            if (b != v) break;
                        } while (symbol < 256);
                    }
                    while (symbol < 256) symbol = symbol << 1 | bit(p[symbol]);
                    out[at++] = uint8_t(symbol);
                    state = state < 4 ? 0 : state < 10 ? state - 3 : state - 6;
                    continue;
                }
                uint32_t len;
                if (bit(m.rep[state]))
                {
                    if (!bit(m.rep0[state]))
                    {
                        if (!bit(m.rep0Long[state][ps]))
                        {
                            if (r0 >= at) return false;
                            out[at] = out[at - r0 - 1]; ++at;
                            state = state < 7 ? 9 : 11;
                            continue;
                        }
                    }
                    else
                    {
                        uint32_t d;
                        if (!bit(m.rep1[state])) d = r1;
                        else { if (!bit(m.rep2[state])) d = r2; else { d = r3; r3 = r2; } r2 = r1; }
                        r1 = r0; r0 = d;
                    }
                    len = length(m.repLen, ps);
                    state = state < 7 ? 8 : 11;
                }
                else
                {
                    r3 = r2; r2 = r1; r1 = r0;
                    len = length(m.len, ps);
                    state = state < 7 ? 7 : 10;
                    const uint32_t slot = tree(m.slot[std::min(len - 2, 3u)], 6);
                    r0 = slot;
                    if (slot >= 4)
                    {
                        const unsigned bits = (slot >> 1) - 1;
                        r0 = (2 | (slot & 1)) << bits;
                        if (slot < 14) r0 += reverse(m.special + r0 - slot, bits);
                        else
                        {
                            uint32_t v = 0;
                            for (unsigned i = bits - 4; i; --i)
                            {
                                range >>= 1; const uint32_t t = 0u - ((code -= range) >> 31);
                                code += range & t; v = (v << 1) + t + 1; normalize();
                            }
                            r0 += (v << 4) + reverse(m.align, 4);
                        }
                    }
                }
                if (r0 >= at || len > size - at) return false;
                for (const uint8_t *from = out + at - r0 - 1; len; --len) out[at++] = *from++;
            }
            return at == size && !bad;
        }
    };

    // Unpacked blocks wait in a file of the app's own folder instead of in memory (43 MB in a race): the phone keeps what it can in
    // its file cache and takes it back when memory is short, instead of ending the game. Without room there: in memory, as before.
    // PS2_PACK_MEMORY=1: always in memory (a test).
    class Store
    {
        std::mutex m; int fd = -2, made = 0; std::vector<int> spare;
    public:
        static constexpr uint32_t Bytes = Chunk * PerBlock;
        int put(const std::vector<uint8_t> &v)
        {
#if defined(__ANDROID__)
            int slot;
            {
                std::lock_guard lock(m);
                if (fd == -2)
                {
                    const auto *app = GetAndroidApp(); fd = -1;
                    if (const char *keep = std::getenv("PS2_PACK_MEMORY"); app && app->activity && app->activity->internalDataPath && !(keep && *keep == '1'))
                    {
                        const std::string path = std::string(app->activity->internalDataPath) + "/unpacked.tmp";
                        fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
                        if (fd >= 0) ::unlink(path.c_str()); // gone by itself when the game ends, however it ends
                    }
                    std::fprintf(stderr, "[rrpack] unpacked blocks %s%c", fd >= 0 ? "in a file" : "in memory", 10);
                }
                if (fd < 0 || v.size() > Bytes) return -1;
                if (spare.empty()) slot = made++; else { slot = spare.back(); spare.pop_back(); }
            }
            for (size_t done = 0; done < v.size();)
            {
                const ssize_t n = ::pwrite64(fd, v.data() + done, v.size() - done, off64_t(slot) * Bytes + off64_t(done));
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) { drop(slot); return -1; }
                done += size_t(n);
            }
            return slot;
#else
            (void)v; return -1;
#endif
        }
        bool get(int slot, uint32_t at, uint8_t *to, size_t n)
        {
#if defined(__ANDROID__)
            while (n)
            {
                const ssize_t got = ::pread64(fd, to, n, off64_t(slot) * Bytes + at);
                if (got < 0 && errno == EINTR) continue;
                if (got <= 0) return false;
                to += got; at += uint32_t(got); n -= size_t(got);
            }
            return true;
#else
            (void)slot; (void)at; (void)to; (void)n; return false;
#endif
        }
        void drop(int slot) { std::lock_guard lock(m); spare.push_back(slot); }
    };
    Store &store() { static Store *s = new Store; return *s; } // used by detached threads to the end
    struct Block
    {
        std::once_flag once; std::vector<uint8_t> data; int slot = -1; size_t size = 0; uint64_t used = 0;
        ~Block() { if (slot >= 0) store().drop(slot); }
    };
    struct Row { uint64_t at; uint32_t size, props; };
    struct Pack
    {
        FILE *file = nullptr;
        uint64_t bytes = 0;
        uint32_t unique = 0;
        std::string base;
        std::vector<uint32_t> table;
        std::vector<Row> rows;
        std::mutex io;
        std::atomic<bool> whole{false};
        std::map<uint32_t, std::shared_ptr<Block>> cache; // guarded by g_mutex
        ~Pack() { if (file) std::fclose(file); }
    };
    std::mutex g_mutex;
    std::map<std::string, std::shared_ptr<Pack>> g_packs; // null: plain file
    uint64_t g_clock = 0;

    std::shared_ptr<Pack> open(const std::string &path)
    {
        std::lock_guard lock(g_mutex);
        if (const auto it = g_packs.find(path); it != g_packs.end()) return it->second;
        auto p = std::make_shared<Pack>();
        struct { char magic[8]; uint64_t bytes; uint32_t chunks, unique, blocks, base; } h;
        p->file = std::fopen(path.c_str(), "rb");
        if (!p->file) return nullptr;
        bool ok = std::fread(&h, sizeof(h), 1, p->file) == 1 && !std::memcmp(h.magic, "RRPK1\0\0", 8);
        if (ok)
        {
            ok = h.base < 256 && h.chunks < 65536 && h.unique <= h.chunks && h.blocks == (h.unique + PerBlock - 1) / PerBlock &&
                h.chunks == (h.bytes + Chunk - 1) / Chunk;
            if (ok)
            {
                p->bytes = h.bytes; p->unique = h.unique; p->base.resize(h.base); p->table.resize(h.chunks); p->rows.resize(h.blocks);
                ok = std::fread(p->base.data(), 1, h.base, p->file) == h.base && std::fread(p->table.data(), 4, h.chunks, p->file) == h.chunks &&
                    std::fread(p->rows.data(), sizeof(Row), h.blocks, p->file) == h.blocks;
            }
            if (!ok) std::fprintf(stderr, "[rrpack] damaged header: %s%c", path.c_str(), 10);
        }
        if (!p->base.empty()) p->base = path.substr(0, path.find_last_of("/\\") + 1) + p->base;
        return g_packs[path] = ok ? p : nullptr;
    }

    size_t cachedBlocks() { size_t n = 0; for (auto &[name, p] : g_packs) if (p) n += p->cache.size(); return n; }

    std::shared_ptr<Block> block(Pack &p, uint32_t index)
    {
        std::shared_ptr<Block> b;
        {
            std::lock_guard lock(g_mutex);
            auto &slot = p.cache[index];
            if (!slot) slot = std::make_shared<Block>();
            slot->used = ++g_clock;
            b = slot;
            while (cachedBlocks() > 48) // At most 48 MB over all files; a track's whole audio file fits.
            {
                Pack *from = nullptr; uint32_t key = 0; uint64_t oldest = ~0ull;
                for (auto &[name, other] : g_packs)
                    if (other) for (auto &[k, v] : other->cache) if (v->used < oldest) { oldest = v->used; from = other.get(); key = k; }
                from->cache.erase(key);
            }
        }
        std::call_once(b->once, [&] {
            const Row &r = p.rows[index];
            std::vector<uint8_t> packed(r.size), raw(size_t(std::min(PerBlock, p.unique - index * PerBlock)) * Chunk);
            {
                std::lock_guard lock(p.io);
                if (std::fseek(p.file, long(r.at), SEEK_SET) || std::fread(packed.data(), 1, r.size, p.file) != r.size) return;
            }
            if (r.props == 0xffffffffu) { if (packed.size() == raw.size()) b->data = std::move(packed); }
            else if (Lzma().decode(packed.data(), packed.size(), raw.data(), raw.size(), r.props & 255, r.props >> 8 & 255, r.props >> 16 & 255))
                b->data = std::move(raw);
            b->size = b->data.size();
            if (b->size && (b->slot = store().put(b->data)) >= 0) std::vector<uint8_t>().swap(b->data);
        });
        return b;
    }

    // Streaming reads are sequential: decode the next block before it is needed.
    void prefetch(std::shared_ptr<Pack> pack, uint32_t index)
    {
        struct Queue
        {
            std::mutex m; std::condition_variable wake; std::deque<std::pair<std::shared_ptr<Pack>, uint32_t>> jobs;
            Queue()
            {
                std::thread([this] {
#if defined(__ANDROID__)
                    setpriority(PRIO_PROCESS, 0, 10);
#endif
                    for (;;)
                    {
                        std::unique_lock lock(m);
                        wake.wait(lock, [&] { return !jobs.empty(); });
                        auto job = jobs.front(); jobs.pop_front();
                        lock.unlock();
                        block(*job.first, job.second);
                    }
                }).detach();
            }
        };
        static Queue *queue = new Queue; // Lives as long as its detached thread.
        {
            std::lock_guard lock(g_mutex);
            if (pack->cache.count(index)) return;
        }
        std::lock_guard lock(queue->m);
        for (const auto &j : queue->jobs) if (j.first == pack && j.second == index) return;
        queue->jobs.emplace_back(std::move(pack), index);
        queue->wake.notify_one();
    }
}

bool size(const std::string &path, uint64_t &bytes)
{
    const auto p = open(path);
    if (p) bytes = p->bytes;
    return p != nullptr;
}

int64_t read(const std::string &path, uint64_t offset, uint8_t *destination, size_t bytes)
{
    const auto p = open(path);
    if (!p) return -1;
    if (offset >= p->bytes) return 0;
    bytes = size_t(std::min<uint64_t>(bytes, p->bytes - offset));
    for (size_t done = 0; done < bytes;)
    {
        const uint32_t chunk = uint32_t((offset + done) / Chunk), inside = uint32_t((offset + done) % Chunk);
        const size_t n = std::min<size_t>(Chunk - inside, bytes - done);
        const uint32_t ref = p->table[chunk];
        if (ref & 0x80000000u)
        {
            const uint64_t from = uint64_t(ref & 0x7fffffffu) * Chunk + inside;
            int64_t got = p->base.empty() || p->base == path ? -2 : read(p->base, from, destination + done, n);
            if (got == -1)
                if (FILE *f = std::fopen(p->base.c_str(), "rb"))
                { got = std::fseek(f, long(from), SEEK_SET) ? -2 : int64_t(std::fread(destination + done, 1, n, f)); std::fclose(f); }
            if (got != int64_t(n)) return -2;
        }
        else
        {
            if (ref >= p->unique) return -2;
            static const bool trace = std::getenv("PS2_PACK_TRACE") != nullptr;
            const auto begin = std::chrono::steady_clock::now();
            const auto b = block(*p, ref / PerBlock);
            if (const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count(); trace && ms > 2)
                std::fprintf(stderr, "[rrpack] wait %.0f ms %s chunk %u block %u%c", ms, path.c_str() + path.find_last_of('/') + 1, chunk, ref / PerBlock, 10);
            if (b->size < size_t(ref % PerBlock + 1) * Chunk) { std::fprintf(stderr, "[rrpack] damaged block: %s%c", path.c_str(), 10); return -2; }
            if (b->slot < 0) std::memcpy(destination + done, b->data.data() + size_t(ref % PerBlock) * Chunk + inside, n);
            else if (!store().get(b->slot, ref % PerBlock * Chunk + inside, destination + done, n)) { std::fprintf(stderr, "[rrpack] unpacked block not readable: %s%c", path.c_str(), 10); return -2; }
            // Track audio is read at random (commentary, crowd): unpack all of it in the background.
            if (path.find(".AV") != std::string::npos && !p->whole.exchange(true))
                for (uint32_t i = 0; i < p->rows.size() && i < 40; ++i) prefetch(p, i);
            if (ref % PerBlock >= 2 && ref / PerBlock + 1 < p->rows.size()) prefetch(p, ref / PerBlock + 1);
        }
        done += n;
    }
    return int64_t(bytes);
}
}
