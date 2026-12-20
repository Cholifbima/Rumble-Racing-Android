    // local: the puppet (docs/ONLINE_PLAN.md A4). A computer car whose driving comes from elsewhere (later: the other player's phone).
    // 17AE50 (a0 = ticks) moves every racer of the AI list (1F2868, on through racer+15C): its power-ups (17F790), its thinking
    // (178140 and 178C90, a0 = racer), and then it hands what the thinking left in the AI block (racer+158: +2C steering, +34 amount,
    // +38 mode) to the vehicle (+34 mode bits, +38 steering, +3C or +40 amount; rumble_dev.cpp, the autopilot, does the same).
    // 17AE50 itself is resumed by the scheduler, so it is not hooked: the thinking is. What a puppet needs, each tested on track 1:
    // - 17AE50 runs 178140 for every car of the list, and only then 178C90 for every car: between them the others see the AI block as
    //   178140 left it. So the line has the block after 178140 too (without it track 1 parts at 8.18 s).
    // - The thinking takes numbers from the dice: the race's (127E70, 1F01F0) at its first step and now and then later, and the AI's
    //   own (127ED0, mindDice). Skipped, those would go to the next car (track 5 parted at 3.08 s). The line has how many each of the
    //   two took, and the puppet takes as many, where it would have.
    // - 178C90 also writes vehicle+9DC (a float), the one word outside the AI block (PS2_TEST_PUPPET_TELL, track 1, 30 s: every word of
    //   racer, vehicle, collider and body the two change). Without it track 1 parted at 8.62 s.
    // - Not needed: the scheduler's cycles the thinking took (left out: track 1 30 s, tracks 5 and 9 60 s, the same to the last bit).
    // PS2_TEST_PUPPET_RECORD=file (PC): after every 178C90 a line per computer car (Puppet::Line, the whole AI block twice).
    // PS2_TEST_PUPPET=car (0-7, its seat: as in the racer list 1F2280 at the first step) with PS2_TEST_PUPPET_PLAY=file: that car does not think (178140 and 178C90
    // are skipped for it); what the line has is put instead, at the same clock (a clock missing there: told once, and it thinks).
    struct Puppet
    {
        static const std::vector<std::array<uint32_t, 2>> &part() // PS2_TEST_PUPPET_PART=from-to[+from-to..] (hex): which bytes of the AI block are put (a test)
        {
            static const std::vector<std::array<uint32_t, 2>> v = [] { std::vector<std::array<uint32_t, 2>> r; const char *s = std::getenv("PS2_TEST_PUPPET_PART"); if (!s) return std::vector<std::array<uint32_t, 2>>{{0, 0xb0}};
                for (char *e; *s; s = *e ? e + 1 : e) { const uint32_t lo = uint32_t(std::strtoul(s, &e, 16)); const uint32_t hi = *e == '-' ? uint32_t(std::strtoul(e + 1, &e, 16)) : lo + 4; r.push_back({lo, std::min(hi, 0xb0u)}); if (e == s) break; } return r; }();
            return v;
        }
        // controls: the AI block after 178C90; draws: numbers taken in 178140, in 178C90 (each the race's, the AI's); first: the AI block
        // after 178140; vehicle9dc: what 178C90 left in vehicle+9DC; body: body+60..110 as 178C90 saw it (A5: where the car truly is).
        struct Line { uint32_t clock, car; uint8_t controls[0xb0]; uint16_t draws[2][2]; uint8_t first[0xb0]; uint32_t vehicle9dc; uint8_t body[0xb0]; };
        std::array<std::array<uint8_t, 0xb0>, 8> pendingFirst{}; std::array<std::array<uint16_t, 2>, 8> pending{}; // each car's after its 178140, until its 178C90
        static int car() { static const int v = [] { const char *s = std::getenv("PS2_TEST_PUPPET"); return s ? std::atoi(s) : -1; }(); return v; }
        static std::FILE *record() { static std::FILE *f = [] { const char *v = std::getenv("PS2_TEST_PUPPET_RECORD"); return v ? std::fopen(v, "wb") : nullptr; }(); return f; }
        static const std::map<uint64_t, Line> &play()
        {
            static const std::map<uint64_t, Line> lines = [] {
                std::map<uint64_t, Line> m; const char *v = std::getenv("PS2_TEST_PUPPET_PLAY"); std::FILE *f = v ? std::fopen(v, "rb") : nullptr; if (!f) return m;
                for (Line l; std::fread(&l, sizeof l, 1, f) == 1;) m[uint64_t(l.clock) << 8 | l.car] = l;
                std::fclose(f); std::fprintf(stderr, "[puppet] %zu lines of controls read%c", m.size(), 10); return m; }();
            return lines;
        }
        static int racerIndex(uint8_t *ram, uint32_t racer) { for (uint32_t i = 0; i < 8 && i < word(ram, 0x1f2270); ++i) if ((word(ram, 0x1f2280 + i * 4) & 0x1ffffff) == racer) return int(i); return -1; }
        // The racer list (1F2280) changes its order in the race (a car parted from the true one: index 5 became the player, at 9 s on track 1),
        // so a car is its place in the list at the race's first step (the grid's order): its seat.
        std::array<uint32_t, 8> seats{};
        int seat(uint8_t *ram, uint32_t racer, uint32_t clock)
        {
            if (clock <= 20 || !seats[0]) for (uint32_t i = 0; i < 8; ++i) seats[i] = i < word(ram, 0x1f2270) ? word(ram, 0x1f2280 + i * 4) & 0x1ffffff : 0;
            for (uint32_t i = 0; i < 8; ++i) if (seats[i] == racer)
            {
                if (static bool told = false; !told && racerIndex(ram, racer) != int(i)) { told = true; std::fprintf(stderr, "[puppet] clock %u: the racer of seat %u is now %d in the list%c", clock, i, racerIndex(ram, racer), 10); }
                return int(i);
            }
            return -1;
        }
        uint32_t played = 0, missing = 0;
        static const Line *at(uint32_t clock) { const auto it = play().find(uint64_t(clock) << 8 | uint32_t(car())); return it == play().end() ? nullptr : &it->second; }
    } puppet;
    // A5 (docs/ONLINE_PLAN.md): the puppet as over the network. PS2_TEST_PUPPET_LATE=steps: a step's packet (its line and its body) comes that
    // many steps late; PS2_TEST_PUPPET_LOSS=percent of packets never come (the same ones every run); a packet repeats the controls of the 3
    // steps before it. The puppet drives with the newest controls it has, and the newest body it has corrects it: PS2_TEST_PUPPET_FIX=part of
    // the position error a step, PS2_TEST_PUPPET_FIXV the same of the speed, PS2_TEST_PUPPET_SNAP=distance from which all of it is put at once.
    // The error is the one of then less what was put since. The dice: as many as the true car took at this step (a test: the other cars stay).
    // Found (2026-12-17, 60 s on tracks 1, 5, 9, 12): FIX, FIXV and FIXR 0.2 each kept it closest (100 ms late, 5% lost: 0.03 on the
    // average, a step goes 0.165), but the owner saw it sink and its wheels bounce (it bobbed 3-9 times the true car). Used now: FLAT,
    // TURN=2, PULL=4, FIXV 0.2, FIXR 0.2: bobs as the true car does, 0.08-0.15 on the average at 100 ms. FIXW (spin) did nothing: left out.
    // PS2_TEST_PUPPET_ERR=file: a line a step: clock, how far from the true car, of that up (world y), how far its step was from the true step, degrees turned from it.
    struct Late
    {
        static float env(const char *n, float d) { const char *v = std::getenv(n); return v ? float(std::atof(v)) : d; }
        static uint32_t steps() { static const uint32_t v = uint32_t(env("PS2_TEST_PUPPET_LATE", 0)); return v; }
        static bool on() { static const bool v = std::getenv("PS2_TEST_PUPPET_LATE") != nullptr; return v; }
        static bool lost(uint32_t clock)
        {
            static const uint32_t loss = uint32_t(env("PS2_TEST_PUPPET_LOSS", 0) * 100); uint64_t x = (clock + 1) * 0x9e3779b97f4a7c15ull;
            x ^= x >> 31; x *= 0xbf58476d1ce4e5b9ull; x ^= x >> 29; return x % 10000 < loss;
        }
        static uint32_t every() { static const uint32_t v = std::max<uint32_t>(1, uint32_t(env("PS2_TEST_PUPPET_EVERY", 1))); return v; } // a packet every n steps (online: 2 near)
        static bool came(uint32_t j, uint32_t now) { return j + steps() * 20 <= now && j / 20 % every() == 0 && !lost(j) && Puppet::at(j); }
        static const Puppet::Line *controls(uint32_t now) // the newest step whose controls came by now
        {
            if (now < steps() * 20) return nullptr;
            for (uint32_t s = now - steps() * 20, n = 0; n < 600 && s >= 20; s -= 20, ++n) for (uint32_t j = s; j <= s + 60; j += 20) if (came(j, now)) return Puppet::at(s);
            return nullptr;
        }
        using M3 = std::array<float, 9>; // rows A0, B0, C0 of a body (a car turned by Q, as a matrix on column vectors: M Q^T)
        static M3 mul(const M3 &a, const M3 &b, bool bt) { M3 r{}; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) for (int k = 0; k < 3; ++k) r[i * 3 + j] += a[i * 3 + k] * (bt ? b[j * 3 + k] : b[k * 3 + j]); return r; }
        static M3 tr(const M3 &a) { M3 r; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) r[i * 3 + j] = a[j * 3 + i]; return r; }
        static M3 part(const M3 &q, float a) // the same turn, a of its angle
        {
            const float c = std::clamp((q[0] + q[4] + q[8] - 1) * 0.5f, -1.f, 1.f), angle = std::acos(c), sn = std::sin(angle); float x, y, z;
            if (angle < 1e-6f) return {1, 0, 0, 0, 1, 0, 0, 0, 1};
            if (sn > 1e-3f) { x = (q[7] - q[5]) / (2 * sn); y = (q[2] - q[6]) / (2 * sn); z = (q[3] - q[1]) / (2 * sn); }
            else { x = std::sqrt(std::max(0.f, (q[0] + 1) * 0.5f)); y = std::copysign(std::sqrt(std::max(0.f, (q[4] + 1) * 0.5f)), q[1] + q[3]); z = std::copysign(std::sqrt(std::max(0.f, (q[8] + 1) * 0.5f)), q[2] + q[6]); }
            const float n = std::sqrt(x * x + y * y + z * z); x /= n; y /= n; z /= n; const float t = a * angle, C = std::cos(t), S = std::sin(t), V = 1 - C;
            return {C + x * x * V, x * y * V - z * S, x * z * V + y * S, y * x * V + z * S, C + y * y * V, y * z * V - x * S, z * x * V - y * S, z * y * V + x * S, C + z * z * V};
        }
        static M3 rows(const uint8_t *p, uint32_t o) { M3 m; for (int i = 0; i < 9; ++i) m[i] = f(p, o + (i / 3) * 16 + (i % 3) * 4); return m; }
        struct Was { uint32_t clock = ~0u; float pos[3], speed[3], putPos[3], putSpeed[3], spin[3], putSpin[3]; M3 rot, putRot; float putYaw, pull[3], far; };
        std::array<Was, 1024> was{}; float last[3]{}, lastTrue[3]{}; bool any = false; uint32_t early = 0, jumps = 0; int slot = -1; // slot: online
        // Online, what used to be one leap each (2026-12-19, 4 games, 50 ms away): (1) a wreck is set back on the track by every game at its
        // own moment; ours came first, was pulled back to the wreck, then leapt again when its owner's came 0.2-0.6 s later. So after a leap
        // of its own (ownLeap) the car is left alone up to a second (waitFor), until its owner's is there too. (2) caught on something its
        // owner passed: from 3 away it slides there in 0.2-0.4 s (glide: steps left) and is not put there at once. PS2_TEST_SMOOTH=0: as before.
        float end[3]{}; uint32_t endClock = 0, waitFor = 0, putBack = 0, glides = 0, waits = 0; int glide = 0;
        static bool smooth() { static const bool v = set("PS2_TEST_SMOOTH", 1) != 0; return v; }
        static std::FILE *err() { static std::FILE *f = [] { const char *v = std::getenv("PS2_TEST_PUPPET_ERR"); return v ? std::fopen(v, "w") : nullptr; }(); return f; }
        static float f(const uint8_t *p, uint32_t o) { float v; std::memcpy(&v, p + o, 4); return v; }
        // Online (rumble_net.inl) the same correction, from the packets; its setting is then the one found here unless set.
        static float set(const char *n, float online) { const bool net = std::getenv("PS2_NET_PORT") != nullptr || onlineArmed; return env(n, net ? online : 0); }
        // at the puppet's 178C90: measure (a test with a recording), then correct. bodyAt(s): the true body (body+60..110) of step s, if it came; from: the newest step that can have.
        template <class BodyAt> void step(uint8_t *ram, uint32_t racer, uint32_t now, uint32_t from, BodyAt bodyAt)
        {
            const uint32_t veh = stateAt(ram, racer + 0xec), body = veh ? stateAt(ram, veh + 0xc) : 0; const Puppet::Line *truth = Puppet::at(now); if (!body) return;
            Was &w = was[now / 20 % 1024]; w = {}; w.clock = now; w.rot = rows(ram, body + 0xa0); w.putRot = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            for (int k = 0; k < 3; ++k) { w.pos[k] = f(ram, body + 0xd0 + k * 4); w.speed[k] = f(ram, body + 0x60 + k * 4); w.spin[k] = f(ram, body + 0x90 + k * 4); }
            struct Keep { Late &l; uint8_t *ram; uint32_t body, now; ~Keep() { for (int k = 0; k < 3; ++k) l.end[k] = f(ram, body + 0xd0 + k * 4); l.endClock = now; } } keep{*this, ram, body, now};
            if (smooth() && endClock + 20 == now)
            {
                float d = 0; for (int k = 0; k < 3; ++k) d += (w.pos[k] - end[k]) * (w.pos[k] - end[k]);
                if (d > 1.5f * 1.5f) { waitFor = putBack + 60 >= now && putBack ? 0 : now + 1200; putBack = 0; glide = 0; ++waits; } // ~9 times what a car goes in a step
            }
            if (err() && truth)
            {
                float d[3], st[3], dist = 0, jump = 0, turn = 0; // the world's up is y (a car on the ground: its B0 row about 0 1 0)
                for (int k = 0; k < 3; ++k) { d[k] = w.pos[k] - f(truth->body, 0x70 + k * 4); dist += d[k] * d[k]; st[k] = (w.pos[k] - last[k]) - (f(truth->body, 0x70 + k * 4) - lastTrue[k]); jump += st[k] * st[k]; }
                for (uint32_t row = 0; row < 3; ++row) // the most any of its three rows (A0, B0, C0) is turned from the true car's, in degrees
                {
                    float dot = 0, a = 0, t = 0; for (int k = 0; k < 3; ++k) { const float o = f(ram, body + 0xa0 + row * 16 + k * 4), r = f(truth->body, 0x40 + row * 16 + k * 4); dot += o * r; a += o * o; t += r * r; }
                    turn = std::max(turn, float(std::acos(std::clamp(dot / std::sqrt(std::max(a * t, 1e-12f)), -1.f, 1.f)) * 57.29578f));
                }
                // then: its slip (degrees between where its nose points, row C0, and where it moves, along the ground), the true car's, the true
                // speed along the ground, and how far its heading is from the true one (degrees): the "drives sideways" of the testers (2026-12-20)
                const auto slipOf = [](float hx, float hz, float vx, float vz) { return std::hypot(vx, vz) < 2 ? 0.0f : float(std::remainder(std::atan2(vx, vz) - std::atan2(hx, hz), 6.2831853) * 57.29578); };
                const float sp = slipOf(f(ram, body + 0xc0), f(ram, body + 0xc8), w.speed[0], w.speed[2]), st_ = slipOf(f(truth->body, 0x60), f(truth->body, 0x68), f(truth->body, 0), f(truth->body, 8));
                const float yawErr = float(std::remainder(std::atan2(f(ram, body + 0xc0), f(ram, body + 0xc8)) - std::atan2(f(truth->body, 0x60), f(truth->body, 0x68)), 6.2831853) * 57.29578);
                if (any) std::fprintf(err(), "%u %.4f %.4f %.4f %.2f %.5f %.5f %.2f %.2f %.2f %.2f\n", now, std::sqrt(dist), d[1], std::sqrt(jump), turn, w.pos[1], f(truth->body, 0x74), sp, st_, std::hypot(f(truth->body, 0), f(truth->body, 8)), yawErr);
                for (int k = 0; k < 3; ++k) { last[k] = w.pos[k]; lastTrue[k] = f(truth->body, 0x70 + k * 4); } any = true;
                if (now % 1200 == 0) std::fflush(err());
            }
            // PS2_TEST_PUPPET_FIXR: part of the turn error a step (rows A0-C0, kept square), PS2_TEST_PUPPET_FIXW: the same of body+90 (its spin)
            // PS2_TEST_PUPPET_FLAT=1: only along the ground: x and z of place and speed, and the heading (a turn about the world's y). How high
            // it is, and how it leans and rolls, stay the game's own (its wheels on the ground): the full correction made it sink and its
            // wheels bounce (owner, watching track 1, 2026-12-17).
            static const bool flat = set("PS2_TEST_PUPPET_FLAT", 1) != 0;
            // PS2_TEST_PUPPET_TURN=1 with FLAT: the whole turn after all (not only the heading); =2: the whole turn only while the true
            // car or the puppet is not upright (a stunt in the air: with the heading alone the puppet did its roll late and landed on its roof).
            static const int turn = int(set("PS2_TEST_PUPPET_TURN", 2));
            // PS2_TEST_PUPPET_PULL=k (a second): the place is not put; the car is steered by its speed instead, so the game's own physics moves
            // it (walls, wheels). Where the true car is now is guessed from the newest packet (its place + its speed x how late); the speed
            // wanted is the true one + k x how far from that guess it is now; FIXV of the way to it a step. Nothing is summed, nothing winds up.
            // (A first try summed the speed given since the packet: that speed never went away, it swung wider and threw the car, 2026-12-17.)
            static const float pull = set("PS2_TEST_PUPPET_PULL", 4);
            // PS2_TEST_PUPPET_JUMP=distance (with PULL; online 3): from that far from the guess the whole car is put there at once: place, speed,
            // turn and spin as the true car's (B3, 2026-12-17: the puppet caught on a computer car that the other game has elsewhere, stood
            // 1.5 s while the true car drove on, 16 away, and the pull took 5 s to bring it back; a race on its own never had it 1.8 away).
            static const float jumpAt = set("PS2_TEST_PUPPET_JUMP", 3) > 0 ? set("PS2_TEST_PUPPET_JUMP", 3) : 1e30f;
            // Testers (2026-12-20): online the other cars "drive sideways" while their place is right. Measured (a5/sum.py slip): 100 ms late,
            // 5% lost, track 1: slip 2.1 deg from the true car's on the average, p95 9.8, p99 17. Three ways, each its own knob:
            // YAWNOW=1: the heading wanted is the true one now (the packet's + its spin about y, rad/s: R2 0.94 on a recording, x how late),
            // against ours now; before, the error of the packet's moment less what was put since (our own turning since then not counted).
            // FIXWY=k: k of the way to the true spin about y each step (it turns as fast as the true car). SIDE=k: of the speed the pull
            // gives, the part across the car's nose is k of itself (1: as before); the place is then reached by driving and turning.
            // Found (60 s, tracks 1, 9, 12; 100 ms late, 5% lost, a packet every 2 steps as online near): YAWNOW + FIXWY 0.2: slip p95 8.2/8.7/14.1
            // -> 6.4/7.2/10.2 deg, heading p95 7.6/7.3/9.1 -> 4.8/6.3/5.9, place 0.117/0.165/0.153 -> 0.139/0.173/0.159; SIDE 0.3-0.5 no better. Online: on.
            static const bool yawNow = set("PS2_TEST_PUPPET_YAWNOW", 1) != 0; static const float fixwy = set("PS2_TEST_PUPPET_FIXWY", 0.2f), side = std::getenv("PS2_TEST_PUPPET_SIDE") ? env("PS2_TEST_PUPPET_SIDE", 1) : 1.0f;
            static const float fix = env("PS2_TEST_PUPPET_FIX", 0), fixv = set("PS2_TEST_PUPPET_FIXV", 0.2f), fixr = set("PS2_TEST_PUPPET_FIXR", 0.2f), fixw = env("PS2_TEST_PUPPET_FIXW", 0), snap = env("PS2_TEST_PUPPET_SNAP", 1e30f);
            if (fix <= 0 && fixv <= 0 && fixr <= 0 && fixw <= 0 && pull <= 0) return;
            for (uint32_t s = from, n = 0; n < 512 && s >= 20; s -= 20, ++n)
            {
                const Was &then = was[s / 20 % 1024]; const uint8_t *lb = bodyAt(s); if (then.clock != s || !lb) continue;
                struct { const uint8_t *body; } line{lb}; const auto *l = &line;
                float e[3], ev[3], ew[3], size = 0; M3 er = mul(tr(rows(l->body, 0x40)), then.rot, false); // the turn from where it was to the true one
                for (int k = 0; k < 3; ++k) { e[k] = f(l->body, 0x70 + k * 4) - then.pos[k]; ev[k] = f(l->body, k * 4) - then.speed[k]; ew[k] = f(l->body, 0x30 + k * 4) - then.spin[k]; }
                for (uint32_t u = s; u < now; u += 20) if (const Was &p = was[u / 20 % 1024]; p.clock == u) { er = mul(er, p.putRot, true); for (int k = 0; k < 3; ++k) { e[k] -= p.putPos[k]; ev[k] -= p.putSpeed[k]; ew[k] -= p.putSpin[k]; } }
                float part_ = 0; // of the glide
                if (pull > 0) // steered by speed (above); the turn below as before
                {
                    // Older than half a second: left to itself (2026-12-19: held at that last guess, every car braked to a stand within a second of
                    // silence, and leapt up to 20 on once packets came again)
                    if (now - s > 600) { glide = 0; return; }
                    const float late = std::min(float(now - s) / 1200, 0.5f); // the guess goes no further than half a second (B4: a packet a second old ran it off)
                    float far = 0; for (int k = 0; k < 3; ++k) { const float g = f(l->body, 0x70 + k * 4) + f(l->body, k * 4) * late - f(ram, body + 0xd0 + k * 4); far += g * g; }
                    w.far = std::sqrt(far);
                    if (w.far < jumpAt) waitFor = 0;
                    else if (now < waitFor) return; // its owner's has not come yet
                    if (w.far >= jumpAt && !glide)
                    {
                        static const bool told = std::getenv("PS2_TEST_JUMPLOG") != nullptr;
                        if (told && !glide && now >= waitFor)
                        {
                            float own = 0, mine = 0, moved = -1, off = 0; for (int k = 0; k < 3; ++k) { own += f(l->body, k * 4) * f(l->body, k * 4); mine += w.speed[k] * w.speed[k]; }
                            for (uint32_t q = s - 20, m = 0; m < 60 && q >= 20; q -= 20, ++m) if (const uint8_t *was_ = bodyAt(q)) // did the true car itself leap between its last two packets
                            { moved = 0; for (int k = 0; k < 3; ++k) { const float d = f(l->body, 0x70 + k * 4) - f(was_, 0x70 + k * 4) - (f(l->body, k * 4) + f(was_, k * 4)) * 0.5f * float(s - q) / 1200; moved += d * d; } moved = std::sqrt(moved); off = float(s - q) / 20; break; }
                            std::fprintf(stderr, "[jump] clock %u slot %d far %.2f up %.2f age %u steps, true speed %.1f here %.1f, true leap %.2f over %.0f steps, before", now, slot, double(w.far), double(f(l->body, 0x74) - f(ram, body + 0xd4)), (now - s) / 20, double(std::sqrt(own)), double(std::sqrt(mine)), double(moved), double(off));
                            for (uint32_t b : {1u, 5u, 10u, 20u, 40u, 80u}) { const Was &p = was[(now / 20 - b) % 1024]; std::fprintf(stderr, " %.2f", p.clock == now - b * 20 ? double(p.far) : -1.0); } std::fputc(10, stderr);
                        }
                        float leap = 0; // the true car's own, between its last two packets: then at once, as it did
                        for (uint32_t q = s - 20, m = 0; m < 60 && q >= 20; q -= 20, ++m) if (const uint8_t *b = bodyAt(q))
                        { for (int k = 0; k < 3; ++k) { const float d = f(l->body, 0x70 + k * 4) - f(b, 0x70 + k * 4) - (f(l->body, k * 4) + f(b, k * 4)) * 0.5f * float(s - q) / 1200; leap += d * d; } break; }
                        if (smooth() && w.far < 8 && leap < jumpAt * jumpAt) { glide = std::clamp(int(w.far * 4), 12, 24); ++glides; }
                    }
                    if (w.far >= jumpAt && !glide)
                    {
                        for (int k = 0; k < 3; ++k)
                        {
                            const float g = f(l->body, 0x70 + k * 4) + f(l->body, k * 4) * late; for (uint32_t o : {0xd0u, 0x100u}) std::memcpy(ram + body + o + k * 4, &g, 4);
                            std::memcpy(ram + body + 0x60 + k * 4, l->body + k * 4, 4); std::memcpy(ram + body + 0x90 + k * 4, l->body + 0x30 + k * 4, 4);
                        }
                        for (int i = 0; i < 9; ++i) std::memcpy(ram + body + 0xa0 + (i / 3) * 16 + (i % 3) * 4, l->body + 0x40 + (i / 3) * 16 + (i % 3) * 4, 4);
                        w.putRot = er; const M3 t = rows(l->body, 0x40); w.putYaw = std::remainder(std::atan2(t[6], t[8]) - std::atan2(w.rot[6], w.rot[8]), 6.2831853f); ++jumps;
                        return;
                    }
                    if (glide) // a part of the rest of the way each step, through what it is caught on; moving and spinning as the true car
                    {
                        part_ = 1.f / float(glide--);
                        for (int k = 0; k < 3; ++k)
                        {
                            const float here = f(ram, body + 0xd0 + k * 4), g = here + part_ * (f(l->body, 0x70 + k * 4) + f(l->body, k * 4) * late - here); for (uint32_t o : {0xd0u, 0x100u}) std::memcpy(ram + body + o + k * 4, &g, 4);
                            std::memcpy(ram + body + 0x60 + k * 4, l->body + k * 4, 4); std::memcpy(ram + body + 0x90 + k * 4, l->body + 0x30 + k * 4, 4);
                        }
                    }
                    else
                    {
                        for (int k = 0; k < 3; ++k)
                        {
                            if (flat && k == 1) continue;
                            const float trueV = f(l->body, k * 4), guess = f(l->body, 0x70 + k * 4) + trueV * late, here = f(ram, body + 0xd0 + k * 4), v = f(ram, body + 0x60 + k * 4);
                            w.pull[k] = fixv * (trueV + pull * (guess - here) - v);
                        }
                        if (const float hx = f(ram, body + 0xc0), hz = f(ram, body + 0xc8), hn = std::hypot(hx, hz); side != 1 && hn > 0.3f)
                        { const float ux = hx / hn, uz = hz / hn, along = w.pull[0] * ux + w.pull[2] * uz; w.pull[0] = along * ux + side * (w.pull[0] - along * ux); w.pull[2] = along * uz + side * (w.pull[2] - along * uz); }
                        for (int k = 0; k < 3; ++k) if (!(flat && k == 1)) { const float x = f(ram, body + 0x60 + k * 4) + w.pull[k]; std::memcpy(ram + body + 0x60 + k * 4, &x, 4); }
                    }
                    if (fixwy > 0 && !glide) { const float wy = f(ram, body + 0x94), x = wy + fixwy * (f(l->body, 0x34) - wy); std::memcpy(ram + body + 0x94, &x, 4); }
                    for (int k = 0; k < 3; ++k) e[k] = ev[k] = ew[k] = 0;
                }
                float yaw = 0; const auto heading = [](const float *c) { return std::atan2(c[0], c[2]); }; // from row C0
                if (flat)
                {
                    e[1] = ev[1] = 0; for (float &x : ew) x = 0;
                    const M3 t = rows(l->body, 0x40); const bool level = std::hypot(t[6], t[8]) > 0.3f && std::hypot(then.rot[6], then.rot[8]) > 0.3f;
                    yaw = level ? std::remainder(heading(&t[6]) - heading(&then.rot[6]), 6.2831853f) : 0;
                    for (uint32_t u = s; u < now; u += 20) if (const Was &p = was[u / 20 % 1024]; p.clock == u) yaw -= p.putYaw;
                    yaw = std::remainder(yaw, 6.2831853f);
                    if (const M3 o = rows(ram, body + 0xa0); yawNow && level && std::hypot(o[6], o[8]) > 0.3f)
                        yaw = std::remainder(heading(&t[6]) + f(l->body, 0x34) * std::min(float(now - s) / 1200, 0.5f) - heading(&o[6]), 6.2831853f);
                }
                for (int k = 0; k < 3; ++k) size += e[k] * e[k];
                const float a = std::sqrt(size) >= snap ? 1 : fix;
                for (int k = 0; k < 3; ++k)
                {
                    w.putPos[k] = a * e[k]; w.putSpeed[k] = (a == 1 ? 1 : fixv) * ev[k];
                    for (uint32_t o : {0xd0u, 0x100u}) { const float v = f(ram, body + o + k * 4) + w.putPos[k]; std::memcpy(ram + body + o + k * 4, &v, 4); }
                    const float v = f(ram, body + 0x60 + k * 4) + w.putSpeed[k]; std::memcpy(ram + body + 0x60 + k * 4, &v, 4);
                    w.putSpin[k] = (a == 1 ? 1 : fixw) * ew[k]; const float x = f(ram, body + 0x90 + k * 4) + w.putSpin[k]; std::memcpy(ram + body + 0x90 + k * 4, &x, 4);
                }
                if (const float ar = a == 1 ? 1 : std::max(fixr, part_); ar > 0)
                {
                    const M3 t = rows(l->body, 0x40), o = rows(ram, body + 0xa0);
                    const bool whole = !flat || part_ > 0 || turn == 1 || (turn == 2 && (t[4] < 0.9f || o[4] < 0.9f)); // B0's y: upright
                    if (!whole) { w.putYaw = ar * yaw; const float c = std::cos(w.putYaw), sn = std::sin(w.putYaw); w.putRot = {c, 0, sn, 0, 1, 0, -sn, 0, c}; }
                    else w.putRot = part(er, ar);
                    M3 m = mul(o, w.putRot, true);
                    if (whole && std::hypot(m[6], m[8]) > 0.3f && std::hypot(o[6], o[8]) > 0.3f) w.putYaw = std::remainder(heading(&m[6]) - heading(&o[6]), 6.2831853f); // the heading it moved, for the heading's sum
                    float *A = &m[0], *B = &m[3], *C = &m[6]; const auto unit = [](float *v) { const float n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); if (n > 0) for (int k = 0; k < 3; ++k) v[k] /= n; };
                    const auto dot = [](const float *x, const float *y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
                    // square again (Gram-Schmidt from B0, up): float drift only
                    unit(B); { const float d = dot(C, B); for (int k = 0; k < 3; ++k) C[k] -= d * B[k]; } unit(C);
                    { const float d1 = dot(A, B), d2 = dot(A, C); for (int k = 0; k < 3; ++k) A[k] -= d1 * B[k] + d2 * C[k]; } unit(A);
                    for (int i = 0; i < 9; ++i) std::memcpy(ram + body + 0xa0 + (i / 3) * 16 + (i % 3) * 4, &m[i], 4);
                }
                return;
            }
        }
    } late; // the tests' (PS2_TEST_PUPPET)
    std::array<uint32_t, 8> netCorrected{}, netRest{}; // by slot: the clock of its last correction, and of the last made by netCorrectRest
    std::array<Late, 8> netLate; // online: one a car, by its slot
    // PS2_TEST_PUPPET_LOOK=1 (to watch it): the player's camera, as it stands to the player's car (its matrix at *1F1CA8, body+A0..DF;
    // only its heading), is put the same way behind the puppet. Called just before 154750 derives the view; the caller puts the game's own frame back.
    bool lookAtPuppet(uint8_t *ram, uint32_t view, float *own)
    {
        static const bool on = std::getenv("PS2_TEST_PUPPET_LOOK") != nullptr; if (!on || Puppet::car() < 0) return false;
        const uint32_t racer = puppet.seats[Puppet::car()], veh = racer ? stateAt(ram, racer + 0xec) : 0, body = veh ? stateAt(ram, veh + 0xc) : 0, player = stateAt(ram, 0x1f1ca8);
        if (!body || !player) return false;
        float m[16], p[16], q[16]; std::memcpy(own, ram + view + 0x2c0, 64); std::memcpy(m, own, 64); std::memcpy(p, ram + player, 64); std::memcpy(q, ram + body + 0xa0, 64);
        // only where a car heads, not how it leans or rolls (the world's up stays up): its C0 row flat, B0 = y, A0 = B0 x C0
        static float last[2][2] = {{0, 1}, {0, 1}};
        for (int k = 0; k < 2; ++k)
        {
            float *x = k ? q : p; const float h = std::sqrt(x[8] * x[8] + x[10] * x[10]);
            if (h > 0.2f) { last[k][0] = x[8] / h; last[k][1] = x[10] / h; }
            const float cx = last[k][0], cz = last[k][1]; const float r[12] = {cz, 0, -cx, 0, 0, 1, 0, 0, cx, 0, cz, 0}; std::memcpy(x, r, 48);
        }
        for (int row = 0; row < 4; ++row)
        {
            float v[3], rel[3]; for (int i = 0; i < 3; ++i) v[i] = m[row * 4 + i] - (row == 3 ? p[12 + i] : 0);
            for (int k = 0; k < 3; ++k) rel[k] = v[0] * p[k * 4] + v[1] * p[k * 4 + 1] + v[2] * p[k * 4 + 2];
            for (int i = 0; i < 3; ++i) m[row * 4 + i] = rel[0] * q[i] + rel[1] * q[4 + i] + rel[2] * q[8 + i] + (row == 3 ? q[12 + i] : 0);
        }
        std::memcpy(ram + view + 0x2c0, m, 64); return true;
    }
    static uint32_t raw(const uint8_t *p, uint32_t o) { uint32_t v; std::memcpy(&v, p + o, 4); return v; } // word() refuses 0
    // PS2_TEST_NET_RNG=FROM/TO (a test, C1): every draw of 127E70, the game's random maker, between race clocks FROM and TO, with who asked
    // (ra) and, when the caller has it in a0, the racer: what the two games draw differently.
    PS2Runtime::RecompiledFunction rngOwn;
    void onRng(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const std::array<uint32_t, 2> span = [] { std::array<uint32_t, 2> v{0, 0}; if (const char *s = std::getenv("PS2_TEST_NET_RNG")) { char *e; v[0] = uint32_t(std::strtoul(s, &e, 10)); if (*e == '/') v[1] = uint32_t(std::strtoul(e + 1, nullptr, 10)); } return v; }();
        const uint32_t ra = getRegU32(ctx, 31), a0 = getRegU32(ctx, 4), clock = word(ram, 0x1f22b8);
        rngOwn(ram, ctx, runtime);
        if (clock >= span[0] && clock < span[1]) std::fprintf(stderr, "[rng] draw clock %u ra %x a0 %x -> %08x%c", clock, ra, a0, getRegU32(ctx, 2), 10);
    }
    // C2 (docs/ONLINE_PLAN.md): the other player's power-ups are its game's. 180A60 (powerup_give, from 180C00 when a car hits a box) gives
    // its car nothing here, only says it took one when a slot is free (as it would), so the box goes; what it holds comes in the packets.
    // PS2_TEST_NET_RNG as well: every power-up given, to which grid slot (do both games give alike?).
    PS2Runtime::RecompiledFunction giveOwn;
    void onGive(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const bool told = std::getenv("PS2_TEST_NET_RNG") != nullptr;
        const uint32_t racer = getRegU32(ctx, 4) & 0x1ffffff, kind = getRegU32(ctx, 5) & 0xff, clock = word(ram, 0x1f22b8);
        const bool theirs = racer >= 0x100000 && racer < 0x1fff000 && net.theirs(ram, racer);
        const uint8_t before[2] = {theirs ? uint8_t(0) : ram[racer + 0x134], theirs ? uint8_t(0) : ram[racer + 0x135]};
        if (theirs) { SET_GPR_U32(ctx, 2, ram[racer + 0x134] == 0xff || ram[racer + 0x135] == 0xff ? 1u : 0u); ctx->pc = getRegU32(ctx, 31); }
        else giveOwn(ram, ctx, runtime);
        if (told) std::fprintf(stderr, "[give] clock %u slot %u kind %u held %d %d -> %d %d%s%c", clock, ram[racer + 0x137], kind, int8_t(before[0]), int8_t(before[1]), int8_t(ram[racer + 0x134]), int8_t(ram[racer + 0x135]), theirs ? " (another game's car: not given here)" : "", 10);
    }
    // 17F790 (powerupUpdateDriver, each car each step from 17AE50) for the other's car: it holds nothing while it runs (its active skills
    // still run down, but it fires nothing of its own), then its uses from the packets are played through 17F500 at their clocks, and it
    // is left holding what the other holds.
    // A function of the game's, called from a hook between its own steps, run to its end: generated code leaves a function at every
    // jump that is not a call (a switch's JR, a jump to another function) with ctx->pc there, for the scheduler's loop to go on. So
    // this goes on likewise until the function returns to `back` (an address no one jumps to on that path). C3 audit: 17F500 begins
    // with its kinds' switch, and called once it did nothing past it.
    void guestRun(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime, uint32_t at, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t back = 0x17f790)
    {
        const R5900Context own = *ctx; const EeScheduler::Whole whole(runtime->eeScheduler());
        SET_GPR_U32(ctx, 4, a0); SET_GPR_U32(ctx, 5, a1); SET_GPR_U32(ctx, 6, a2); SET_GPR_U32(ctx, 7, a3); SET_GPR_U32(ctx, 31, back); ctx->pc = at;
        int n = 0; for (; n < 100000 && ctx->pc != back; ++n) runtime->lookupFunction(ctx->pc)(ram, ctx, runtime);
        if (n == 100000) std::fprintf(stderr, "[net] %x did not come back%c", at, 10);
        *ctx = own;
    }
    PS2Runtime::RecompiledFunction pupPowerOwn;
    // PS2_TEST_NET_AUDIT=DIR (a test, C3; both games, no autopilot: the two players stand on the grid): from clock 7200, every 6 s one
    // power-up: turns 0-10 seat 0's player fires the 11 kinds (not 4, the box) forward, turns 11-21 seat 1's backward. Both games write
    // their picture 0.25, 1 and 2 s after each (DIR/tTT_kK_by{a|b}_+MS_{a|b}.png) and log the turn (toolchain/test/c3/audit.py).
    void audit(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime, uint32_t me)
    {
        static const char *dir = std::getenv("PS2_TEST_NET_AUDIT"); static constexpr uint8_t kinds[] = {0, 1, 2, 3, 5, 6, 7, 8, 9, 10, 11};
        const uint32_t clock = word(ram, 0x1f22b8); if (!dir || !net.on || clock < 7200) return;
        const uint32_t turn = (clock - 7200) / 7200, in = (clock - 7200) % 7200; if (turn >= 22) return;
        const uint8_t kind = kinds[turn % 11]; const int shooter = turn < 11 ? 0 : 1; const char who = "ab"[shooter], self = "ab"[net.seat ? 1 : 0];
        for (const uint32_t at : {300u, 1200u, 2400u}) if (in == at)
        { char p[512]; std::snprintf(p, sizeof p, "%s/t%02u_k%u_by%c_+%04u_%c.png", dir, turn, kind, who, at * 1000 / 1200, self); rumbleShot(p); }
        if (in != 0 || net.seat != shooter) return;
        std::fprintf(stderr, "[audit] turn %u: our player fires kind %u %s%c", turn, kind, shooter ? "backward" : "forward", 10);
        const uint32_t pad = checked(word(ram, me + 0x158), 0x20), held = word(ram, pad + 0xc), rear = word(ram, 0x1f2824 + (ram[pad] & 1) * 0x34);
        put(ram, pad + 0xc, shooter ? held | rear : held & ~rear);
        guestRun(ram, ctx, runtime, 0x17f500, me, kind, 0, shooter ? 0u : 3000u);
        put(ram, pad + 0xc, held);
    }
    void onPupPowerUps(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t racer = getRegU32(ctx, 4) & 0x1ffffff, clock = word(ram, 0x1f22b8);
        // C3: what the others hit of our cars, as their games saw it
        if (net.racing(ram)) while (!net.hitsToTake.empty())
        {
            const rr_net::Event h = net.hitsToTake.front(); net.hitsToTake.pop_front(); const uint32_t car = net.racerOf(ram, h.to); if (!car || net.theirs(ram, car)) continue;
            ++net.hitsTaken; std::fprintf(stderr, "[net] clock %u: car %u hit our car %u: skill %u, %d ticks (its clock %u)%c", clock, h.from, h.to, h.kind, h.a3, h.clock, 10);
            net.mirroring = true; guestRun(ram, ctx, runtime, 0x17fdb0, car, h.kind, uint32_t(h.a3), 0); net.mirroring = false;
        }
        if (racer >= 0x100000 && racer < 0x1fff000 && racer == (word(ram, 0x1f22a0) & 0x1ffffff)) { pupPowerOwn(ram, ctx, runtime); audit(ram, ctx, runtime, racer); return; }
        if (racer < 0x100000 || racer >= 0x1fff000 || !net.theirs(ram, racer)) { pupPowerOwn(ram, ctx, runtime); return; }
        const uint8_t slot = net.slot(ram, racer); auto &car = net.cars[slot];
        ram[racer + 0x134] = ram[racer + 0x135] = 0xff;
        pupPowerOwn(ram, ctx, runtime);
        while (!car.toPlay.empty() && car.toPlay.front().clock <= clock)
        {
            const rr_net::Event u = car.toPlay.front(); car.toPlay.pop_front(); ++net.usesPlayed;
            std::fprintf(stderr, "[net] clock %u: car %u's use (event %u, kind %u, a3 %d, its clock %u) played%c", clock, slot, u.n, u.kind, u.a3, u.clock, 10);
            guestRun(ram, ctx, runtime, 0x17f500, racer, u.kind, u.a2, uint32_t(u.a3));
        }
        ram[racer + 0x134] = car.held[0]; ram[racer + 0x135] = car.held[1];
        // C3: its active skills are its game's (hits, the track's Nitro pads, its own power-ups): 17FDB0 starts none on it here
        // (onSkillStart) but those its packets show, and those they do not are let run out (1 tick left). The packets say them when they
        // change: what is left is counted down from then.
        const uint8_t theirs = std::min<uint8_t>(car.active, 4); const int32_t age = int32_t(clock > car.stateClock ? clock - car.stateClock : 0);
        const auto here = [&](uint8_t kind) { int c = 0; for (uint32_t i = 0; i < std::min<uint32_t>(ram[racer + 0x136], 4); ++i) c += ram[racer + 0x138 + i * 8] == kind; return c; };
        const auto said = [&](uint8_t kind, uint32_t n) { int c = 0; for (uint32_t i = 0; i < n; ++i) c += car.skills[i].kind == kind; return c; };
        for (uint32_t i = 0; i < theirs; ++i)
        {
            const uint8_t kind = car.skills[i].kind; const int32_t left = int32_t(car.skills[i].ticks) - age;
            if (left <= 60 || said(kind, i + 1) <= here(kind)) continue;
            std::fprintf(stderr, "[net] clock %u: skill %u started on car %u (%d ticks left)%c", clock, kind, slot, left, 10);
            net.mirroring = true; guestRun(ram, ctx, runtime, 0x17fdb0, racer, kind, uint32_t(left), 0); net.mirroring = false;
        }
        for (uint32_t j = 0, n = std::min<uint32_t>(ram[racer + 0x136], 4); j < n; ++j)
        {
            const uint8_t kind = ram[racer + 0x138 + j * 8]; int upTo = 0; for (uint32_t i = 0; i <= j; ++i) upTo += ram[racer + 0x138 + i * 8] == kind;
            if (upTo > said(kind, theirs) && int32_t(word(ram, racer + 0x13c + j * 8)) > 1)
            { std::fprintf(stderr, "[net] clock %u: skill %u ended on car %u (not in its packets)%c", clock, kind, slot, 10); put(ram, racer + 0x13c + j * 8, 1); }
        }
    }
    // 17FDB0 (skill_start: a0 racer, a1 kind, a2 ticks). A hit is the shooter's to decide (what its player saw hit, hits): 180240 (a blast:
    // s1 the shooter's id, racer+C0) and 182B10 (s3 the shot, its +F4 the shooter) call it for the car hit. Our player's hit on the
    // other's car goes in our packets and that game starts it; the other's hit on our player is not started here but when its packets
    // say. Nothing else starts on the other's car here either (C3: its active skills come from its packets).
    PS2Runtime::RecompiledFunction skillStartOwn;
    uint32_t hitter(uint8_t *ram, R5900Context *ctx)
    {
        const uint32_t ra = getRegU32(ctx, 31);
        if (ra == 0x182c80) { const uint32_t shot = getRegU32(ctx, 19) & 0x1ffffff; return shot >= 0x100000 && shot < 0x1fff000 ? word(ram, shot + 0xf4) & 0x1ffffff : 0; }
        if (ra != 0x180800) return 0;
        const uint16_t id = uint16_t(getRegU32(ctx, 17));
        for (uint32_t i = 0; i < 8 && i < word(ram, 0x1f2270); ++i) if (const uint32_t r = word(ram, 0x1f2280 + i * 4) & 0x1ffffff; r >= 0x100000 && r < 0x1fff000 && uint16_t(ram[r + 0xc0] | ram[r + 0xc1] << 8) == id) return r;
        return 0;
    }
    void onSkillStart(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t racer = getRegU32(ctx, 4) & 0x1ffffff, kind = getRegU32(ctx, 5), clock = word(ram, 0x1f22b8), me = word(ram, 0x1f22a0) & 0x1ffffff;
        if (!net.mirroring && racer >= 0x100000 && racer < 0x1fff000 && net.racing(ram))
        {
            const uint32_t from = hitter(ram, ctx), by = net.isRacer(from) ? from : 0; const bool theirs = net.theirs(ram, racer), byTheirs = by && net.theirs(ram, by);
            if (theirs && by && !byTheirs && kind < 12)
            {
                net.tell(clock, true, uint8_t(kind), 0, int32_t(getRegU32(ctx, 6)), net.slot(ram, by), net.slot(ram, racer));
                std::fprintf(stderr, "[net] clock %u: our car %u hit car %u: skill %u, %d ticks, event %u%c", clock, net.slot(ram, by), net.slot(ram, racer), kind, int32_t(getRegU32(ctx, 6)), net.eventN, 10);
            }
            if (theirs || byTheirs)
            {
                if (++net.skillsRefused <= 60) std::fprintf(stderr, "[net] clock %u: skill %u not started on car %u here (%s, by %x)%c", clock, kind, net.slot(ram, racer), theirs ? "another game's" : "hit by another game's", getRegU32(ctx, 31), 10);
                SET_GPR_U32(ctx, 2, ~0u); ctx->pc = getRegU32(ctx, 31); return;
            }
        }
        static const bool audited = std::getenv("PS2_TEST_NET_AUDIT") != nullptr; const uint32_t ra = getRegU32(ctx, 31), dur = getRegU32(ctx, 6);
        skillStartOwn(ram, ctx, runtime);
        if (audited) std::fprintf(stderr, "[audit] clock %u: 17FDB0 on %s, kind %u, %d ticks, by %x -> %d, active now %u%c", clock, racer == me ? "our player" : net.drives(ram, racer) ? "the other's car" : "a computer car", kind, int32_t(dur), ra, int32_t(getRegU32(ctx, 2)), ram[racer + 0x136], 10);
    }
    // PS2_TEST_NET_WATCH=1 (a test): what 17AE50's callees (the ones run for each computer car) change in the puppet's racer, vehicle and body.
    static constexpr uint32_t watched[] = {0x174d00, 0x175210, 0x177140, 0x177670, 0x17f790}; // and 1760B0: onCatchUp
    // Whether it lies on its roof, and the power that leaves it, are its owner's too (2026-12-19: each game counted down by itself; one that
    // stopped half way drove that car at 3.8 for 13 s while it went 10). The owner's is back on the track: ours is set back by the game, in
    // the next step (the power below 0). On its roof only here, for half a second: not so.
    void wreckAs(uint8_t *ram, uint32_t veh, uint8_t slot, Net::Car &car, const Net::Got &g)
    {
        static const bool on = Late::set("PS2_TEST_WRECK", 1) != 0; if (!on) return;
        const uint32_t clock = word(ram, 0x1f22b8), bits = word(ram, veh + 0x1c); float power = g.power; const bool here = bits & 0x100000;
        if (!here) car.wreckHere = 0; else if (!car.wreckHere) car.wreckHere = clock;
        if (g.wreck) { car.wasWreck = true; power = std::max(power, 0.05f); } // not before its owner's
        else
        {
            if (here && car.wasWreck) { power = 0; netLate[slot & 7].waitFor = clock + 60; netLate[slot & 7].putBack = clock; }
            else if (here && clock > car.wreckHere + 600) { put(ram, veh + 0x1c, bits & ~0x100000u); car.wreckHere = 0; }
            car.wasWreck = false;
        }
        std::memcpy(ram + veh + 0xa30, &power, 4);
    }
    // The gear with its owner's (vehicle+150: 0 reverse, 1..4, -1 at a stand; +154 that gear's ratio, from +158 on; +16C the most it goes in
    // it). Ours at times stayed in one: in reverse (3.75 at most) for up to 13 s while its own game drove it on at 10, and put in the first
    // it stayed there (5.3) as well (2026-12-19). Its own goes faster than ours can: the gear for that speed, as 1461D0 (a boost) chooses
    // it, by the table at [vehicle+7C]+20. Nothing in the packets for it.
    void gearAs(uint8_t *ram, uint32_t veh, uint8_t slot, const Net::Got &g)
    {
        static const bool on = Late::set("PS2_TEST_GEAR", 1) != 0; const int gear = int8_t(ram[veh + 0x150]); if (!on || gear < 0 || gear > 3) return;
        float ahead = 0; for (uint32_t k = 0; k < 12; k += 4) ahead += Late::f(g.body, k) * Late::f(g.body, 0x60 + k); // its speed along its nose (body+C0)
        const float most = Late::f(ram, veh + 0x16c); const uint32_t table = stateAt(ram, veh + 0x7c); if (!table || !(ahead > most + 0.25f)) return;
        // Only after a quarter of a second of it: a car that just changes gear a little later than its owner's does so by itself.
        static std::array<uint32_t, 8> from{}, last{}; const uint32_t clock = word(ram, 0x1f22b8); uint32_t &f = from[slot & 7], &l = last[slot & 7];
        if (clock < l || clock > l + 100 || !f) f = clock; l = clock; if (clock < f + 300) return;
        int to = 3; while (to > 0 && ahead <= Late::f(ram, table + 0x20 + uint32_t(to) * 4)) --to;
        if (++to <= gear) return;
        ram[veh + 0x150] = uint8_t(to); std::memcpy(ram + veh + 0x154, ram + veh + 0x158 + uint32_t(to) * 4, 4);
        static uint32_t told = 0; if (told++ < 20) std::fprintf(stderr, "[net] clock %u: car %u from gear %d to %d, its own goes %.1f, ours at most %.1f%c", clock, slot, gear, to, double(ahead), double(most), 10);
    }
    // How far it is in the race, as its owner counts it, when ours has been another for two of its tellings a second apart (the count
    // takes small moves only, 177670: a car put far off is never counted again). Near the line a moment apart is nothing.
    void alongAs(uint8_t *ram, uint32_t racer, uint8_t slot, const Net::Car &car)
    {
        const uint32_t clock = word(ram, 0x1f22b8); if (!net.started || !car.stateClock || clock > car.stateClock + 300 || word(ram, racer + 0x10c) || car.finish) return;
        uint32_t &at = net.alongAt[slot & 7], &off = net.alongOff[slot & 7]; if (at && car.stateClock < at + 1000) return; at = car.stateClock;
        int16_t laps; std::memcpy(&laps, ram + racer + 0xf2, 2); int32_t along; std::memcpy(&along, ram + racer + 0xfc, 4);
        if (laps == car.laps && std::abs(along - int32_t(car.along)) < 60) { off = 0; return; }
        if (++off < 2) return; off = 0; rr_net::CarState x; x.laps = car.laps; x.along = car.along; x.piece = car.piece; net.putAlong(ram, racer, x);
        std::fprintf(stderr, "[net] clock %u: car %u counted as its own game does: lap %d+%d -> %u+%u%c", clock, slot, laps, along, car.laps, car.along, 10);
    }
    // 1760B0 (a0 = ticks; 17AE50 runs it after all the thinking): lowers vehicle+9E4 and +9E8 of a computer car far in the lead (a
    // catch-up: B3 above, rumble_net.inl). Online the puppet keeps the other car's own.
    PS2Runtime::RecompiledFunction catchUp = nullptr;
    void onCatchUp(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        { const EeScheduler::Whole whole(runtime->eeScheduler()); catchUp(ram, ctx, runtime); }
        for (uint32_t i = 0; i < 8 && i < word(ram, 0x1f2270); ++i)
            if (const uint32_t r = net.racerAt(ram, i); r && net.theirs(ram, r))
                if (auto &car = net.cars[net.slot(ram, r)]; !car.gone(word(ram, 0x1f22b8))) if (alongAs(ram, r, net.slot(ram, r), car); const Net::Got *g = car.newest(word(ram, 0x1f22b8)))
                    if (const uint32_t v = stateAt(ram, r + 0xec)) { for (uint32_t k = 0; k < 2; ++k) if (std::fabs(g->top[k]) < 100) std::memcpy(ram + v + 0x9e4 + k * 4, &g->top[k], 4); wreckAs(ram, v, net.slot(ram, r), car, *g); gearAs(ram, v, net.slot(ram, r), *g); }
    }
    std::array<PS2Runtime::RecompiledFunction, std::size(watched)> watchOwn{};
    template <int K> void onWatch(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint32_t racer = 0; for (uint32_t i = 0; i < 8 && i < word(ram, 0x1f2270); ++i) if (const uint32_t r = word(ram, 0x1f2280 + i * 4) & 0x1ffffff; r >= 0x100000 && r < 0x1fff000 && net.drives(ram, r)) racer = r;
        const uint32_t veh = racer ? stateAt(ram, racer + 0xec) : 0, body = veh ? stateAt(ram, veh + 0xc) : 0, clock = word(ram, 0x1f22b8);
        if (!body || getRegU32(ctx, 31) < 0x17ae50 || getRegU32(ctx, 31) >= 0x17ae50 + 1280) { watchOwn[K](ram, ctx, runtime); return; }
        const uint32_t blocks[3][2] = {{racer, 0x190}, {veh, 0xb40}, {body, 0x200}}; std::vector<uint8_t> saw[3];
        for (int k = 0; k < 3; ++k) saw[k].assign(ram + blocks[k][0], ram + blocks[k][0] + blocks[k][1]);
        { const EeScheduler::Whole whole(runtime->eeScheduler()); watchOwn[K](ram, ctx, runtime); }
        static uint32_t told = 0;
        for (int k = 0; k < 3; ++k) for (uint32_t o = 0; o < blocks[k][1]; o += 4) if (raw(ram, blocks[k][0] + o) != raw(saw[k].data(), o) && clock % 3000 == 0 && told++ < 3000)
            std::fprintf(stderr, "[watch] %x a0 %x clock %u %s+%x %08x<%08x (%g<%g)%c", watched[K], getRegU32(ctx, 4), clock, k == 0 ? "racer" : k == 1 ? "vehicle" : "body", o, raw(ram, blocks[k][0] + o), raw(saw[k].data(), o), double(Late::f(ram, blocks[k][0] + o)), double(Late::f(saw[k].data(), o)), 10);
    }
    // Towards where its own game has it (Late, above): at every step, also without a packet, so that it knows where the car was.
    void netCorrect(uint8_t *ram, uint32_t racer, uint32_t clock)
    {
        const uint8_t slot = net.slot(ram, racer); if (slot >= 8) return;
        const auto &car = net.cars[slot]; Late &l = netLate[slot]; const bool gone = car.gone(clock); l.slot = slot;
        if (net.resets >> slot & 1) { net.resets &= ~(1u << slot); l.was.fill({}); l.any = false; l.glide = 0; l.waitFor = l.endClock = l.putBack = 0; } // back with the others: put at once
        if (clock <= 40) { l.was.fill({}); l.any = false; l.jumps = l.glides = l.waits = 0; l.glide = 0; l.waitFor = l.endClock = l.putBack = 0; } // a new race
        l.step(ram, racer, clock, gone ? 0 : clock, [&](uint32_t s) -> const uint8_t * { const Net::Got *x = car.at(s); return x ? x->body : nullptr; });
        net.jumps[slot] = l.jumps; netCorrected[slot] = clock;
    }
    // A player's car that finished is not thought for any more (2026-12-18: it then stood up to 66 from its place): corrected from the step itself.
    void netCorrectRest(uint8_t *ram, uint32_t clock)
    {
        if (!net.racing(ram) || !net.started) return;
        for (uint32_t i = 0; i < 8; ++i) if (const uint32_t r = net.racerAt(ram, i); r && word(ram, r + 0x10c) && net.theirs(ram, r) && (netCorrected[net.slot(ram, r)] + 40 < clock || netRest[net.slot(ram, r)] + 20 == clock)) { netRest[net.slot(ram, r)] = clock; netCorrect(ram, r, clock); }
    }
    PS2Runtime::RecompiledFunction aiThinkA = nullptr, aiThinkB = nullptr;
    template <PS2Runtime::RecompiledFunction *Own> void onAiThink(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t by = getRegU32(ctx, 31); // only as called by 17AE50 (the autopilot of rumble_dev.cpp calls them too, for the player)
        if (by < 0x17ae50 || by >= 0x17ae50 + 1280) { (*Own)(ram, ctx, runtime); return; }
        const uint32_t racer = getRegU32(ctx, 4) & 0x1ffffff, clock = word(ram, 0x1f22b8), ai = stateAt(ram, racer + 0x158); const int i = puppet.seat(ram, racer, clock);
        const bool b = Own == &aiThinkB; const char *name = b ? "178C90" : "178140";
        if (static bool told = false; !told && Puppet::car() >= 0 && clock >= 1200 && !puppet.played && !Puppet::play().empty())
        {
            told = true; std::fprintf(stderr, "[puppet] seat %d was not thought for by 17AE50 in the first second (the player's car?); seats:", Puppet::car());
            for (uint32_t r : puppet.seats) std::fprintf(stderr, " %x", r); std::fputc(10, stderr);
        }
        // B3 (rumble_net.inl): the other player's car. It does not think (nor take dice: in the other game it is the player, which does not
        // either); 178C90's turn puts the other's newest controls in its AI block, the way 17AE50 then hands them on (rumble_dev.cpp
        // case 8 the other way: mode bits 2/4/8 = mode 2/1/0, amount at +3C or (mode 0) +40, steering x vehicle+4C), then the correction.
        // silent for half a second: the computer drives it here meanwhile, its owner's next packet corrects it
        const bool standIn = net.racing(ram) && net.started && clock > 4800 && net.slot(ram, racer) < 8 && net.drives(ram, racer) && net.cars[net.slot(ram, racer)].quiet(clock);
        if (ai && net.drives(ram, racer) && !standIn)
        {
            if (b)
            {
                const uint32_t veh = stateAt(ram, racer + 0xec); const uint8_t slot = net.slot(ram, racer); auto &car = net.cars[slot]; const Net::Got *g = car.gone(clock) ? nullptr : car.newest(clock); float steer = 0, amount = 0; uint8_t mode = 0; // gone: no gas, no correction
                if (g && veh) { mode = g->mode; steer = std::clamp(g->steer, -1.f, 1.f) * Late::f(ram, veh + 0x4c); amount = std::clamp(g->amount, -10.f, 10.f); }
                std::memcpy(ram + ai + 0x2c, &steer, 4); std::memcpy(ram + ai + 0x34, &amount, 4); ram[ai + 0x38] = mode;
                netCorrect(ram, racer, clock);
                if (++car.drove % 3600 == 1) std::fprintf(stderr, "[net] %s's car (slot %u, racer %x) driven %u steps, clock %u, its newest packet clock %u, put at once %u times%c", net.nameOf(slot).c_str(), slot, racer, car.drove, clock, g ? g->clock : 0, net.jumps[slot], 10);
            }
            ctx->pc = by; return;
        }
        // a computer car of the leader's: it thinks here too, then goes towards where the leader has it (rumble_net.inl)
        if (b && ai && net.theirs(ram, racer))
        {
            { const EeScheduler::Whole whole(runtime->eeScheduler()); (*Own)(ram, ctx, runtime); }
            netCorrect(ram, racer, clock); return;
        }
        if (i >= 0 && ai && i == Puppet::car() && !replaying(ram) && !Puppet::play().empty())
        {
            const Puppet::Line *now = Puppet::at(clock);
            if (!now) { if (!puppet.missing++) std::fprintf(stderr, "[puppet] car %d: nothing recorded for clock %u, it thinks%c", i, clock, 10); (*Own)(ram, ctx, runtime); return; }
            const Puppet::Line *use = Late::on() ? Late::controls(clock) : now;
            if (!use) { use = now; if (b) ++late.early; } // nothing came yet (the first steps): as it truly was
            for (int k = 0; k < 2; ++k) for (uint32_t n = 0; n < now->draws[b][k]; ++n) // the numbers it would have taken, where it would have
            {
                R5900Context c = *ctx; SET_GPR_U32(&c, 31, by); c.pc = k ? 0x127ed0 : 0x127e70; const EeScheduler::Whole whole(runtime->eeScheduler());
                (k ? onDiceEffect : onDiceLogic)(ram, &c, runtime);
            }
            for (const auto &[lo, hi] : Puppet::part()) if (hi > lo) std::memcpy(ram + ai + lo, (b ? use->controls : use->first) + lo, hi - lo);
            if (b)
            {
                if (const uint32_t veh = stateAt(ram, racer + 0xec)) put(ram, veh + 0x9dc, use->vehicle9dc);
                if (Late::on()) late.step(ram, racer, clock, clock >= Late::steps() * 20 ? clock - Late::steps() * 20 : 0, [](uint32_t s) -> const uint8_t * { const Puppet::Line *l = Late::lost(s) || s / 20 % Late::every() ? nullptr : Puppet::at(s); return l ? l->body : nullptr; });
                if (++puppet.played % 1200 == 1) std::fprintf(stderr, "[puppet] car %d driven from the recording, %u steps (clock %u)%c", i, puppet.played, clock, 10);
            }
            ctx->pc = by; return;
        }
        // PS2_TEST_PUPPET_DIFF=car,from[,to] (clocks): every word of RAM and of the scratchpad that 178140 or 178C90 of that car changes (its
        // AI block and the stack below it left out), as a line each. Slow: all of RAM is copied at every call.
        static const std::array<uint32_t, 3> diff = [] { std::array<uint32_t, 3> v{99, 0, 0}; if (const char *s = std::getenv("PS2_TEST_PUPPET_DIFF")) { char *e; v[0] = uint32_t(std::strtoul(s, &e, 10)); for (int k = 1; k < 3 && *e; ++k) v[k] = uint32_t(std::strtoul(e + 1, &e, 10)); } if (!v[2]) v[2] = v[1] + 100; return v; }();
        if (uint32_t(i) == diff[0] && clock >= diff[1] && clock < diff[2])
        {
            static std::vector<uint8_t> was, spad; was.assign(ram, ram + 0x2000000); spad.assign(ps2GetScratchpadHostPtr(), ps2GetScratchpadHostPtr() + PS2_SCRATCHPAD_SIZE);
            { const EeScheduler::Whole whole(runtime->eeScheduler()); (*Own)(ram, ctx, runtime); }
            const uint32_t sp = getRegU32(ctx, 29) & 0x1ffffff; uint32_t n = 0;
            for (uint32_t a = 0; a < 0x2000000; a += 4) if (raw(ram, a) != raw(was.data(), a) && !(a >= sp - 0x1000 && a < sp) && !(a >= ai && a < ai + 0xb0) && n++ < 200)
                std::fprintf(stderr, "[puppet] %s car %d clock %u: %x %08x<%08x%s%c", name, i, clock, a, raw(ram, a), raw(was.data(), a), a >= racer && a < racer + 0x190 ? " (its racer)" : "", 10);
            for (uint32_t a = 0; a < PS2_SCRATCHPAD_SIZE; a += 4) if (raw(ps2GetScratchpadHostPtr(), a) != raw(spad.data(), a) && n++ < 200)
                std::fprintf(stderr, "[puppet] %s car %d clock %u: scratchpad %x %08x<%08x%c", name, i, clock, a, raw(ps2GetScratchpadHostPtr(), a), raw(spad.data(), a), 10);
            std::fprintf(stderr, "[puppet] %s car %d clock %u: %u words changed%c", name, i, clock, n, 10);
            return;
        }
        if (!Puppet::record() || i < 0 || !ai) { (*Own)(ram, ctx, runtime); return; }
        const auto drawn = diceDraws;
        const uint32_t veh = stateAt(ram, racer + 0xec), blocks[4][2] = {{racer, 0x190}, {veh, 0xb40}, {veh ? stateAt(ram, veh + 0x10) : 0, 0x400}, {veh ? stateAt(ram, veh + 0xc) : 0, 0x200}};
        static const bool tell = std::getenv("PS2_TEST_PUPPET_TELL") != nullptr; std::vector<uint8_t> saw[4]; // =1: every word of the car's blocks the two write
        if (tell) for (int k = 0; k < 4; ++k) if (blocks[k][0]) saw[k].assign(ram + blocks[k][0], ram + blocks[k][0] + blocks[k][1]);
        { const EeScheduler::Whole whole(runtime->eeScheduler()); (*Own)(ram, ctx, runtime); } // whole, so what it leaves is there below
        if (tell) for (int k = 0; k < 4; ++k) for (uint32_t o = 0; o < saw[k].size(); o += 4) if (word(ram, blocks[k][0] + o) != raw(saw[k].data(), o))
            std::fprintf(stderr, "[puppet] %s car %d clock %u wrote %s+%x %08x<%08x%c", name, i, clock, k == 0 ? "racer" : k == 1 ? "vehicle" : k == 2 ? "collider" : "body", o, word(ram, blocks[k][0] + o), raw(saw[k].data(), o), 10);
        const std::array<uint16_t, 2> took{uint16_t(diceDraws[0] - drawn[0]), uint16_t(diceDraws[1] - drawn[1])};
        if (!b) { puppet.pending[i] = took; std::memcpy(puppet.pendingFirst[i].data(), ram + ai, 0xb0); return; }
        Puppet::Line l{clock, uint32_t(i), {}, {{puppet.pending[i][0], puppet.pending[i][1]}, {took[0], took[1]}}, {}, veh ? word(ram, veh + 0x9dc) : 0};
        std::memcpy(l.controls, ram + ai, 0xb0); if (const uint32_t body = veh ? stateAt(ram, veh + 0xc) : 0) std::memcpy(l.body, ram + body + 0x60, 0xb0); std::memcpy(l.first, puppet.pendingFirst[i].data(), 0xb0); puppet.pending[i] = {};
        std::fwrite(&l, sizeof l, 1, Puppet::record());
        if (clock % 1200 == 0) std::fflush(Puppet::record());
    }
