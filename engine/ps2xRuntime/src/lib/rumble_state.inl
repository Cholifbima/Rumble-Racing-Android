    // local: what makes a car move (docs/ONLINE_PLAN.md A3). Included by rumble_touch.inl, before the fixed steps.
    uint32_t stateAt(uint8_t *ram, uint32_t at) { const uint32_t v = word(ram, at) & 0x1ffffff; return v >= 0x100000 && v < 0x1fff000 ? v : 0; }
    // The blocks of a car: racer, pad record, vehicle, body, collider (0: none).
    struct CarAt { uint32_t racer = 0, pad = 0, vehicle = 0, body = 0, collider = 0; };
    CarAt carAt(uint8_t *ram, uint32_t i)
    {
        CarAt c; if (i >= 8 || i >= word(ram, 0x1f2270) || !(c.racer = stateAt(ram, 0x1f2280 + i * 4))) return {};
        c.pad = stateAt(ram, c.racer + 0x158); c.vehicle = stateAt(ram, c.racer + 0xec); if (!c.vehicle) return {};
        c.body = stateAt(ram, c.vehicle + 0xc); c.collider = stateAt(ram, c.vehicle + 0x10); return c.body && c.collider ? c : CarAt{};
    }
    // What makes a car go where it goes, as byte ranges of its blocks: found with the test below (2026-12-16; tracks 0, 5, 8, 12).
    // Racer+74, +B0, +C8, +114 and +118 found in the race itself (halve.py, tracks 5, 6 and 12). Racer+A4 (the next racer on the same piece of the track), racer+B4 (that piece) and vehicle+18 (the car it touched) are addresses: good within one game, to be named otherwise between two.
    struct Part { uint32_t CarAt::*of; uint32_t from, to; };
    static constexpr Part kCarState[] = {
        {&CarAt::racer, 0x28, 0x4c}, {&CarAt::racer, 0x74, 0x78}, {&CarAt::racer, 0xa4, 0xa8}, {&CarAt::racer, 0xb0, 0xb8}, {&CarAt::racer, 0xc8, 0xcc}, {&CarAt::racer, 0xd8, 0xdc}, {&CarAt::racer, 0xf0, 0x104}, {&CarAt::racer, 0x114, 0x128},
        {&CarAt::racer, 0x134, 0x148},
        {&CarAt::pad, 0x0, 0xf0}, // the pad record is B0 long, for one car of a race F0 (its allocation header says: padLength); +4C-64, 8C, 94, C0, C8 found with PS2_TEST_CARSTATE=2 (tracks 1, 5)
        // Vehicle, collider and body whole (2026-12-16, owner's choice): word by word every track brought new ones (PROGRESS 50 lists those found).
        // A vehicle block is B40 or B80 long, a collider 400 or 440 (allocation steps); nothing past vehicle+B18 or collider+28C was ever needed.
        {&CarAt::vehicle, 0x0, 0xb40}, {&CarAt::collider, 0x0, 0x400}, {&CarAt::body, 0x0, 0x200},
    };
    // The game's allocation header before a block: its start, then its length with these 8 bytes. A pad record is B0 or F0 long.
    static uint32_t padLength(uint8_t *ram, uint32_t pad) { const uint32_t n = word(ram, pad - 4); return n == 0xb8 || n == 0xf8 ? n - 8 : 0xb0; }
    static uint32_t partLength(uint8_t *ram, const CarAt &c, const Part &p) { return p.of == &CarAt::pad ? std::min(p.to, padLength(ram, c.pad)) - p.from : p.to - p.from; }
    static constexpr uint32_t kCarStateSize = [] { uint32_t n = 0; for (const Part &p : kCarState) n += p.to - p.from; return n; }();
    bool takeCarState(uint8_t *ram, uint32_t i, uint8_t *to)
    {
        const CarAt c = carAt(ram, i); if (!c.body) return false;
        for (const Part &p : kCarState) { const uint32_t n = p.to - p.from, m = c.*p.of ? partLength(ram, c, p) : 0; std::memcpy(to, ram + c.*p.of + p.from, m); std::memset(to + m, 0, n - m); to += n; }
        return true;
    }
    bool putCarState(uint8_t *ram, uint32_t i, const uint8_t *from)
    {
        const CarAt c = carAt(ram, i); if (!c.body) return false;
        for (const Part &p : kCarState) { if (c.*p.of) std::memcpy(ram + c.*p.of + p.from, from, partLength(ram, c, p)); from += p.to - p.from; }
        return true;
    }
    // PS2_TEST_CARSTATE=1 with PS2_TEST_SENSE: instead of single words, whole cars. Everything of a car that changed within the last second
    // is put back to what it was (=1: its racer, pad, vehicle, collider and body; =2: the rest of its memory too, without addresses) and then
    // only its state above is put as it is now; a second (60 steps) later the race must be where it goes without that. Tries 2-9: one car each, 10: all.
    // =3: as 1 without putting the state (must differ). PS2_TEST_SENSE_REST=1: single words again, only those of the blocks that are not in the state, 60 steps.
    // Both =1 (or CARSTATE=2: with its heap words) together: for every car that failed, which groups of up to 8 such words do it, then which of them alone.
    // PS2_TEST_SENSE=clock[,clock] (PC, with PS2_FIXED_STEP and PS2_TEST_STEPLOG): at those steps every word of every car that changed within
    // the last second is, one at a time, put back to what it was then; six steps are run from the same memory, and the log (steplog.sense)
    // says how far that car and the others came out from where they go without it. A word without effect need not be sent.
    struct Sense
    {
        struct Word { uint32_t car, at; const char *of; uint32_t off; };
        static int whole() { static const int v = [] { const char *s = std::getenv("PS2_TEST_CARSTATE"); return s ? std::atoi(s) : 0; }(); return v; }
        static bool rest() { static const bool v = std::getenv("PS2_TEST_SENSE_REST") != nullptr; return v; }
        static uint32_t steps() { return whole() || rest() ? 60 : 6; }
        std::vector<std::vector<Word>> groups; // of the cars that failed
        size_t tries() const { return whole() ? 11 + groups.size() : words.size() + 2; }
        static bool inState(uint8_t *ram, const CarAt &c, uint32_t at) { for (const Part &p : kCarState) if (const uint32_t b = c.*p.of; b && at >= b + p.from && at < b + p.from + partLength(ram, c, p)) return true; return false; }
        std::vector<uint8_t> base, old; std::array<uint8_t, 0x4000> pad{}; std::vector<Word> words; std::array<std::array<float, 15>, 8> plain{}; size_t trial = 0; uint32_t clock = 0; double again = 0; bool trying = false;
        static bool wanted(uint32_t c, uint32_t ahead)
        {
            static const std::vector<uint32_t> at = [] { std::vector<uint32_t> v; if (const char *s = std::getenv("PS2_TEST_SENSE")) for (char *e; *s; s = *e == ',' ? e + 1 : e) { v.push_back(uint32_t(std::strtoul(s, &e, 10))); if (e == s) break; } return v; }();
            return std::find(at.begin(), at.end(), c + ahead) != at.end();
        }
        static std::array<float, 15> carPlace(uint8_t *ram, uint32_t i)
        {
            std::array<float, 15> p{}; const CarAt c = carAt(ram, i); if (!c.body) return p; uint32_t n = 0;
            for (uint32_t o : {0xd0u, 0x60u, 0xa0u, 0xb0u, 0xc0u}) for (uint32_t k = 0; k < 3; ++k) std::memcpy(&p[n++], ram + c.body + o + k * 4, 4);
            return p;
        }
        static std::FILE *log() { static std::FILE *f = [] { const char *v = std::getenv("PS2_TEST_STEPLOG"); return v ? std::fopen((std::string(v) + ".sense").c_str(), "w") : nullptr; }(); return f; }
        void find(uint8_t *ram)
        {
            words.clear(); groups.clear(); std::vector<uint32_t> starts; for (uint32_t i = 0; i < 8; ++i) if (const CarAt c = carAt(ram, i); c.body) starts.push_back(c.vehicle);
            std::sort(starts.begin(), starts.end());
            for (uint32_t i = 0; i < 8; ++i)
            {
                const CarAt c = carAt(ram, i); if (!c.body) continue;
                std::vector<CarAt> others; for (uint32_t j = 0; j < 8; ++j) if (j != i) if (const CarAt o = carAt(ram, j); o.body) others.push_back(o);
                uint32_t end = c.vehicle + 0x2a000; for (uint32_t s : starts) if (s > c.vehicle) { end = std::min(end, s - 0x800); break; }
                const auto add = [&](uint32_t from, uint32_t to, const char *of) {
                    for (uint32_t a = from; a < to; a += 4)
                    {
                        const uint32_t now = word(ram, a), was = word(old.data(), a); if (now == was) continue;
                        if (*of != 'h' || a < c.vehicle || a >= c.collider + 0x100000) { words.push_back({i, a, of, a - from}); continue; }
                        if (a < c.collider) words.push_back({i, a, "vehicle", a - c.vehicle});
                        else if (a < c.body) words.push_back({i, a, "collider", a - c.collider});
                        else if (a < c.body + 0x200) words.push_back({i, a, "body", a - c.body});
                        else if (!std::any_of(others.begin(), others.end(), [&](const CarAt &o) { return inState(ram, o, a); })) words.push_back({i, a, "heap", a - c.vehicle}); // not another car's state (a pad record may lie here)
                    }
                };
                add(c.racer, c.racer + 0x190, "racer"); if (c.pad) add(c.pad, c.pad + padLength(ram, c.pad), "pad"); add(c.vehicle, end, "h");
            }
            if (rest() && !whole()) std::erase_if(words, [&](const Word &w) {
                if (*w.of == 'h') return true;
                return inState(ram, carAt(ram, w.car), w.at); });
        }
        static bool pointer(uint32_t v) { return v >= 0x100000 && v < 0x2000000 && !(v & 3); }
        void pokeCar(uint8_t *ram, uint32_t i)
        {
            std::array<uint8_t, kCarStateSize> now; if (!takeCarState(ram, i, now.data())) return;
            for (const Word &w : words) if (w.car == i && (*w.of != 'h' || (whole() == 2 && !pointer(word(old.data(), w.at)) && !pointer(word(ram, w.at))))) put(ram, w.at, word(old.data(), w.at));
            if (whole() != 3) putCarState(ram, i, now.data());
        }
        void poke(uint8_t *ram, size_t t) // trials 0 and 1 change nothing: the measure, and that it can be repeated
        {
            if (whole() && t >= 11) { if (t - 11 < groups.size()) for (const Word &w : groups[t - 11]) put(ram, w.at, word(old.data(), w.at)); return; }
            if (whole()) { for (uint32_t i = 0; i < 8; ++i) if (t == i + 2 || t == 10) pokeCar(ram, i); return; }
            if (t < 2 || t - 2 >= words.size()) return;
            const uint32_t a = words[t - 2].at, v = word(old.data(), a); if (rest() || (!pointer(v) && !pointer(word(ram, a)))) put(ram, a, v);
        }
        void measure(uint8_t *ram)
        {
            if (!trial) { for (uint32_t i = 0; i < 8; ++i) plain[i] = carPlace(ram, i); return; }
            double own = 0, others = 0, speed = 0, turn = 0; const uint32_t me = trial < 2 ? 99 : whole() && trial > 10 ? groups[trial - 11][0].car : whole() ? uint32_t(trial - 2) : words[trial - 2].car;
            for (uint32_t i = 0; i < 8; ++i)
            {
                const auto p = carPlace(ram, i); double d[3]{}; for (uint32_t k = 0; k < 15; ++k) { const double x = std::fabs(double(p[k]) - double(plain[i][k])); double &m = d[k < 3 ? 0 : k < 6 ? 1 : 2]; m = std::max(m, std::isfinite(x) ? x : 1e9); }
                if (i == me) { own = d[0]; speed = d[1]; turn = d[2]; } else others = std::max(others, std::max(d[0], std::max(d[1], d[2])));
            }
            if (!log()) return;
            if (trial == 1) { again = others; std::fprintf(log(), "# clock %u: %zu words, the same again differs by %g\n", clock, words.size(), others); return; }
            if (whole() && trial > 10)
            {
                if (own + speed + turn + others > 0)
                {
                    std::fprintf(log(), "%u why %u: own %.3g others %.3g:", clock, me, std::max(own, std::max(speed, turn)), others);
                    for (const Word &w : groups[trial - 11]) std::fprintf(log(), " %s+%x@%x %x<%x", w.of, w.off, w.at, word(base.data(), w.at), word(old.data(), w.at));
                    std::fputc(10, log());
                    if (const auto g = groups[trial - 11]; g.size() > 1) for (const Word &w : g) groups.push_back({w});
                }
                return;
            }
            if ((whole() == 1 || whole() == 2) && rest() && trial < 10 && own + speed + turn + others > 0) // =2: the heap words too (not addresses), 16 to a group
            {
                const CarAt c = carAt(base.data(), me); std::vector<Word> g;
                const size_t n = whole() == 2 ? 16 : 8;
                for (const Word &w : words) if (w.car == me && !inState(base.data(), c, w.at) && (*w.of != 'h' || (whole() == 2 && !pointer(word(old.data(), w.at)) && !pointer(word(base.data(), w.at))))) { g.push_back(w); if (g.size() == n) { groups.push_back(g); g.clear(); } }
                if (!g.empty()) groups.push_back(g);
            }
            if (whole()) { std::fprintf(log(), "%u car %s state %u bytes: own %.9g %.9g %.9g others %.9g\n", clock, trial == 10 ? "all" : std::to_string(trial - 2).c_str(), kCarStateSize, own, speed, turn, others); return; }
            const Word &w = words[trial - 2]; const uint32_t now = word(base.data(), w.at), was = word(old.data(), w.at);
            std::fprintf(log(), "%u %u %s %x %x %08x %08x %s %.9g %.9g %.9g %.9g\n", clock, w.car, w.of, w.off, w.at, now, was, pointer(now) || pointer(was) ? "pointer" : "word", own, speed, turn, others);
        }
    } sense;
    // PS2_TEST_CARSTATE_RACE=clock: in the race itself, from that clock on (the test's autopilot sets itself up in the first seconds), every second all that all cars' blocks hold is put back to the second before and then only
    // their state is put as it is. Addresses outside the state stay: they are this game's own (sounds, effects; old ones hang it), and racer+C4 (byte +C6: who drives). PS2_TEST_CARSTATE_ONLY=from-to (hex, 10000 racer, 20000 pad, 30000 vehicle, 40000 collider, 50000 body, + offset): only these. The race must stay the one without this (tools/stepcmp.py).
    void carStateRace(uint8_t *ram, uint32_t clock)
    {
        static const uint32_t first = [] { const char *s = std::getenv("PS2_TEST_CARSTATE_RACE"); return s ? uint32_t(std::atoi(s)) : 0; }(); if (!first || clock < first || clock % 1200 || replaying(ram)) return;
        static const std::array<uint32_t, 2> only = [] { std::array<uint32_t, 2> v{0, ~0u}; if (const char *s = std::getenv("PS2_TEST_CARSTATE_ONLY")) { char *e; v[0] = uint32_t(std::strtoul(s, &e, 16)); if (*e) v[1] = uint32_t(std::strtoul(e + 1, nullptr, 16)); } return v; }();
        static std::array<std::vector<uint8_t>, 8> before; static uint32_t times = 0;
        for (uint32_t i = 0; i < 8; ++i)
        {
            const CarAt c = carAt(ram, i); if (!c.body) continue;
            if (clock == first) std::fprintf(stderr, "[state] car %u: vehicle %x long, collider %x long%c", i, c.collider - c.vehicle, c.body - c.collider, 10);
            const std::pair<uint32_t, uint32_t> blocks[] = {{c.racer, 0x190}, {c.pad, c.pad ? padLength(ram, c.pad) : 0}, {c.vehicle, c.collider - c.vehicle}, {c.collider, c.body - c.collider}, {c.body, 0x200}};
            std::vector<uint8_t> now; for (const auto &[at, n] : blocks) if (at) now.insert(now.end(), ram + at, ram + at + n);
            std::array<uint8_t, kCarStateSize> state; takeCarState(ram, i, state.data());
            if (clock > first && before[i].size() == now.size()) { const uint8_t *from = before[i].data(); uint32_t block = 0; for (const auto &[at, n] : blocks) if (block += 0x10000; at) { for (uint32_t o = 0; o < n; o += 4) { uint32_t v; std::memcpy(&v, from + o, 4); const uint32_t now = word(ram, at + o); if (!Sense::pointer(v) && !Sense::pointer(now) && !(at == c.racer && o == 0xc4) && block + o >= only[0] && block + o < only[1]) put(ram, at + o, v); } from += n; } putCarState(ram, i, state.data()); ++times; }
            before[i] = std::move(now);
        }
        if (clock % 12000 == 0) std::fprintf(stderr, "[state] %u s: cars put back and given their state %u times, %u bytes each%c", clock / 1200, times, kCarStateSize, 10);
    }
