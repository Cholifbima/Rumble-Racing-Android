// LAN rooms, included by rumble_net.cpp in its unnamed namespace: the phone that makes the room is its lobby. LanServer speaks what
// server/lobby speaks (RRL2 the room, RRL3 the race's packets), for one room, so the room page, the picks and the race are the online ones.
// A phone that looks asks every address of its own networks "RRLAN2 ASK"; a server answers "RRLAN2 ROOM <game> <code> <players> <phase> <name>".
using Address = std::array<uint8_t, 16>;
int64_t lanMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
std::string lanClean(const char *t) { std::string s; for (; *t && s.size() < 11; ++t) s += std::isalnum(static_cast<unsigned char>(*t)) || *t == '-' || *t == '_' || *t == '.' ? *t : '_'; return s.empty() ? "Player" : s; }
bool lanPrivate(unsigned a, unsigned b) { return a == 10 || a == 127 || (a == 172 && b >= 16 && b < 32) || (a == 192 && b == 168); }
struct LanServer
{
    static constexpr int kPick = 30000, kRace = 1200000, kGone = 6000, kSeatGone = 20000, kHold = 6; // ms, as server/lobby
    struct Member { int seat; Address at; std::string name; int car = 31; bool ready = false; int64_t seen = 0; };
    struct Seat { bool on = false; Address at{}; int64_t seen = 0; std::vector<uint8_t> waiting; };
    Udp u; std::thread thread; std::atomic<bool> stopping{false};
    std::string game, code; std::vector<Member> members; int phase = 0, track = 1, bots = 6, laps = 3; int64_t until = 0; uint32_t race = 0;
    Seat seats[8]; int64_t due = 0; unsigned came = 0;
    ~LanServer() { stop(); }
    bool start(const std::string &itsGame, const std::string &itsCode)
    {
        if (!u.open(uint16_t(kLanPort))) return false;
        game = itsGame; code = itsCode; race = uint32_t(uint64_t(lanMs()) * 2654435761ull % 1000000); thread = std::thread([this] { run(); }); return true;
    }
    void stop() { stopping = true; if (thread.joinable()) thread.join(); }
    static bool same(const Address &a, const Address &b) { sockaddr_in x, y; std::memcpy(&x, a.data(), sizeof x); std::memcpy(&y, b.data(), sizeof y); return x.sin_addr.s_addr == y.sin_addr.s_addr && x.sin_port == y.sin_port; }
    void send(const Address &at, const std::string &t) { u.sendTo(at.data(), reinterpret_cast<const uint8_t *>(t.data()), t.size()); }
    Member *member(const Address &at) { for (auto &m : members) if (same(m.at, at)) return &m; return nullptr; }
    void view(int64_t now)
    {
        std::string rows; for (const auto &m : members) rows += " " + std::to_string(m.seat) + "," + std::to_string(m.car) + "," + (m.ready ? "1" : "0") + "," + m.name;
        const int left = phase == 1 && until > now ? int((until - now) / 1000) : 0;
        for (const auto &m : members) send(m.at, "RRL2 ROOM " + code + " " + std::to_string(phase) + " " + std::to_string(left) + " " + std::to_string(track) + " " + std::to_string(bots) + " " + std::to_string(laps) + " " + std::to_string(m.seat) + " " + std::to_string(members.size()) + rows + " r" + std::to_string(race));
    }
    void waits() { phase = 0; for (auto &m : members) m.ready = false; }
    void racing(int64_t now) { phase = 2; until = now + kRace; ++race; for (auto &m : members) m.ready = true; for (auto &s : seats) s = {}; due = 0; came = 0; } // ready: in the race, until BACK
    void room(const std::string &t, const Address &from, int64_t now)
    {
        char what[8] = "", its[12] = ""; int used = 0; if (std::sscanf(t.c_str(), "RRL2 %7s %11s%n", what, its, &used) < 2) return;
        const std::string w = what; const char *rest = t.c_str() + used; char g[24] = "", name[32] = "";
        if (code != its) { if (w == "JOIN") send(from, "RRL2 NOROOM " + std::string(its)); return; }
        Member *me = member(from);
        if (w == "HOST")
        {
            sockaddr_in a; std::memcpy(&a, from.data(), sizeof a); if (ntohl(a.sin_addr.s_addr) >> 24 != 127) return; // only this phone hosts it
            int tr = track, b = bots, l = laps; if (std::sscanf(rest, "%23s %31s %d %d %d", g, name, &tr, &b, &l) < 3) return;
            if (!me)
            {
                if (std::any_of(members.begin(), members.end(), [](const Member &m) { return m.seat == 0; })) return;
                Member m; m.seat = 0; m.at = from; me = &*members.insert(members.begin(), m);
            }
            if (me->seat != 0) return;
            me->name = lanClean(name); if (phase == 0) { if (tr > 0 && tr < 16) track = tr; bots = std::clamp(b, 0, 6); laps = std::clamp(l, 1, 9); }
        }
        else if (w == "JOIN")
        {
            if (std::sscanf(rest, "%23s %31s", g, name) != 2) return;
            if (game != g) { send(from, "RRL2 MISMATCH " + code); return; }
            if (!me)
            {
                int seat = 1; while (std::any_of(members.begin(), members.end(), [&](const Member &m) { return m.seat == seat; })) ++seat;
                if (phase != 0 || seat > 7) { send(from, "RRL2 FULL " + code); return; } // the eighth place is the host's
                Member m; m.seat = seat; m.at = from; members.push_back(m); me = &members.back();
            }
            me->name = lanClean(name);
        }
        else if (!me) return;
        else if (w == "PICK")
        {
            int car = 0, ok = 0, tr = -1; if (std::sscanf(rest, "%d %d %d", &car, &ok, &tr) < 2 || car < 0 || car >= 108) return;
            if (phase <= 1) { me->car = car; me->ready = phase == 1 && ok == 1; if (me->seat == 0 && tr > 0 && tr < 16) track = tr; }
            if (phase == 1 && std::all_of(members.begin(), members.end(), [](const Member &m) { return m.ready; })) racing(now);
        }
        else if (w == "GO") { if (me->seat == 0 && phase == 0 && members.size() >= 2) { phase = 1; until = now + kPick; for (auto &m : members) m.ready = false; } }
        else if (w == "BACK") { if (phase == 2) me->ready = false; }
        else if (w == "LEAVE") { members.erase(members.begin() + (me - members.data())); me = nullptr; }
        else return;
        if (me) me->seen = now;
        tidy(now); view(now);
    }
    void tidy(int64_t now)
    {
        if (phase == 1 && members.size() < 2) waits();
        if (phase == 1 && now >= until) racing(now);
        if (phase == 2 && (now >= until || std::none_of(members.begin(), members.end(), [](const Member &m) { return m.ready; }))) waits();
    }
    unsigned here() const { unsigned b = 0; for (int i = 0; i < 8; ++i) b |= unsigned(seats[i].on) << i; return b; }
    void seat(const std::string &t, const Address &from, int64_t now) // RRL3 SEAT <code> <game> <race> <seat> <local>
    {
        char its[12] = "", g[24] = ""; unsigned number = 0, s = 8; if (std::sscanf(t.c_str(), "RRL3 SEAT %11s %23s %u %u", its, g, &number, &s) != 4 || code != its || game != g || number != race || s > 7) return;
        Seat &mine = seats[s]; if (mine.on && !same(mine.at, from) && now - mine.seen < 5000) { send(from, "RRL3 TAKEN"); return; }
        for (auto &o : seats) if (&o != &mine && o.on && same(o.at, from)) o = {};
        if (!mine.on || !same(mine.at, from)) mine.waiting.clear();
        mine.on = true; mine.at = from; mine.seen = now; char line[64]; std::snprintf(line, sizeof line, "RRL3 HERE %s %02x - -", Udp::name(from.data()).c_str(), here()); send(from, line); // never straight: each game's packets pass here
    }
    void flush() { for (auto &s : seats) if (!s.waiting.empty()) { u.sendTo(s.at.data(), s.waiting.data(), s.waiting.size()); s.waiting.clear(); } came = 0; due = 0; }
    void packet(const uint8_t *b, size_t n, const Address &from, int64_t now) // race packets, bundled for each seat as server/lobby/src/race.rs does
    {
        int me = -1; for (int i = 0; i < 8; ++i) if (seats[i].on && same(seats[i].at, from)) me = i;
        if (me < 0 || n < 3 || n > kMax + 2) return;
        seats[me].seen = now; const uint8_t to = b[1]; const auto wanted = [&](int i) { return seats[i].on && i != me && (to == 0xff || to == i); };
        if (b[0] == kRelayNow) { for (int i = 0; i < 8; ++i) if (wanted(i)) u.sendTo(seats[i].at.data(), b + 2, n - 2); return; }
        if (came >> me & 1) flush(); // its next one already: the step of the last is over
        const size_t m = n - 2;
        for (int i = 0; i < 8; ++i)
        {
            if (!wanted(i)) continue;
            auto &q = seats[i].waiting; if (!q.empty() && q.size() + m + 3 > 1200) { u.sendTo(seats[i].at.data(), q.data(), q.size()); q.clear(); }
            if (q.empty()) q.push_back(kBundle);
            q.push_back(uint8_t(m)); q.push_back(uint8_t(m >> 8)); q.insert(q.end(), b + 2, b + n);
        }
        came |= 1u << me; if (!due) due = now + kHold;
        if (came == here()) flush();
    }
    void run()
    {
        int64_t tick = 0;
        while (!stopping)
        {
            u.wait(due ? 1 : 50);
            for (int k = 0; k < 256; ++k)
            {
                uint8_t b[1500]; const int r = u.receive(b, sizeof b - 1); if (r == -1) break; if (r < 5 || size_t(r) >= sizeof b) continue;
                Address from{}; u.lastAt(from.data()); sockaddr_in a; std::memcpy(&a, from.data(), sizeof a); const uint32_t ip = ntohl(a.sin_addr.s_addr);
                if (!lanPrivate(ip >> 24, ip >> 16 & 255)) continue; // nobody from outside
                const int64_t now = lanMs();
                if (b[0] == kRelay || b[0] == kRelayNow) { packet(b, size_t(r), from, now); continue; }
                if (r > 200) continue;
                b[r] = 0; const std::string t(reinterpret_cast<const char *>(b));
                if (t.rfind("RRL2 ", 0) == 0) room(t, from, now);
                else if (t.rfind("RRL3 ", 0) == 0) seat(t, from, now);
                else if (t == "RRLAN2 ASK" && !members.empty() && members[0].seat == 0) send(from, "RRLAN2 ROOM " + game + " " + code + " " + std::to_string(members.size()) + " " + std::to_string(phase) + " " + members[0].name);
            }
            const int64_t now = lanMs(); if (due && now >= due) flush();
            if (now - tick < 500) continue;
            tick = now; const size_t before = members.size(); members.erase(std::remove_if(members.begin(), members.end(), [&](const Member &m) { return now - m.seen > (phase == 2 ? 70000 : kGone); }), members.end()); // in a race: as long as one may come back
            for (auto &s : seats) if (s.on && now - s.seen > kSeatGone) s = {};
            const int was = phase; tidy(now); if (phase == 1 || phase != was || members.size() != before) view(now);
        }
        for (int k = 0; k < 3; ++k) { for (const auto &m : members) if (m.seat) send(m.at, "RRL2 NOROOM " + code); std::this_thread::sleep_for(std::chrono::milliseconds(15)); } // the room closes
    }
};
std::mutex lanMutex; std::unique_ptr<LanServer> lanServer;
struct Lan { std::mutex m; std::vector<LanHost> hosts; uint32_t run = 0; } lanNow; // run: one more at each open and close: the older thread ends
std::vector<std::string> lanNets() // "192.168.1." of each private network this device is on
{
    std::vector<std::string> nets; const auto add = [&](const std::string &a) {
        unsigned p[4]{}; if (std::sscanf(a.c_str(), "%u.%u.%u.%u", p, p + 1, p + 2, p + 3) != 4 || p[0] == 127 || !lanPrivate(p[0], p[1])) return;
        const std::string n = a.substr(0, a.rfind('.') + 1); if (nets.size() < 4 && std::find(nets.begin(), nets.end(), n) == nets.end()) nets.push_back(n); };
#ifndef _WIN32
    if (ifaddrs *all = nullptr; getifaddrs(&all) == 0)
    {
        for (ifaddrs *i = all; i; i = i->ifa_next)
        {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK) || !(i->ifa_flags & IFF_UP)) continue;
            if (const std::string n = i->ifa_name; n.rfind("rmnet", 0) == 0 || n.rfind("ccmni", 0) == 0 || n.rfind("tun", 0) == 0) continue; // mobile data, a VPN
            char t[64]; inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(i->ifa_addr)->sin_addr, t, sizeof t); add(t);
        }
        freeifaddrs(all);
    }
