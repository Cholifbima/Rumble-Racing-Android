    // local: the games of one race talk (docs/ONLINE_PLAN.md). Included by rumble_touch.inl; off unless PS2_NET_PORT is set (with PS2_FIXED_STEP=1).
    // PS2_NET_PORT=port (this game's), PS2_NET_SEAT=0-7 (this game's), PS2_NET_SEATS=seat:slot,... (who races, and where on the grid),
    // PS2_NET_NAMES=slot:name,..., PS2_NET_RACE=the room's race number. Over the internet: PS2_NET_LOBBY=host:port and PS2_NET_CODE=room;
    // on one Wi-Fi (two players): PS2_NET_PEER=host:port, unset on seat 0: the address the first right packet came from.
    // PS2_NET_FUZZ=n (a test): also n broken packets with each, all of which the others must throw away.
    // Who owns what. Each player's car is its own game's: it alone moves it, gives and uses its power-ups, and says whom it hit. The
    // computer cars are the leader's, the lowest seat still racing. Every other game runs a car it does not own from the owner's packets:
    //  - another player's car does not think (rumble_puppet.inl): it drives with the controls in the packets, which also correct it;
    //  - a computer car thinks here as well, as in any race, and now and then a packet pulls it to where the leader has it. So it needs few.
    // What the cars hold, use and hit comes from the owner only, so every game has the same.
    // Data: a car near another player goes out 30 times a second, one far from everyone 10 times; a computer car 10 and 3. With more than
    // two players each game sends once, to the lobby, which puts everybody's packets together in one.
    // The start (B2). Seat 0's steady clock is the shared one (only the clock). The others ask it the time and keep the answer that came back
    // fastest: shared = own + offset. After the race's first step each says ready with the crc of its settings; seat 0, all ready, says when
    // (shared) the second step runs and who is in. Step k runs once shared >= start + k/60 s: every game runs every step, GO too, at the
    // same time. One that does not come within 45 s of the rest, or goes before GO, is left out: its car is a computer car.
    // A thread of its own takes the packets as they come: it stamps them, answers the clock's questions and works out the offset. The
    // game's thread gets the rest from a queue once a picture.
    // Gone (B4, D-ON7; anew 2026-12-19): no packet for half a second: the computer drives the player's car here meanwhile. 3 s: the player is away:
    // its car is the leader's, as a computer car, for up to 60 s. When it comes back it takes its car where it is then: it sees in the
    // leader's packets that it is not in, puts all cars as they say (adopt), and its own packets, with one more turn, let it in again.
    // Who was away: of two sides that lost each other, the one that has lost the lobby too (cut), then the one away before, the smaller, the higher seat.
    // One who was away comes last for the lead, as its computer cars went their own way. After 60 s, or having left: out for good.
    // What the leader says about who is in counts for all, so every game has the same computer cars. Everyone gone: this game is alone.
    // PS2_NET_LOG=file: a line a step: clock, then for each car of the grid "slot owner x y z laps finish". PS2_TEST_NET_HOLD=clock/ms: stops there.
    struct Net
    {
        static constexpr uint32_t kGone = 1200, kAway = 3600, kOut = 6000, kBack = 72000; // of the clock: 1 s, 3 s, 5 s, 60 s
        rr_net::Udp udp; bool tried = false, on = false; uint32_t game = 0, key = 0, rng = 12345;
        std::atomic<uint32_t> seq{0}, sent{0}, bad{0}, got{0}; std::array<std::atomic<uint32_t>, rr_net::kWhyCount> why{};
        uint8_t seat = 0; std::array<uint16_t, 16> lastSeq{}; std::array<bool, 16> heard{}; // the thread's; by seat, + 8 for the clock's packets (the lobby sends those on at once, past the cars')
        // the race's players: seats (bits), each one's slot on the grid, the name by slot
        std::atomic<uint8_t> live{0}, away{0}; uint8_t back = 0, turns = 0, all = 0; std::array<uint8_t, 8> slotOf{}, seatOf{}; std::array<std::string, 8> names;
        bool many = false; // more than two players: everything goes through the lobby
        struct Got { uint32_t clock = ~0u; uint8_t body[0xb0]{}, mode = 0; float steer = 0, amount = 0, top[2]{}, power = 1; bool wreck = false; }; // body: as body+60..110
        struct Car // a car of the grid, by slot: what its owner's packets say of it, and (ours) when it was last told
        {
            std::array<Got, 1024> ring{}; uint32_t newestClock = 0, stateClock = 0, finish = 0; bool any = false;
            uint8_t held[2]{0xff, 0xff}, active = 0; struct Skill { uint8_t kind = 0; uint16_t ticks = 0; } skills[4];
            uint8_t laps = 0; uint16_t along = 0, piece = 0; bool wasWreck = false; uint32_t wreckHere = 0; std::deque<rr_net::Event> toPlay; uint32_t drove = 0, told = 0; uint8_t tellState = 0; std::array<uint8_t, 16> was{};
            const Got *at(uint32_t clock) const { const Got &g = ring[clock / 20 % 1024]; return g.clock == clock ? &g : nullptr; }
            const Got *newest(uint32_t now) const // the newest packet of a step not after now
            {
                if (!any) return nullptr;
                for (uint32_t c = std::min(newestClock, now), n = 0; n < 1024 && c >= 20; c -= 20, ++n) if (const Got *g = at(c)) return g;
                return nullptr;
            }
            bool quiet(uint32_t now) const { return !any || now > newestClock + 600; }
            bool gone(uint32_t now) const { return !any || now > newestClock + kGone; }
        };
        std::array<Car, 8> cars;
        std::array<uint32_t, 8> newestOf{}; std::array<bool, 8> finished{}; std::array<uint8_t, 8> eventOf{}; // by seat: its newest packet's clock, finished, its last event
        struct Telling { rr_net::Event e; int left; }; std::deque<Telling> telling; uint8_t eventN = 0; std::deque<rr_net::Event> hitsToTake;
        bool mirroring = false; uint32_t skillsRefused = 0, usesPlayed = 0, hitsTaken = 0;
        bool cut = false; uint32_t cutAt = 0, adoptAt = 0, resets = 0; std::array<uint32_t, 8> awayAt{}, backAt{}, askedAt{}; std::array<uint8_t, 8> turnsOf{}; uint8_t skipEvents = 0; // skipEvents: whose next events are old ones
        struct { bool on = false; rr_net::CarState car; uint32_t clock = 0; uint8_t from = 0, live = 0, back = 0; } adopt; std::atomic<int64_t> lobbyAt{0}; std::atomic<bool> quiet{false};
        std::array<uint32_t, 8> alongAt{}, alongOff{}; // by slot: the state its laps were compared with, how often they were not the owner's
        bool alone = false, broken = false; int64_t readyAt = 0; // alone: nobody else is in this race any more; broken: for a reason that makes it not count
        std::array<uint32_t, 8> jumps{}; // by slot: how often a car was put in place at once (rumble_puppet.inl Late)
        // the start
        int64_t skew = 0, startAt = 0, lastReady = 0, startSentAt = 0; std::atomic<int64_t> offset{0}, bestRtt{INT64_MAX}; std::atomic<uint32_t> pongs{0};
        std::atomic<uint32_t> settings{0}; std::array<uint32_t, 8> theirSettings{}; std::array<int64_t, 8> readyOf{}; std::array<std::atomic<int64_t>, 8> heardAt{}; bool ready = false, toldDiffer = false; std::atomic<bool> started{false};
        struct Came { rr_net::Head head; rr_net::Cars cars; rr_net::Sync sync; int64_t at = 0; };
        std::mutex lock; std::vector<Came> came; std::thread thread; std::atomic<bool> stop{false};
        ~Net()
        {
            if (on && !alone && thread.joinable()) for (int i = 0; i < 3; ++i) sendSync(rr_net::kBye, 0); // the others need not wait 5 s
            stop = true; if (thread.joinable()) thread.join(); rr_touch::online = false;
            if (const std::string w = rr_net::waiting(); w.empty() || (w[0] != '4' && w[0] != '5')) rr_net::setWaiting(""); // no waiting line left over (the other left before GO)
        }
        static int64_t steadyUs() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
        int64_t local() const { return steadyUs() + skew; }
        int64_t shared() const { return local() + offset; }
        uint32_t random() { rng = rng * 1103515245u + 12345u; return rng >> 8; }
        static int lowest(unsigned bits) { for (int i = 0; i < 8; ++i) if (bits >> i & 1) return i; return 8; }
        static int count(unsigned bits) { int n = 0; for (; bits; bits >>= 1) n += int(bits & 1); return n; }
        static const char *env(const char *name) { const char *v = std::getenv(name); return v && *v ? v : nullptr; }
        static std::string myName() { const char *v = env("PS2_NET_NAME"); return std::string(v ? v : "Player").substr(0, 11); }
        unsigned rest() const { return live.load() & ~(1u << seat); } // the other seats still racing
        std::string others() const // for the waiting line: the other's name, or how many
        {
            std::string one; int n = 0; for (int s = 0; s < 8; ++s) if (s != seat && all >> s & 1) { ++n; one = names[slotOf[size_t(s)] & 7]; }
            return n == 1 ? one : std::to_string(n) + " players";
        }
        void start(uint8_t *ram)
        {
            tried = true; const char *port = std::getenv("PS2_NET_PORT"); if (!port) return;
            game = rr_net::crc32(ram + 0x100000, 0xd0000); // the code and what never changes in a race (2026-12-17: 100000-1DBF63 was the ELF's to the byte at 2 s of track 1)
            if (const char *v = env("PS2_NET_SEAT")) seat = uint8_t(std::atoi(v) & 7);
            if (const char *v = env("PS2_NET_SKEW_MS")) skew = int64_t(std::atof(v) * 1000);
            slotOf.fill(0xff); seatOf.fill(0xff);
            for (const char *p = env("PS2_NET_SEATS") ? env("PS2_NET_SEATS") : "0:7,1:6"; p && *p;)
            { int s = 8, t = 8, n = 0; if (std::sscanf(p, "%d:%d%n", &s, &t, &n) < 2 || s < 0 || s > 7 || t < 0 || t > 7) break; slotOf[size_t(s)] = uint8_t(t); seatOf[size_t(t)] = uint8_t(s); all |= uint8_t(1 << s); p += n; if (*p == ',') ++p; }
            for (const char *p = env("PS2_NET_NAMES"); p && *p;)
            { int t = 8, n = 0; char name[16] = ""; if (std::sscanf(p, "%d:%15[^,]%n", &t, name, &n) < 2 || t < 0 || t > 7) break; names[size_t(t)] = name; p += n; if (*p == ',') ++p; }
            live = all; many = count(all) > 2;
            // D1: PS2_NET_LOBBY and PS2_NET_CODE: the games meet at the lobby (server/lobby RRL3); two of them then aim at each other.
            const bool opened = udp.open(uint16_t(std::atoi(port))) || (env("PS2_NET_LOBBY") && udp.open(0)); // first: on Windows names are found only once sockets are started
            if (const char *l = env("PS2_NET_LOBBY"), *c = env("PS2_NET_CODE"); l && c) { lobbyOn = rr_net::Udp::resolve(l, lobby); code = c; if (!lobbyOn) std::fprintf(stderr, "[net] lobby %s not found%c", l, 10); }
            raceNumber = env("PS2_NET_RACE") ? uint32_t(std::strtoul(env("PS2_NET_RACE"), nullptr, 10)) : 0; key = rr_net::keyOf(game, code, raceNumber);
            relay = lobbyOn && (many || env("PS2_NET_RELAY")); /* a LAN room: its host sends on, also for two */ const bool aimed = !lobbyOn && udp.peer(std::getenv("PS2_NET_PEER"));
            on = opened && fixedSteps() && (all >> seat & 1) && count(all) > 1; rng ^= uint32_t(std::atoi(port)) * 2654435761u;
            if (on) { rr_touch::online = true; rr_touch::cheats = 0; thread = std::thread([this] { listen(); }); rr_net::setWaiting(lobbyOn ? "1|" : "2|"); }
            std::fprintf(stderr, "[net] port %s %s, peer %s, seat %u of %02x (slot %u), race %u, game %08x, version %u%s%c", port, opened ? "open" : "NOT OPEN", lobbyOn ? "the lobby" : aimed ? "found" : env("PS2_NET_PEER") ? "NOT FOUND" : "from its first packet", seat, all, slotOf[seat], raceNumber, game, rr_net::kVersion, fixedSteps() ? "" : ", OFF: needs PS2_FIXED_STEP=1", 10);
        }
        // D4: straight to the other, or through the lobby: with more than two players always; with two when nothing came straight for 3 s
        // after meeting, or the other's packets come through it.
        std::atomic<int64_t> pongAt{0}; std::atomic<bool> relay{false}; std::atomic<int64_t> metAt{0}; uint32_t raceNumber = 0;
        std::atomic<uint64_t> wire{0}, wireIn{0}; std::atomic<uint32_t> datagramsIn{0}; // bytes sent and taken, without the network's own 28 a datagram
        bool out(const uint8_t *p, size_t n, uint8_t to = 0xff, bool now = false)
        {
            if (!relay) { wire += n; return udp.send(p, n); }
            uint8_t q[rr_net::kMax + 66]; q[0] = now ? rr_net::kRelayNow : rr_net::kRelay; q[1] = to; std::memcpy(q + 2, p, n); wire += n + 2; return udp.sendTo(lobby, q, n + 2);
        }
        void sendSync(uint32_t type, int64_t a, int64_t b = 0, uint8_t to = 0xff) // both threads
        {
            rr_net::Sync y{type, settings.load(), a, b, {}}; if (type == rr_net::kReady) { const std::string me = myName(); std::memcpy(y.name, me.c_str(), me.size()); }
            uint8_t p[rr_net::kMax]; const size_t n = rr_net::make(p, y, seat, key, uint16_t(++seq)); if (out(p, n, to, true)) ++sent;
        }
        void sendBroken(const uint8_t *good, size_t n)
        {
            uint8_t p[rr_net::kMax + 64]; size_t m = n; std::memcpy(p, good, n);
            const auto again = [&] { const uint32_t c = rr_net::crc32(p + rr_net::kHead, m - rr_net::kHead, rr_net::crc32(p, 5, key)); std::memcpy(p + 5, &c, 4); }; // still a right crc: other checks must catch it
            switch (random() % 7)
            {
            case 0: m = 1 + random() % (rr_net::kMax - 1); for (size_t i = 0; i < m; ++i) p[i] = uint8_t(random()); p[0] = rr_net::kMagic; break;
            case 1: { const size_t b = random() % (n * 8); p[b / 8] ^= uint8_t(1 << (b % 8)); break; }
            case 2: m = random() % n; break;
            case 3: p[1] = uint8_t(rr_net::kVersion + 1); again(); break;
            case 4: m = n - 1; again(); break;               // cut, with a right crc: the records do not fit
            case 5: p[n] = uint8_t(random()); m = n + 1; again(); break;
            default: p[rr_net::kHead + 4] = uint8_t(9 + random() % 7); again(); break; // more cars than there are
            }
            out(p, m); ++bad;
        }
        static uint32_t settingsOf(uint8_t *ram) // what the games must have the same: the track's name, the grid, laps (not the difficulty: the computer cars' only)
        {
            uint8_t s[24 + 64 + 2]{}; for (int i = 0; i < 24 && ram[0x228724 + i]; ++i) s[i] = ram[0x228724 + i]; /* behind the name's 0 are leftovers of other names (2026-12-18: "settings differ" for the same race) */ std::memcpy(s + 24, ram + 0x1f2170, 64); s[88] = 0; s[89] = ram[0x228892];
            for (int i = 0; i < 8; ++i) s[24 + i * 8 + 1] = 0; // who is the player: each game its own
            return rr_net::crc32(s, sizeof s);
        }
        // ---- the thread: packets as they come ----
        void one(const uint8_t *in, size_t n, int64_t at)
        {
            Came c; c.at = at; rr_net::Why w = rr_net::check(in, n, key, c.head, c.cars, c.sync); const uint8_t from = c.head.from & 7;
            if (w == rr_net::kOk && (from == seat || !(all >> from & 1))) w = rr_net::kFromBad;
            const size_t line = from + (c.head.kind == rr_net::kSync ? 8u : 0u); if (w == rr_net::kOk && heard[line] && int16_t(uint16_t(c.head.seq - lastSeq[line])) <= 0) w = rr_net::kOld;
            ++why[w]; if (w != rr_net::kOk) return;
            heard[line] = true; lastSeq[line] = c.head.seq; heardAt[from] = at; if (++got == 1 && !started) rr_net::setWaiting("3|" + others());
            if (!udp.hasPeer() && !lobbyOn) std::fprintf(stderr, "[net] the other is %s (its first packet)%c", udp.answerLast().c_str(), 10);
            if (c.head.kind == rr_net::kSync)
            {
                const rr_net::Sync &y = c.sync;
                if (y.type == rr_net::kPing) { sendSync(rr_net::kPong, y.a, at, from); return; }
                if (y.type == rr_net::kPong)
                {
                    if (y.a <= at) { pongAt = at; rr_net::pingMs = int((at - y.a + 500) / 1000); if (from == 0) { ++pongs; if (const int64_t rtt = at - y.a; rtt < bestRtt) { bestRtt = rtt; offset = y.b - (y.a + at) / 2; } } }
                    return;
                }
            }
            const std::lock_guard<std::mutex> g(lock); if (came.size() < 4096) came.push_back(std::move(c));
        }
        int64_t heardMost() const { int64_t m = 0; for (const auto &h : heardAt) m = std::max(m, h.load()); return m; }
        void listen()
        {
            uint8_t in[2048]; int64_t lastPing = 0, lastAsk = -10000000, lastPunch = 0, lastNew = 0;
            while (!stop)
            {
                // the lobby silent too: the phone may have another network now, where the old socket says nothing any more
                if (const int64_t now = local(); lobbyOn && started && quiet && now - lobbyAt > 3000000 && now - heardMost() > 3000000 && now - lastNew > 4000000)
                { lastNew = now; lastAsk = 0; if (udp.again(uint16_t(std::atoi(std::getenv("PS2_NET_PORT"))))) std::fprintf(stderr, "[net] nothing comes: a new socket%c", 10); toLobby("a new socket"); }
                if (const int64_t now = local(); lobbyOn && now - lastAsk > (started && !quiet ? 5000000 : 1000000)) // at the lobby: each second until the start, then so that it keeps our address
                {
                    lastAsk = now; const std::string here = rr_net::localAddress(); char line[200];
                    const int m = std::snprintf(line, sizeof line, "RRL3 SEAT %s %08x-%u %u %u %s", code.c_str(), game, rr_net::kVersion, raceNumber, seat, here.empty() ? "-" : (here + ":" + std::getenv("PS2_NET_PORT")).c_str());
                    udp.sendTo(lobby, reinterpret_cast<const uint8_t *>(line), size_t(m)); ++asked;
                }
                if (const int64_t now = local(); !relay && met && !started && seat == 0 && now - lastPunch > 100000) { lastPunch = now; sendSync(rr_net::kPing, now); } // the host's side of the hole, too
                if (!relay && met && got == 0 && local() - metAt > 3000000) { relay = true; std::fprintf(stderr, "[net] room %s: nothing came straight in 3 s: through the lobby now (relay)%c", code.c_str(), 10); }
                // the clock's questions to seat 0: quick until enough answers came, then for the ping on the screen (seat 0 asks the next one for that)
                if (const int64_t now = local(); (relay || met || !lobbyOn) && (seat != 0 || started) && now - lastPing > (pongs < 40 && seat != 0 ? (many ? 50000 : 20000) : 1000000))
                { lastPing = now; if (const int to = started ? lowest(rest()) : 0; to < 8) sendSync(rr_net::kPing, now, 0, uint8_t(to)); }
                rr_net::relayed = relay.load();
                if (!udp.wait(5)) continue;
                for (int k = 0; k < 256; ++k)
                {
                    const int r = udp.receive(in, sizeof in); if (r == -1) break; const int64_t at = local(); if (r < 1 || size_t(r) > sizeof in) { ++why[rr_net::kShort]; if (r == -2) break; continue; }
                    const size_t n = size_t(r); wireIn += n; ++datagramsIn; const bool byLobby = lobbyOn && udp.lastFrom(lobby);
                    if (byLobby) lobbyAt = at;
                    if (byLobby && n >= 5 && n < 200 && std::memcmp(in, "RRL3 ", 5) == 0) { heardLobby(std::string(reinterpret_cast<const char *>(in), n)); continue; }
                    if (byLobby && !relay) { relay = true; std::fprintf(stderr, "[net] room %s: the other's packets come through the lobby: so do ours (relay)%c", code.c_str(), 10); }
                    if (!byLobby || in[0] != rr_net::kBundle) { one(in, n, at); continue; }
                    for (size_t i = 1; i + 2 <= n;) { const size_t m = in[i] | size_t(in[i + 1]) << 8; i += 2; if (i + m > n) { ++why[rr_net::kShort]; break; } one(in + i, m, at); i += m; }
                }
            }
        }
        // The lobby's line: "RRL3 HERE <our public address> <seats there, bits> <the other's public> <its local>" (the last two "-" until a
        // race of two has both). Aim at the other's public address, or at its local one when both have the same public address (one Wi-Fi
        // behind one router, which may not send back to itself).
        uint8_t lobby[16]{}; bool lobbyOn = false; std::atomic<bool> met{false}; std::string code, lobbyTold; uint32_t asked = 0; unsigned there = 0;
        void heardLobby(const std::string &line)
        {
            char w1[16] = "", me[64] = "", pub[64] = "-", loc[64] = "-"; unsigned seats = 0; std::sscanf(line.c_str() + 5, "%15s %63s %x %63s %63s", w1, me, &seats, pub, loc);
            if (std::strcmp(w1, "HERE")) { if (lobbyTold != w1) { lobbyTold = w1; std::fprintf(stderr, "[net] the lobby says %s (room %s)%c", w1, code.c_str(), 10); } return; }
            if (seats != there) { there = seats; std::fprintf(stderr, "[net] room %s race %u: seats %02x of %02x there, we are %s%c", code.c_str(), raceNumber, seats, all, me, 10); if (!started && got == 0) rr_net::setWaiting("2|" + others()); }
            if (many || met || pub[0] == '-') return;
            const auto ip = [](const std::string &a) { return a.substr(0, a.rfind(':')); }; const bool same = ip(me) == ip(pub) && loc[0] != '-'; const char *aim = same ? loc : pub;
            metAt = local(); met = udp.peer(aim); std::fprintf(stderr, "[net] room %s: the other is %s (local %s), aiming at %s%s, after %u asks%c", code.c_str(), pub, loc, aim, met ? "" : " (NOT FOUND)", asked, 10);
        }
        // ---- the game's thread from here ----
        static int lead(unsigned in, unsigned back) { return in & ~back ? lowest(in & ~back) : lowest(in); } // the lowest seat, those who were away last
        int leader() const { return lead(live, back); } // whose the computer cars are
        // the seat that owns the car of this slot: its player's while that one races, else the leader
        int owner(uint8_t t) const { const uint8_t s = t < 8 ? seatOf[t] : 0xff; return s < 8 && live >> s & 1 ? s : leader(); }
        static uint8_t slot(const uint8_t *ram, uint32_t racer) { return ram[racer + 0x137]; }
        static bool isRacer(uint32_t r) { return r >= 0x100000 && r < 0x1fff000; }
        static uint32_t racerAt(uint8_t *ram, uint32_t i) { const uint32_t r = i < 8 && i < word(ram, 0x1f2270) ? word(ram, 0x1f2280 + i * 4) & 0x1ffffff : 0; return isRacer(r) ? r : 0; }
        static uint32_t racerOf(uint8_t *ram, uint8_t wanted) { for (uint32_t i = 0; i < 8; ++i) if (const uint32_t r = racerAt(ram, i); r && slot(ram, r) == wanted) return r; return 0; }
        bool racing(uint8_t *ram) const { return on && !alone && !replaying(ram); }
        bool theirs(uint8_t *ram, uint32_t racer) const { return racing(ram) && slot(ram, racer) < 8 && owner(slot(ram, racer)) != seat; } // another game's car
        bool drives(uint8_t *ram, uint32_t racer) const // another player's car, still racing
        { const uint8_t t = slot(ram, racer), s = t < 8 ? seatOf[t] : 0xff; return racing(ram) && s < 8 && s != seat && live >> s & 1; }
        std::string nameOf(uint8_t t) const { return t < 8 && !names[t].empty() ? names[t] : "Player"; }
        void tell(uint32_t clock, bool hit, uint8_t kind, uint8_t a2, int32_t a3, uint8_t from, uint8_t to)
        {
            if (++eventN == 0) eventN = 1;
            telling.push_back({{eventN, uint8_t(hit), kind, a2, from, to, clock, a3}, 8}); if (telling.size() > 60) telling.pop_front();
        }
        void used(uint32_t clock, uint8_t t, uint8_t kind, uint8_t a2, int32_t a3) // 17F500 by a car of ours
        {
            tell(clock, false, kind, a2, a3, t, t);
            std::fprintf(stderr, "[net] clock %u: our car %u used kind %u (a3 %d), event %u%c", clock, t, kind, a3, eventN, 10);
        }
        void drop(int s, uint32_t clock, const char *reason)
        {
            if (s == seat || !((live | away) >> s & 1)) return;
            const int before = leader(); live = uint8_t(live & ~(1 << s)); away = uint8_t(away & ~(1 << s)); const uint8_t t = slotOf[size_t(s)]; const bool done = finished[size_t(s)];
            std::fprintf(stderr, "[net] clock %u: seat %d (%s) is out: %s%s; left %02x, the computer cars are seat %d's%s%c", clock, s, nameOf(t).c_str(), reason, done ? " (finished)" : "", live.load(), leader(), leader() != before ? " now" : "", 10);
            const bool left = std::strcmp(reason, "left") == 0; // it left: its car races on as a computer car, not its result. Lost: its name stays, marked (raceAway)
            if (!done && left) { const std::lock_guard<std::mutex> g(rr_net::raceNamesMutex); rr_net::raceNames[t & 7].clear(); rr_net::raceAway &= ~(1u << (t & 7)); }
            if (!done && !finished[seat]) rr_net::setWaiting("5|" + nameOf(t));
            if (rest() || away) return;
            alone = true; stop = true; rr_net::silentMs = 0; std::fprintf(stderr, "[net] clock %u: nobody else is in this race%c", clock, 10);
        }
        // Someone lost the line: from now all goes through the lobby, which follows a game to its new address (another network, a new
        // socket). Straight, the other kept aiming at the old one and a game back on the internet heard nothing (2026-12-20, Wi-Fi off/on).
        void toLobby(const char *why) { if (lobbyOn && !relay) { relay = true; std::fprintf(stderr, "[net] room %s: %s: through the lobby now (relay)%c", code.c_str(), why, 10); } }
        void goAway(int s, uint32_t clock, const char *reason) // silent: the computer drives its car until it is back
        {
            if (s == seat || !(live >> s & 1)) return; if (finished[size_t(s)]) { drop(s, clock, reason); return; }
            toLobby("a player is away");
            live = uint8_t(live & ~(1 << s)); away = uint8_t(away | 1 << s); back = uint8_t(back | 1 << s); awayAt[size_t(s)] = clock; const uint8_t t = slotOf[size_t(s)] & 7;
            rr_net::raceAway |= 1u << t; if (!cut && !finished[seat]) rr_net::setWaiting("8|" + nameOf(t));
            std::fprintf(stderr, "[net] clock %u: seat %d (%s) is away: %s; here %02x, the computer cars are seat %d's%c", clock, s, nameOf(t).c_str(), reason, live.load(), leader(), 10);
        }
        void comeBack(int s, uint32_t clock, const rr_net::Cars &v)
        {
            live = uint8_t(live | 1 << s); away = uint8_t(away & ~(1 << s)); back = uint8_t(back | 1 << s); turnsOf[size_t(s)] = v.turns; backAt[size_t(s)] = clock; newestOf[size_t(s)] = std::max(newestOf[size_t(s)], std::min(v.clock, clock)); skipEvents |= uint8_t(1 << s);
            const uint8_t t = slotOf[size_t(s)] & 7; rr_net::raceAway &= ~(1u << t); if (!cut && !finished[seat]) rr_net::setWaiting("9|" + nameOf(t));
            std::fprintf(stderr, "[net] clock %u: seat %d (%s) is back after %.1f s; here %02x, the computer cars are seat %d's%c", clock, s, nameOf(t).c_str(), (clock - awayAt[size_t(s)]) / 1200.0, live.load(), leader(), 10);
        }
        void cutOff(uint32_t clock, const char *reason) // we are the one away: race on here until the others are there again
        {
            if (cut) return; cut = true; cutAt = clock; adopt.on = false; toLobby("we are cut off"); std::fprintf(stderr, "[net] clock %u: cut off: %s%c", clock, reason, 10);
            for (int s = 0; s < 8; ++s) if (s != seat && live >> s & 1) goAway(s, clock, "we are cut off");
            back = uint8_t(back | 1 << seat);
        }
        // Cars of a seat that is away for us, which says we are not in its race either: the better side goes on, the other comes to it.
        void otherSide(const rr_net::Cars &v, int from, uint32_t clock)
        {
            if (lead(v.live, v.back) != from || finished[seat]) return;
            const auto rank = [](bool c, unsigned in, unsigned back_, int s) { return (c ? 1000 : 0) + (back_ >> s & 1 ? 500 : 0) - count(in) * 10 + s; }; // one who never was away before one who was
            if (rank(v.cut, v.live, v.back, from) > rank(cut, live, back, leader()))
            {
                if (cut) { cut = false; rr_net::cutLeft = 0; std::fprintf(stderr, "[net] clock %u: seat %d is there, and comes to us%c", clock, from, 10); }
                if (leader() == seat && clock > askedAt[size_t(from)] + 240) { askedAt[size_t(from)] = clock; Car &k = cars[slotOf[size_t(from)] & 7]; k.tellState = 6; } // its car as it is now, whole and at once
                return;
            }
            cutOff(clock, "the others race on without us");
            for (const rr_net::CarState &x : v.cars) if (x.slot == slotOf[seat] && x.state)
            {
                if (x.finish) { lost(clock, "our car has finished without us"); return; }
                if (v.clock > clock + 100 || clock > v.clock + 900) { std::fprintf(stderr, "[net] clock %u: the others are at %u%c", clock, v.clock, 10); return; }
                adopt.on = true; adopt.car = x; adopt.clock = v.clock; adopt.from = uint8_t(from); adopt.live = v.live; adopt.back = v.back;
            }
        }
        static void putAlong(uint8_t *ram, uint32_t racer, const rr_net::CarState &x) // racer+F2, +FC, +100 (177670)
        { const int16_t laps = x.laps; std::memcpy(ram + racer + 0xf2, &laps, 2); const uint32_t along = x.along, piece = x.piece; std::memcpy(ram + racer + 0xfc, &along, 4); std::memcpy(ram + racer + 0x100, &piece, 4); }
        void takeOver(uint8_t *ram, uint32_t clock) // our car where the computer brought it, and in the race again
        {
            adopt.on = false; const uint32_t r = racerOf(ram, slotOf[seat]), b = bodyOf(ram, r), veh = r ? stateAt(ram, r + 0xec) : 0; if (!b || word(ram, r + 0x10c)) return;
            const rr_net::CarState &x = adopt.car; const float late = clock > adopt.clock ? std::min(float(clock - adopt.clock) / 1200, 0.5f) : 0; float far = 0;
            for (uint32_t i = 0; i < 3; ++i)
            {
                const float p = x.pos[i] + x.speed[i] * late, d = p - f32(ram, b + 0xd0 + i * 4); far += d * d; std::memcpy(ram + b + 0xd0 + i * 4, &p, 4); std::memcpy(ram + b + 0x100 + i * 4, &p, 4);
                std::memcpy(ram + b + 0x60 + i * 4, &x.speed[i], 4); std::memcpy(ram + b + 0x90 + i * 4, &x.spin[i], 4); std::memcpy(ram + b + 0xa0 + i * 16, &x.rows[i * 3], 12);
            }
            int16_t had; std::memcpy(&had, ram + r + 0xf2, 2); putAlong(ram, r, x); const uint32_t bits = word(ram, veh + 0x1c) & ~0x100000u; std::memcpy(ram + veh + 0x1c, &bits, 4); const float full = 1; std::memcpy(ram + veh + 0xa30, &full, 4);
            for (uint32_t k = 0; k < 2; ++k) { ram[r + 0x134 + k] = x.held[k]; const uint32_t t = x.held[k] == 0xff ? 0u : 36000u, none = 0; std::memcpy(ram + r + 0x124 + k * 4, &t, 4); std::memcpy(ram + r + 0x12c + k * 4, &none, 4); }
            std::fprintf(stderr, "[net] clock %u: back after %.1f s: our car put %.1f away, lap %d -> %u, piece %u, from seat %u's packet of %u%c", clock, (clock - cutAt) / 1200.0, double(std::sqrt(far)), had, x.laps, x.piece, adopt.from, adopt.clock, 10);
            const uint8_t in = uint8_t((adopt.live & all) | 1 << seat);
            for (int s = 0; s < 8; ++s) if (s != seat && all >> s & 1)
            {
                const uint8_t t = slotOf[size_t(s)] & 7; newestOf[size_t(s)] = clock; backAt[size_t(s)] = clock;
                if (in >> s & 1) { away = uint8_t(away & ~(1 << s)); rr_net::raceAway &= ~(1u << t); skipEvents |= uint8_t(1 << s); }
                else if (live >> s & 1) { away = uint8_t(away | 1 << s); awayAt[size_t(s)] = clock; rr_net::raceAway |= 1u << t; }
            }
            live = in; back = uint8_t(adopt.back | 1 << seat); turns = uint8_t((turns + 1) & 127); adoptAt = clock; cut = false; telling.clear(); resets = 0xff; alongOff.fill(1); alongAt.fill(0);
            for (Car &k : cars) { k.told = 0; k.tellState = 6; k.stateClock = 0; } cars[slotOf[seat] & 7].was.fill(0xee);
            rr_net::cutLeft = 0; rr_net::returnedAt = rr_net::steadyMs(); rr_net::setWaiting("A|");
        }
        void lost(uint32_t clock, const char *reason) // this game is out of the race of the others
        {
            cut = false; rr_net::cutLeft = 0;
            alone = true; broken = true; stop = true; rr_net::raceBroken = true; rr_net::silentMs = 0; rr_net::pingMs = -2;
            // who lost the line: the lobby silent as well (the room's keep-alive, state -4) = this phone's internet: out of the race
            if (finished[seat]) {} // its result is on the screen already
            // not back in 60 s (or the others went on without us): out of the race, to the menus, as an online game does; not a race alone (owner, 2026-12-20)
            else { rr_net::setWaiting("7|"); rr_net::autoQuit = 1; std::fprintf(stderr, "[net] out of the race (%s)%c", rr_net::party().state == -4 && !rr_net::lanRoom ? "this phone lost the internet" : "the line did not come back", 10); }
            std::fprintf(stderr, "[net] clock %u: %s: out of the race of the others%c", clock, reason, 10);
        }
        void take(const Came &c, uint32_t clock)
        {
            const uint8_t from = c.head.from;
            if (c.head.kind == rr_net::kSync)
            {
                const rr_net::Sync &y = c.sync;
                if (y.type == rr_net::kReady) { readyOf[from] = c.at; theirSettings[from] = y.settings; if (std::string &n = names[slotOf[from] & 7]; n.empty()) n = y.name; if (seat == 0 && started) startSentAt = 0; } // started: it missed that, so again
                else if (y.type == rr_net::kStart && from == 0 && seat != 0 && !started)
                {
                    started = true; rr_net::setWaiting(""); startAt = y.a; std::fprintf(stderr, "[net] start at shared %lld (in %.1f ms), seats %02x, clock offset %lld us from %u answers, fastest %lld us there and back%c", (long long)startAt, (startAt - shared()) / 1000.0, unsigned(y.b), (long long)offset.load(), pongs.load(), (long long)bestRtt.load(), 10);
                    if (!(y.b >> seat & 1)) { lost(clock, "started without us"); return; }
                    for (int s = 0; s < 8; ++s) if (!(y.b >> s & 1)) drop(s, clock, "not at the start");
                }
                else if (y.type == rr_net::kBye) { drop(from, clock, "left"); if (!alone && cut && !away) lost(clock, "the others have left"); }
                return;
            }
            const rr_net::Cars &v = c.cars;
            if (!started || !((live | away) >> from & 1) || !(v.live >> from & 1)) return; // out for good: what still comes of it is not taken (D-ON7)
            if (away >> from & 1)
            {
                if (!(v.live >> seat & 1)) { otherSide(v, from, clock); return; }
                // it counts us in: it has taken its car over (one more turn), or its packets only came late
                if (cut || v.cut || (v.turns == turnsOf[from] && clock > awayAt[from] + 4800)) return;
                comeBack(from, clock, v);
            }
            else if (!(v.live >> seat & 1) && clock > adoptAt + 2400 && clock > backAt[from] + 2400)
            {
                if (from == lead(rest(), back) || count(v.live) == 1) { goAway(from, clock, "it races without us"); if (alone) return; otherSide(v, from, clock); return; }
            }
            newestOf[from] = std::max(newestOf[from], v.clock); turnsOf[from] = v.turns;
            if (from == leader() && v.live >> seat & 1) for (int s = 0; s < 8; ++s) // the leader says who is in
            {
                if (s == seat || clock < backAt[size_t(s)] + 2400) continue;
                if (live >> s & 1 && !(v.live >> s & 1)) goAway(s, clock, "the leader says so");
            }
            for (const rr_net::CarState &x : v.cars)
            {
                if (owner(x.slot) != from) continue;
                Car &k = cars[x.slot]; Got &g = k.ring[v.clock / 20 % 1024]; g = {}; g.clock = v.clock; g.mode = x.mode; g.steer = x.steer; g.amount = x.amount; g.power = x.power; g.wreck = x.wreck; g.top[0] = x.top[0]; g.top[1] = x.top[1];
                for (int i = 0; i < 3; ++i) { std::memcpy(g.body + i * 4, &x.speed[i], 4); std::memcpy(g.body + 0x30 + i * 4, &x.spin[i], 4); std::memcpy(g.body + 0x70 + i * 4, &x.pos[i], 4); std::memcpy(g.body + 0x40 + i * 16, &x.rows[i * 3], 12); }
                if (!k.any || v.clock > k.newestClock) k.newestClock = v.clock; k.any = true;
                if (!x.state || v.clock < k.stateClock) continue;
                k.stateClock = v.clock; if (k.held[0] != x.held[0] || k.held[1] != x.held[1]) std::fprintf(stderr, "[net] its clock %u: car %u holds %d %d%c", v.clock, x.slot, int8_t(x.held[0]), int8_t(x.held[1]), 10);
                k.held[0] = x.held[0]; k.held[1] = x.held[1]; k.active = x.active; for (int i = 0; i < 4; ++i) { k.skills[i].kind = x.skills[i].kind; k.skills[i].ticks = x.skills[i].ticks; }
                if (x.finish) { k.finish = x.finish; if (const uint8_t s = seatOf[x.slot]; s < 8) finished[s] = true; }
                k.laps = x.laps; k.along = x.along; k.piece = x.piece;
            }
            std::vector<rr_net::Event> e = v.events; std::sort(e.begin(), e.end(), [](const rr_net::Event &x, const rr_net::Event &y) { return int8_t(x.n - y.n) < 0; });
            if (skipEvents >> from & 1) { skipEvents &= uint8_t(~(1u << from)); if (!e.empty()) eventOf[from] = e.back().n; }
            for (const rr_net::Event &x : e)
            {
                if (int8_t(x.n - eventOf[from]) <= 0) continue;
                eventOf[from] = x.n; if (owner(x.from) != from) continue;
                if (x.hit) hitsToTake.push_back(x); else cars[x.from].toPlay.push_back(x);
            }
        }
        // This game stood still for more than 3 s (a call, another app): the race's clock goes on at once, not step by step. The others have
        // let the computer drive our car since; we are the one away.
        void jumpClock(uint8_t *ram, uint32_t &clock)
        {
            if (!started || alone || clock < 3600) return; const int64_t since = shared() - startAt; if (since < 0) return;
            const uint32_t target = 20 + 20 * uint32_t(since * 60 / 1000000 + 1); if (target < clock + kAway) return;
            const uint32_t skip = (target - clock) / 20 * 20 - 20; std::fprintf(stderr, "[net] clock %u: stood still %.1f s, on to %u%c", clock, (target - clock) / 1200.0, clock + skip, 10);
            clock += skip; put(ram, 0x1f22b8, clock); for (uint32_t &c : newestOf) c = clock;
            if (skip > kBack) { lost(clock, "away for too long"); return; } cutOff(clock, "this game stood still"); cutAt = clock - skip;
        }
        // Every race picture, before its steps are counted (fixStep): talk, and how many steps this picture runs (-1: as without the net).
        int frame(uint8_t *ram)
        {
            if (!tried) start(ram); if (!racing(ram)) return -1;
            uint32_t clock = word(ram, 0x1f22b8); const int64_t now = local(); jumpClock(ram, clock);
            { std::vector<Came> batch; { const std::lock_guard<std::mutex> g(lock); batch.swap(came); } for (const Came &c : batch) { take(c, clock); if (alone) return -1; } }
            if (adopt.on) takeOver(ram, clock);
            if (clock < 20) return -1; // the race's first step, as ever (nothing can be drawn before it)
            if (!ready)
            {
                ready = true; readyAt = now; settings = settingsOf(ram); std::fprintf(stderr, "[net] ready at clock %u, settings %08x%c", clock, settings.load(), 10);
                std::string t; char h[4]; // what the settings are made of, to find a difference: 228724 (24), the grid (64), laps
                for (int i = 0; i < 24; ++i) { std::snprintf(h, sizeof h, "%02x", ram[0x228724 + i]); t += h; } t += " |";
                for (int i = 0; i < 64; ++i) { std::snprintf(h, sizeof h, "%s%02x", i % 8 ? "" : " ", ram[0x1f2170 + i]); t += h; }
                std::fprintf(stderr, "[net] settings of: %s | laps %u%c", t.c_str(), ram[0x228892], 10);
                if (const uint32_t me = word(ram, 0x1f22a0) & 0x1ffffff; isRacer(me) && slot(ram, me) != slotOf[seat]) std::fprintf(stderr, "[net] our car is in slot %u, NOT %u%c", slot(ram, me), slotOf[seat], 10);
            }
            if (!started) { waitForAll(clock, now); if (alone) return -1; }
            if (!started) return 0;
            if (seat == 0 && (startSentAt == 0 || (now - startSentAt > 100000 && shared() < startAt + 2000000))) { startSentAt = now; sendSync(rr_net::kStart, startAt, live); }
            const int64_t since = shared() - startAt; if (since < 0) return 0;
            const uint32_t target = 20 + 20 * uint32_t(since * 60 / 1000000 + 1); // step k (clock 20 + 20k) once shared >= start + (k-1)/60 s
            return int(std::min<uint32_t>(target > clock ? (target - clock) / 20 : 0, 6));
        }
        void waitForAll(uint32_t clock, int64_t now)
        {
            if (now - lastReady > 100000 && seat != 0 && pongs >= 20) { lastReady = now; sendSync(rr_net::kReady, 0, 0, 0); }
            // (PS2_NET_WAIT: seconds to wait for anyone at all; the others may still be loading)
            static const int64_t wait = int64_t(std::max(1.0, env("PS2_NET_WAIT") ? std::atof(env("PS2_NET_WAIT")) : 300.0) * 1000000);
            static const int64_t patience = int64_t((env("PS2_NET_STRAGGLE") ? std::atof(env("PS2_NET_STRAGGLE")) : 45.0) * 1000000);
            const auto silentFor = [&](int s) { const int64_t h = heardAt[size_t(s)].load(); return h ? now - h : 0; };
            const auto differs = [&](int s) { return readyOf[size_t(s)] && theirSettings[size_t(s)] != settings; };
            if (seat == 0)
            {
                unsigned in = 1; bool differ = false;
                for (int s = 1; s < 8; ++s) if (live >> s & 1 && readyOf[size_t(s)] && now - readyOf[size_t(s)] < 1000000) { if (differs(s)) differ = true; else in |= 1u << s; } // a ready of the last second: not one left by a game that gave up
                if (differ && !toldDiffer) { toldDiffer = true; std::fprintf(stderr, "[net] settings differ (ours %08x):", settings.load()); for (int s = 1; s < 8; ++s) if (all >> s & 1) std::fprintf(stderr, " seat %d %08x", s, theirSettings[size_t(s)]); std::fputc(10, stderr); }
                for (int s = 1; s < 8; ++s) if (!(in >> s & 1) && silentFor(s) > 8000000) drop(s, clock, "went before GO");
                if (alone) return;
                if (in != 1 && (in == live || now - readyAt > patience))
                {
                    for (int s = 1; s < 8; ++s) if (!(in >> s & 1)) drop(s, clock, differs(s) ? "other settings" : "did not come");
                    started = true; rr_net::setWaiting(""); startAt = shared() + 1500000; std::fprintf(stderr, "[net] start at shared %lld (in 1500 ms), seats %02x%c", (long long)startAt, live.load(), 10); return;
                }
                if (differ && in == 1 && now - readyAt > 10000000) { alone = true; stop = true; rr_net::setWaiting("4|"); std::fprintf(stderr, "[net] other settings for 10 s: this race goes on alone%c", 10); return; }
            }
            // Before GO the host gone (met, then 8 s silent): this race goes on without the net, and says why for a moment (android_front.inl onlineWaitDraw)
            else if (silentFor(0) > 8000000) { alone = true; stop = true; rr_net::setWaiting("5|" + nameOf(slotOf[0])); std::fprintf(stderr, "[net] the host went before GO: this race goes on alone%c", 10); return; }
            if (now - readyAt > wait) { alone = true; stop = true; rr_net::setWaiting(""); std::fprintf(stderr, "[net] no other game in %lld s: this race goes on alone%c", (long long)(wait / 1000000), 10); }
        }
        static float f32(const uint8_t *ram, uint32_t a) { float v; std::memcpy(&v, ram + a, 4); return v; }
        static uint32_t bodyOf(uint8_t *ram, uint32_t racer) { const uint32_t v = racer ? stateAt(ram, racer + 0xec) : 0; return v ? stateAt(ram, v + 0xc) : 0; }
        static rr_net::CarState carOf(uint8_t *ram, uint32_t racer, uint32_t body, bool state)
        {
            rr_net::CarState c; const uint32_t veh = stateAt(ram, racer + 0xec); const uint8_t bits = ram[veh + 0x34]; c.slot = slot(ram, racer); c.mode = bits & 2 ? 2 : bits & 4 ? 1 : 0;
            c.steer = f32(ram, veh + 0x38); c.amount = f32(ram, veh + (c.mode ? 0x3c : 0x40)); c.top[0] = f32(ram, veh + 0x9e4); c.top[1] = f32(ram, veh + 0x9e8); c.wreck = word(ram, veh + 0x1c) & 0x100000; c.power = f32(ram, veh + 0xa30); if (!(c.power >= 0 && c.power <= 1)) c.power = 1;
            for (uint32_t i = 0; i < 3; ++i) { c.pos[i] = f32(ram, body + 0xd0 + i * 4); c.speed[i] = f32(ram, body + 0x60 + i * 4); c.spin[i] = f32(ram, body + 0x90 + i * 4); for (uint32_t j = 0; j < 3; ++j) c.rows[i * 3 + j] = f32(ram, body + 0xa0 + i * 16 + j * 4); }
            c.state = state; c.held[0] = ram[racer + 0x134]; c.held[1] = ram[racer + 0x135]; for (uint8_t &h : c.held) if (h >= 12) h = 0xff;
            for (uint32_t i = 0; i < std::min<uint32_t>(ram[racer + 0x136], 4); ++i)
                if (const uint8_t kind = ram[racer + 0x138 + i * 8]; kind < 12) if (const int32_t left = int32_t(word(ram, racer + 0x13c + i * 8)); left > 0) { c.skills[c.active].kind = kind; c.skills[c.active++].ticks = uint16_t(std::min(left, 65535)); }
            c.finish = word(ram, racer + 0x10c); if (c.finish >= 1u << 30) c.finish = 0;
            int16_t laps; std::memcpy(&laps, ram + racer + 0xf2, 2); int32_t along, piece; std::memcpy(&along, ram + racer + 0xfc, 4); std::memcpy(&piece, ram + racer + 0x100, 4);
            c.laps = uint8_t(std::clamp<int>(laps, 0, 100)); c.along = uint16_t(std::clamp(along, 0, 65535)); c.piece = uint16_t(std::clamp(piece, 0, 65535));
            return c;
        }
        void sendCars(uint8_t *ram, uint32_t clock) // our cars that are due at this step
        {
            const uint32_t stepNo = clock / 20; if (stepNo % 2) return;
            struct At { uint32_t racer, body; uint8_t slot; float p[3]; }; std::array<At, 8> here; size_t n = 0;
            for (uint32_t i = 0; i < 8; ++i) if (const uint32_t r = racerAt(ram, i), b = bodyOf(ram, r); b && slot(ram, r) < 8) { here[n] = {r, b, slot(ram, r), {}}; std::memcpy(here[n++].p, ram + b + 0xd0, 12); }
            // PS2_NET_RATE=near,far,computer near,computer far (steps between packets), PS2_NET_NEAR=distance (a test). 20: two seconds at full speed
            static const std::array<uint32_t, 4> rate = [] { std::array<uint32_t, 4> v{2, 6, 6, 18}; if (const char *s = env("PS2_NET_RATE")) std::sscanf(s, "%u,%u,%u,%u", &v[0], &v[1], &v[2], &v[3]); for (uint32_t &x : v) x = std::clamp(x, 2u, 40u) & ~1u; return v; }();
            static const float nearBy = env("PS2_NET_NEAR") ? float(std::atof(env("PS2_NET_NEAR"))) : 20.f;
            rr_net::Cars v; v.clock = clock; v.live = live; v.back = back; v.turns = turns; v.cut = cut;
            for (size_t i = 0; i < n; ++i)
            {
                const At &a = here[i]; if (owner(a.slot) != seat) continue;
                const bool player = seatOf[a.slot] == seat; bool near_ = false;
                for (size_t j = 0; j < n && !near_; ++j) if (const uint8_t s = seatOf[here[j].slot]; s < 8 && s != seat && live >> s & 1) { float d = 0; for (int k = 0; k < 3; ++k) d += (a.p[k] - here[j].p[k]) * (a.p[k] - here[j].p[k]); near_ = d < nearBy * nearBy; }
                Car &k = cars[a.slot]; const uint32_t every = rate[(player ? 0u : 2u) + (near_ ? 0u : 1u)], since = stepNo - k.told;
                // its power-ups and finish: in the next 6 records once they change (the first at once), else every second
                std::array<uint8_t, 16> now{}; now[0] = ram[a.racer + 0x134]; now[1] = ram[a.racer + 0x135]; now[2] = ram[a.racer + 0x136]; for (uint32_t s = 0; s < 4 && s < now[2]; ++s) now[3 + s] = ram[a.racer + 0x138 + s * 8]; std::memcpy(&now[8], ram + a.racer + 0x10c, 4);
                if (now != k.was) { k.was = now; k.tellState = 6; }
                if (k.told && since < every && k.tellState != 6) continue;
                const bool state = k.tellState > 0 || clock - k.stateClock >= 1200; k.told = stepNo; if (state) k.stateClock = clock; if (k.tellState) --k.tellState;
                v.cars.push_back(carOf(ram, a.racer, a.body, state));
            }
            for (Telling &t : telling) if (v.events.size() < 15) { v.events.push_back(t.e); --t.left; }
            while (!telling.empty() && telling.front().left <= 0) telling.pop_front();
            if (v.cars.empty() && v.events.empty()) return;
            uint8_t p[rr_net::kMax]; const size_t len = rr_net::make(p, v, seat, key, uint16_t(++seq)); if (!len) return; if (out(p, len)) ++sent;
            static const uint32_t fuzz = env("PS2_NET_FUZZ") ? uint32_t(std::atoi(env("PS2_NET_FUZZ"))) : 0u; for (uint32_t i = 0; i < fuzz; ++i) sendBroken(p, len);
        }
        void step(uint8_t *ram, uint32_t clock) // every race step
        {
            if (!racing(ram)) return;
            if (started)
            {
                // Silence: 3 s of one seat's: it is away; of all of them at once: we are, if the lobby is silent too
                uint32_t least = ~0u, silent = 0; bool done = true; const unsigned others_ = rest();
                for (int s = 0; s < 8; ++s) if (others_ >> s & 1)
                { const uint32_t q = clock > newestOf[size_t(s)] ? clock - newestOf[size_t(s)] : 0; least = std::min(least, q); if (q > (finished[size_t(s)] ? kOut : kAway)) silent |= 1u << s; done = done && finished[size_t(s)]; }
                if (clock < 3600 + kOut / 2) silent = 0; // before GO the cars stand
                rr_net::silentMs = clock >= 3600 && least > 600 && least != ~0u && !done ? int(least * 1000 / 1200) : 0;
                const int64_t now = local(); quiet = others_ ? least > 1200 : away != 0;
                if (silent && silent == others_ && !done && lobbyOn && now - lobbyAt > 2500000) cutOff(clock, "the others and the lobby are silent");
                else for (int s = 0; s < 8; ++s) if (silent >> s & 1) goAway(s, clock, "silent 3 s");
                if (cut && clock > cutAt + kBack) { lost(clock, "away for 60 s"); return; }
                for (int s = 0; s < 8; ++s) if (away >> s & 1 && clock > awayAt[size_t(s)] + kBack) drop(s, clock, "away for 60 s");
                if (alone) return;
                rr_net::cutLeft = cut ? std::max(1, int((cutAt + kBack - clock) / 1200)) : 0; rr_net::raceBroken = cut || broken;
                if (cut) rr_net::pingMs = -2; else if (!rest()) rr_net::pingMs = -3; else if (now - pongAt > 4000000 && clock > 3600) rr_net::pingMs = -2;
                if (const uint32_t me = racerOf(ram, slotOf[seat]); me && word(ram, me + 0x10c)) finished[seat] = true;
            }
            if (static const std::array<uint32_t, 2> hold = [] { std::array<uint32_t, 2> v{0, 0}; if (const char *s = std::getenv("PS2_TEST_NET_HOLD")) { char *e; v[0] = uint32_t(std::strtoul(s, &e, 10)); if (*e) v[1] = uint32_t(std::strtoul(e + 1, nullptr, 10)); } return v; }(); hold[1] && clock == hold[0])
            { std::fprintf(stderr, "[net] clock %u: held %u ms (a test)%c", clock, hold[1], 10); std::this_thread::sleep_for(std::chrono::milliseconds(hold[1])); }
            if (started && clock % 1200 == 0) std::fprintf(stderr, "[net] step clock %u at steady %lld us, %.2f ms after its shared time%c", clock, (long long)steadyUs(), (shared() - startAt - int64_t(clock - 40) * 1000000 / 1200) / 1000.0, 10);
            // a car finished at its owner's time, not at the one it crossed the line here
            for (uint32_t i = 0; i < 8; ++i) if (const uint32_t r = racerAt(ram, i); r && theirs(ram, r)) if (const uint32_t at = cars[slot(ram, r)].finish, mine = word(ram, r + 0x10c); at && mine && mine != at)
            { std::fprintf(stderr, "[net] clock %u: car %u finished at %u here, at %u in its own game%c", clock, slot(ram, r), mine, at, 10); put(ram, r + 0x10c, at); }
            if (started) sendCars(ram, clock);
            if (static std::FILE *log = [] { const char *v = std::getenv("PS2_NET_LOG"); return v ? std::fopen(v, "w") : nullptr; }(); log)
            {
                std::fprintf(log, "%u", clock);
                for (uint8_t t = 0; t < 8; ++t) if (const uint32_t r = racerOf(ram, t), b = bodyOf(ram, r); b) { int16_t laps; std::memcpy(&laps, ram + r + 0xf2, 2); std::fprintf(log, " %u %d %.3f %.3f %.3f %d %u", t, owner(t), double(f32(ram, b + 0xd0)), double(f32(ram, b + 0xd4)), double(f32(ram, b + 0xd8)), laps, word(ram, r + 0x10c)); }
                std::fputc(10, log); if (clock % 1200 == 0) std::fflush(log);
            }
            // PS2_TEST_VEHDUMP=file (a test): each half second, of each car: clock, slot, then its racer (190 bytes) and its vehicle (B40)
            if (static std::FILE *dump = [] { const char *v = std::getenv("PS2_TEST_VEHDUMP"); return v ? std::fopen(v, "wb") : nullptr; }(); dump && clock % 600 == 0)
            { for (uint8_t t = 0; t < 8; ++t) if (const uint32_t r = racerOf(ram, t), v = r ? stateAt(ram, r + 0xec) : 0; v) { const uint32_t h[2] = {clock, t}; std::fwrite(h, 4, 2, dump); std::fwrite(ram + r, 1, 0x190, dump); std::fwrite(ram + v, 1, 0xb40, dump); } std::fflush(dump); }
            if (clock % 12000 == 0)
            {
                const auto rate = [&](uint64_t b) { return double(b) / 1024 / (clock / 1200.0); };
                std::fprintf(stderr, "[net] clock %u: sent %u packets (+%u broken), %.2f KB/s; took %u in %u datagrams, %.2f KB/s (with the network's headers %.2f and %.2f); uses played %u, hits taken %u, put at once", clock, sent.load(), bad.load(), rate(wire.load()), got.load(), datagramsIn.load(), rate(wireIn.load()), rate(wire.load() + sent.load() * 28ull), rate(wireIn.load() + datagramsIn.load() * 28ull), usesPlayed, hitsTaken);
                for (uint32_t j : jumps) std::fprintf(stderr, " %u", j);
                std::fprintf(stderr, " times; thrown away:");
                for (uint32_t i = 1; i < rr_net::kWhyCount; ++i) if (why[i]) std::fprintf(stderr, " %s %u", rr_net::whyName(rr_net::Why(i)), why[i].load());
                std::fputc(10, stderr);
            }
        }
    } net;