#else
    add(localAddress());
#endif
    return nets;
}
void lanRun(uint32_t run, std::string game) // looks for rooms until lanClose
{
    Udp u; if (!u.open(0)) return;
    int64_t asked = -9999; int next = 0; std::vector<std::string> nets; static constexpr char ask[] = "RRLAN2 ASK";
    for (;;)
    {
        const int64_t now = lanMs();
        {
            const std::lock_guard<std::mutex> g(lanNow.m); if (lanNow.run != run) return;
            auto &h = lanNow.hosts; h.erase(std::remove_if(h.begin(), h.end(), [&](const LanHost &x) { return now - x.seen > 6000; }), h.end());
        }
        if (next == 0 && now - asked > 1500) { nets = lanNets(); asked = now; next = 1; }
        for (int k = 0; next && k < 64; ++k) // a few at a time: 254 at once overflow a phone's queue
        {
            for (const auto &n : nets) { uint8_t at[16]; if (Udp::resolve((n + std::to_string(next) + ":" + std::to_string(kLanPort)).c_str(), at)) u.sendTo(at, reinterpret_cast<const uint8_t *>(ask), sizeof ask - 1); }
            if (++next > 254) next = 0;
        }
        for (int k = 0; k < 64 && u.wait(k ? 0 : 40); ++k)
        {
            uint8_t b[128]; const int n = u.receive(b, sizeof b - 1); if (n <= 0 || n >= int(sizeof b)) continue;
            b[n] = 0; uint8_t from[16]; u.lastAt(from); std::string who = Udp::name(from); who.resize(who.rfind(':'));
            char g1[24] = "", c[12] = "", nm[32] = ""; int players = 0, phase = 0;
            if (std::sscanf(reinterpret_cast<const char *>(b), "RRLAN2 ROOM %23s %11s %d %d %31s", g1, c, &players, &phase, nm) != 5) continue;
            const std::lock_guard<std::mutex> g(lanNow.m); if (lanNow.run != run) return;
            auto &h = lanNow.hosts; auto it = std::find_if(h.begin(), h.end(), [&](const LanHost &x) { return x.address == who; });
            if (it == h.end()) { if (h.size() >= 5) continue; it = h.insert(h.end(), LanHost{}); }
            *it = LanHost{lanClean(nm), who, lanClean(c), std::clamp(players, 1, 8), phase, game == g1, lanMs()};
        }
    }
}
