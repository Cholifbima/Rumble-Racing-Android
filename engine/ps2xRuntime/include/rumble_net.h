// local: online packets (docs/ONLINE_PLAN.md B1). No game code and no system headers here, so the checks are built alone too
// (toolchain/test/b1/fuzz.cpp: millions of broken packets). The socket is in src/lib/rumble_net.cpp (winsock clashes with raylib).
#pragma once
#include <cmath>
#include <cstddef>
#include <atomic>
#include <chrono>
#include <mutex>
#include <cstdint>
#include <string>
#include <cstring>
#include <vector>

namespace rr_net
{
// Raise whenever a packet, or what the race does with one, changes: two games of other versions do not play together (the lobby is
// told it with the game's crc, and it is in every packet's crc). 6: up to 8 players, small car records, computer cars from one game.
constexpr uint16_t kVersion = 8;
constexpr size_t kMax = 1200; // under every network's packet size
constexpr uint8_t kMagic = 0xb7;       // a packet of a game
constexpr uint8_t kBundle = 0xb5;      // the lobby's: several packets in one, each after its length (u16)
constexpr uint8_t kRelay = 0xb6;       // to the lobby: this, the seat it is for (0xff all others), the packet: sent on in a bundle
constexpr uint8_t kRelayNow = 0xb8;    // the same, sent on at once (the clock's questions)
enum Kind : uint8_t { kCars = 1, kSync = 2 };

// Every packet: magic, version, kind << 4 | the sender's seat, seq (u16, per sender, rising), crc (u32); then its payload. The crc goes
// over the rest of the packet and over the game (crc32 of its code), the room and the race: a packet of another race fails it.
constexpr size_t kHead = 9;
struct Head { uint8_t kind = 0, from = 0; uint16_t seq = 0; };

// One car as its game has it at a step. On the wire 35 bytes (put/get below): what the correction uses of the body (place, speed, spin,
// turn) and the controls it drives with; its power-ups only when they changed, and now and then.
struct CarState
{
    uint8_t slot = 0, mode = 0;          // its place in the grid (racer+137); mode: 2, 1 or 0 as the AI block's (vehicle+34 bits 2, 4, 8)
    float steer = 0, amount = 0, top[2]{}; // vehicle+38; +3C or (mode 0) +40; +9E4, +9E8
    float pos[3]{}, speed[3]{}, spin[3]{}, rows[9]{}; // body+D0, +60, +90, rows A0 B0 C0
    bool wreck = false; float power = 1; // vehicle+1C bit 100000: on its roof; +A30: 1, counted down to 0 in a second meanwhile, then the game sets it back on the track. Left half way, it goes on with that part of its power
    bool state = false; uint8_t held[2]{0xff, 0xff}, active = 0; struct { uint8_t kind; uint16_t ticks; } skills[4]{}; // racer+134, +136, +138
    uint32_t finish = 0;                 // racer+10C, 0 while it races
    uint8_t laps = 0; uint16_t along = 0, piece = 0; // with state: how far it is: racer+F2 laps done, +FC pieces of this lap, +100 the track piece last counted (177670)
};
// A power-up used (17F500's a1 kind, a2, a3) or a hit (17FDB0's kind, a3 = ticks) by car `from`, on car `to`. n: the sender's, from 1, wrapping.
struct Event { uint8_t n = 0, hit = 0, kind = 0, a2 = 0, from = 0, to = 0; uint32_t clock = 0; int32_t a3 = 0; };
// back: the seats that were away once (they come last for the lead); cut: the sender lost the others; turns: how often it came back.
struct Cars { uint32_t clock = 0; uint8_t live = 0, back = 0, turns = 0; bool cut = false; std::vector<CarState> cars; std::vector<Event> events; }; // live: the seats the sender still races with

// kSync: the start (docs/ONLINE_PLAN.md B2). Times are microseconds of the sender's steady clock, or of seat 0's ("shared").
// kPing: a = when sent; kPong: a = the ping's a, b = when seat 0 answered; kReady: settings set, name; kStart: a = when the race's second
// step (clock 20) runs, shared, b = the seats that race; kBye: the sender leaves the race.
struct Sync { uint32_t type = 0, settings = 0; int64_t a = 0, b = 0; char name[12]{}; };
constexpr size_t kSyncSize = 36;
enum SyncType : uint32_t { kPing = 1, kPong = 2, kReady = 3, kStart = 4, kBye = 5 };

enum Why : uint8_t { kOk, kShort, kLong, kMagicBad, kVersionBad, kCrcBad, kKindBad, kFromBad, kValueBad, kOld, kWhyCount };
inline const char *whyName(Why w)
{
    static const char *const n[kWhyCount] = {"ok", "short", "long", "magic", "version", "crc", "kind", "from", "value", "old"};
    return w < kWhyCount ? n[w] : "?";
}

inline uint32_t crc32(const uint8_t *p, size_t n, uint32_t c = 0)
{
    static const auto table = [] { struct T { uint32_t v[256]; } t{}; for (uint32_t i = 0; i < 256; ++i) { uint32_t x = i; for (int k = 0; k < 8; ++k) x = x & 1 ? 0xedb88320u ^ (x >> 1) : x >> 1; t.v[i] = x; } return t; }();
    c = ~c; for (size_t i = 0; i < n; ++i) c = table.v[(c ^ p[i]) & 0xff] ^ (c >> 8); return ~c;
}
// The race's key, the crc's start: the game (both must run the same disc), the room's code, the race's number.
inline uint32_t keyOf(uint32_t game, const std::string &code, uint32_t race)
{
    uint8_t b[10]; std::memcpy(b, &game, 4); std::memcpy(b + 4, &race, 4); std::memcpy(b + 8, &kVersion, 2);
    return crc32(reinterpret_cast<const uint8_t *>(code.data()), code.size(), crc32(b, sizeof b));
}

struct Out // writes little-endian; `bad` when it does not fit
{
    uint8_t *p; size_t most, n = 0; bool bad = false;
    void u(uint32_t v, int bytes) { if (n + size_t(bytes) > most) { bad = true; return; } for (int i = 0; i < bytes; ++i) p[n++] = uint8_t(v >> (8 * i)); }
    void q(float v, float unit, int bytes) // a number in steps of 1 / unit, kept inside what the bytes hold; not a number: 0
    {
        const double top = double((1ull << (8 * bytes - 1)) - 1); double x = std::isfinite(v) ? std::nearbyint(double(v) * unit) : 0;
        x = x > top ? top : x < -top ? -top : x; u(uint32_t(int32_t(x)), bytes);
    }
};
struct In
{
    const uint8_t *p; size_t most, n = 0; bool bad = false;
    uint32_t u(int bytes) { if (n + size_t(bytes) > most) { bad = true; n = most; return 0; } uint32_t v = 0; for (int i = 0; i < bytes; ++i) v |= uint32_t(p[n++]) << (8 * i); return v; }
    float q(float unit, int bytes) { uint32_t v = u(bytes); const int s = 32 - 8 * bytes; return float(int32_t(v << s) >> s) / unit; }
};
// A turn (rows A0, B0, C0; A0 = B0 x C0) in 6 bytes: its quaternion without the largest part, which the others give back.
inline void putTurn(Out &o, const float m[9])
{
    float q[4]; // w x y z
    const float t = m[0] + m[4] + m[8];
    if (t > 0) { const float s = std::sqrt(t + 1) * 2; q[0] = s / 4; q[1] = (m[7] - m[5]) / s; q[2] = (m[2] - m[6]) / s; q[3] = (m[3] - m[1]) / s; }
    else if (m[0] > m[4] && m[0] > m[8]) { const float s = std::sqrt(std::fmax(1 + m[0] - m[4] - m[8], 1e-9f)) * 2; q[0] = (m[7] - m[5]) / s; q[1] = s / 4; q[2] = (m[1] + m[3]) / s; q[3] = (m[2] + m[6]) / s; }
    else if (m[4] > m[8]) { const float s = std::sqrt(std::fmax(1 + m[4] - m[0] - m[8], 1e-9f)) * 2; q[0] = (m[2] - m[6]) / s; q[1] = (m[1] + m[3]) / s; q[2] = s / 4; q[3] = (m[5] + m[7]) / s; }
    else { const float s = std::sqrt(std::fmax(1 + m[8] - m[0] - m[4], 1e-9f)) * 2; q[0] = (m[3] - m[1]) / s; q[1] = (m[2] + m[6]) / s; q[2] = (m[5] + m[7]) / s; q[3] = s / 4; }
    float len = 0; for (float x : q) len += x * x; len = std::sqrt(len); if (!(len > 1e-6f) || !std::isfinite(len)) { q[0] = len = 1; q[1] = q[2] = q[3] = 0; }
    int big = 0; for (int i = 1; i < 4; ++i) if (std::fabs(q[i]) > std::fabs(q[big])) big = i;
    uint64_t bits = uint64_t(big); const float sign = q[big] < 0 ? -1.f : 1.f;
    for (int i = 0; i < 4; ++i) if (i != big) { float x = sign * q[i] / len / 0.70710678f; x = x > 1 ? 1 : x < -1 ? -1 : x; bits = bits << 15 | uint64_t(std::lround(x * 16383) + 16383); }
    o.u(uint32_t(bits), 4); o.u(uint32_t(bits >> 32), 2);
}
inline void getTurn(In &n, float m[9])
{
    uint64_t bits = n.u(4); bits |= uint64_t(n.u(2)) << 32; const int big = int(bits >> 45 & 3); float q[4]{}, sum = 0;
    for (int i = 3, s = 0; i >= 0; --i) if (i != big) { q[i] = float(int(bits >> s & 0x7fff) - 16383) / 16383 * 0.70710678f; q[i] = q[i] > 0.70710678f ? 0.70710678f : q[i]; sum += q[i] * q[i]; s += 15; }
    q[big] = std::sqrt(std::fmax(0.f, 1 - sum)); float len = std::sqrt(std::fmax(sum + q[big] * q[big], 1e-9f)); for (float &x : q) x /= len;
    const float w = q[0], x = q[1], y = q[2], z = q[3];
    m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y - w * z); m[2] = 2 * (x * z + w * y); m[3] = 2 * (x * y + w * z); m[4] = 1 - 2 * (x * x + z * z); m[5] = 2 * (y * z - w * x);
    m[6] = 2 * (x * z - w * y); m[7] = 2 * (y * z + w * x); m[8] = 1 - 2 * (x * x + y * y);
}
inline void putCar(Out &o, const CarState &c)
{
    const uint32_t power = c.power >= 1 ? 127u : c.power > 0 ? uint32_t(c.power * 127) : 0u; const bool hurt = c.wreck || power < 127;
    o.u((c.slot & 7u) | (c.mode & 3u) << 3 | (c.state ? 32u : 0u) | (c.state && c.finish ? 64u : 0u) | (hurt ? 128u : 0u), 1); if (hurt) o.u(power | (c.wreck ? 128u : 0u), 1);
    o.q(c.steer, 127, 1); o.q(c.amount, 2048, 2); for (float v : c.top) o.q(v, 256, 2);
    for (float v : c.pos) o.q(v, 512, 3); for (float v : c.speed) o.q(v, 256, 2); for (float v : c.spin) o.q(v, 512, 2); putTurn(o, c.rows);
    if (!c.state) return;
    o.u(c.held[0], 1); o.u(c.held[1], 1); const uint8_t n = c.active > 4 ? 4 : c.active; o.u(n, 1);
    for (int i = 0; i < n; ++i) { o.u(c.skills[i].kind, 1); o.u(c.skills[i].ticks, 2); }
    if (c.finish) o.u(c.finish, 4);
    o.u(c.laps, 1); o.u(c.along, 2); o.u(c.piece, 2);
}
inline bool getCar(In &n, CarState &c)
{
    const uint32_t f = n.u(1); c = {}; c.slot = f & 7; c.mode = f >> 3 & 3; c.state = f & 32; if (c.mode == 3 || (f & 64 && !c.state)) return false;
    if (f & 128) { const uint32_t w = n.u(1); if (w == 127) return false; c.wreck = w & 128; c.power = float(w & 127) / 127; }
    c.steer = n.q(127, 1); c.amount = n.q(2048, 2); for (float &v : c.top) v = n.q(256, 2);
    for (float &v : c.pos) v = n.q(512, 3); for (float &v : c.speed) v = n.q(256, 2); for (float &v : c.spin) v = n.q(512, 2); getTurn(n, c.rows);
    if (c.state)
    {
        for (uint8_t &h : c.held) { h = uint8_t(n.u(1)); if (h != 0xff && h >= 12) return false; }
        c.active = uint8_t(n.u(1)); if (c.active > 4) return false;
        for (int i = 0; i < c.active; ++i) { c.skills[i].kind = uint8_t(n.u(1)); c.skills[i].ticks = uint16_t(n.u(2)); if (c.skills[i].kind >= 12) return false; }
        if (f & 64) { c.finish = n.u(4); if (!c.finish || c.finish >= 1u << 30) return false; }
        c.laps = uint8_t(n.u(1)); c.along = uint16_t(n.u(2)); c.piece = uint16_t(n.u(2)); if (c.laps > 100) return false;
    }
    return !n.bad;
}

// Writes a packet to out (kMax bytes); its length, 0 if the payload is too big.
inline size_t seal(uint8_t *out, Kind kind, size_t payload, uint8_t from, uint32_t key, uint16_t seq) // the payload is at out + kHead
{
    if (kHead + payload > kMax) return 0;
    out[0] = kMagic; out[1] = uint8_t(kVersion); out[2] = uint8_t(kind << 4 | (from & 7)); std::memcpy(out + 3, &seq, 2);
    const uint32_t c = crc32(out + kHead, payload, crc32(out, 5, key)); std::memcpy(out + 5, &c, 4); return kHead + payload;
}
inline size_t make(uint8_t *out, const Cars &v, uint8_t from, uint32_t key, uint16_t seq)
{
    Out o{out + kHead, kMax - kHead}; const size_t cars = v.cars.size() > 8 ? 8 : v.cars.size(), events = v.events.size() > 15 ? 15 : v.events.size();
    o.u(v.clock / 20, 3); o.u(v.live, 1); o.u(v.back, 1); o.u((v.turns & 127u) | (v.cut ? 128u : 0u), 1); o.u(uint32_t(cars | events << 4), 1);
    for (size_t i = 0; i < cars; ++i) putCar(o, v.cars[i]);
    for (size_t i = 0; i < events; ++i)
    {
        const Event &e = v.events[i]; const uint32_t age = (v.clock - e.clock) / 20; // how many steps ago
        o.u(e.n, 1); o.u((e.kind & 15u) | (e.hit ? 16u : 0u), 1); o.u((e.from & 7u) | (e.to & 7u) << 4, 1); o.u(e.a2, 1); o.u(age > 65535 ? 65535 : age, 2); o.u(uint32_t(e.a3), 4);
    }
    return o.bad ? 0 : seal(out, kCars, o.n, from, key, seq);
}
inline size_t make(uint8_t *out, const Sync &y, uint8_t from, uint32_t key, uint16_t seq)
{
    uint8_t *p = out + kHead; std::memcpy(p, &y.type, 4); std::memcpy(p + 4, &y.settings, 4); std::memcpy(p + 8, &y.a, 8); std::memcpy(p + 16, &y.b, 8); std::memcpy(p + 24, y.name, 12);
    return seal(out, kSync, kSyncSize, from, key, seq);
}
// Whether a packet that came may be used, and what it says. Everything but the order of seq (the caller keeps that per sender).
inline Why check(const uint8_t *p, size_t n, uint32_t key, Head &h, Cars &cars, Sync &sync)
{
    if (n < kHead + 1) return kShort;
    if (n > kMax) return kLong;
    if (p[0] != kMagic) return kMagicBad;
    if (p[1] != uint8_t(kVersion)) return kVersionBad;
    uint32_t c; std::memcpy(&c, p + 5, 4); if (crc32(p + kHead, n - kHead, crc32(p, 5, key)) != c) return kCrcBad;
    h.kind = p[2] >> 4; h.from = p[2] & 15; std::memcpy(&h.seq, p + 3, 2); if (h.from >= 8) return kFromBad;
    if (h.kind == kSync)
    {
        if (n != kHead + kSyncSize) return kValueBad;
        const uint8_t *q = p + kHead; std::memcpy(&sync.type, q, 4); std::memcpy(&sync.settings, q + 4, 4); std::memcpy(&sync.a, q + 8, 8); std::memcpy(&sync.b, q + 16, 8); std::memcpy(sync.name, q + 24, 12); sync.name[11] = 0;
        for (char &x : sync.name) if (x && (x < 33 || x > 126)) x = '?';
        return sync.type >= kPing && sync.type <= kBye && sync.a >= 0 && sync.b >= 0 ? kOk : kValueBad;
    }
    if (h.kind != kCars) return kKindBad;
    In i{p + kHead, n - kHead}; cars = {}; cars.clock = i.u(3) * 20; cars.live = uint8_t(i.u(1)); cars.back = uint8_t(i.u(1)); { const uint32_t t = i.u(1); cars.turns = uint8_t(t & 127); cars.cut = t & 128; } const uint32_t k = i.u(1); const size_t many = k & 15, events = k >> 4;
    if (many > 8) return kValueBad;
    cars.cars.resize(many); for (CarState &x : cars.cars) if (!getCar(i, x)) return kValueBad;
    cars.events.resize(events);
    for (Event &e : cars.events)
    {
        e.n = uint8_t(i.u(1)); const uint32_t a = i.u(1), b = i.u(1); e.kind = a & 15; e.hit = a >> 4 & 1; e.from = b & 7; e.to = b >> 4 & 7; e.a2 = uint8_t(i.u(1));
        const uint32_t age = i.u(2) * 20; e.clock = cars.clock > age ? cars.clock - age : 0; e.a3 = int32_t(i.u(4)); if (!e.n || e.kind >= 12 || a & 0xe0 || b & 0x88) return kValueBad;
    }
    return i.bad || i.n != i.most ? kValueBad : kOk;
}

// UDP, never waits (src/lib/rumble_net.cpp).
std::string localAddress(); // this machine's IPv4 on the local network (Wi-Fi first), or "" (rumble_net.cpp)
// The Online page (its thread) asks for an online race now, from the menus, without a restart: the config's lines (as online.cfg)
// are taken by the game's thread at its next front-end cycle (rumble_touch.inl armOnline).
void requestOnline(const std::string &config);
int roomTrack(const std::string &lobby, const std::string &code);
// The room before a race (server/lobby RRL2): a thread talks to the lobby; the Online pages read party().
struct PartyMember { int seat = 0, car = 31; bool ready = false; std::string name; };
struct PartyView
{
    int state = 0; // 0 asking, 1 in the room, -1 no such room, -2 full (or started), -3 another app or game data, -4 the server does not answer
    int phase = 0, left = 0, track = 1, bots = 6, laps = 3, seat = 0; uint32_t race = 0; bool quick = false; std::vector<PartyMember> members; std::string code; // quick: a quickplay room (left: its start minute while waiting); // bots: computer cars (0-6, the host sets them)
};
void partyOpen(const std::string &lobby, const std::string &code, bool host, uint32_t game, const std::string &name, int track);
void partyPick(int car, bool ready, int track = -1); // car: a driver + 36 x its class (0 Rookie, 1 Pro, 2 Elite); track: the host's, -1 kept
// The room's cars and track picked on the game's own screens (1200 cars, 1300 tracks): android_front.inl / the test asks for it,
// rumble_touch.inl walks the front end there, holds the screen when a pick is made and says what was picked.
struct NativePick
{
    std::atomic<int> want{0};   // 0 off, 1 the host (car, then track), 2 another (the car only)
    std::atomic<int> stage{0};  // 0 off, 1 on the way, 2 at the cars, 3 at the tracks, 4 picked (held there; a new pick changes it)
    std::atomic<int> car{-1}, track{-1}, serial{0}; // serial: one more at each pick
    std::atomic<int> leave{0}; // 1: out of the room on its screens: the game backs out to the menus
};
inline NativePick pick;
void partyGo();
// LAN rooms (rumble_lan.inl): the phone that makes one is its lobby, on kLanPort, and speaks as server/lobby does: partyOpen at
// "127.0.0.1:47110", the others at the host's address. The one who looks asks every address of its own networks (254 each), as
// broadcasts are often dropped by phones and access points.
inline constexpr int kLanPort = 47110;
struct LanHost { std::string name, address, code; int players = 1, phase = 0; bool same = true; int64_t seen = 0; }; // same: the same game and version
inline std::atomic<bool> lanRoom{false}; // the room now open is a LAN one
bool lanServe(uint32_t game, const std::string &code); // false: the port is taken. partyClose ends it
void lanServeStop();
void lanFind(uint32_t game);
std::vector<LanHost> lanHosts();
void lanClose(); // stops looking
// Quickplay: partyOpen with the code "QUICK" (the lobby gives a room); ready while waiting; the account (trophies); the winner as seen here
void partyReady(bool ready);
void partyAuth(const std::string &token);
void partyWon(const std::string &name); // the winner's name, "-" a computer car
void partyBots(int bots); // the host: how many computer cars (0-6)
void partyLaps(int laps); // the host: laps (1-9)
void partyClose(); // leaves the room
void partyBack(); // after the race, at the menus again: the room waits again once everyone is (RRL2 BACK)
// The online race's names by grid slot (rumble_touch.inl fills them while racing; the results read them), and whether the race
// that ends is an online one: then its results lead straight back to the room (afterOnline), none of the game's own screens after.
inline std::mutex raceNamesMutex; inline std::string raceNames[8];
inline std::atomic<bool> afterOnline{false}, backToRoom{false};
// In a race: how long the other has been silent (ms, 0 when its packets come), for the weak-line sign; autoQuit 1: this phone lost the
// internet (the lobby silent too): the touch layer pauses the race and quits it (2: paused, quitting)
inline std::atomic<int> silentMs{0}, autoQuit{0};
// Away for a while (2026-12-19): cutLeft: seconds this game may still come back to the others, 0 when with them; returnedAt: when it did
// (ms of the steady clock), for the dark moment in which the cars are put in place; raceAway: grid slots whose player is away (bits).
inline std::atomic<int> cutLeft{0}; inline std::atomic<int64_t> returnedAt{0}; inline std::atomic<unsigned> raceAway{0};
inline int64_t steadyMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
// raceBroken: this race lost the other for good (not counted); resultDue: the winner not yet told to the lobby (partyWon)
inline std::atomic<bool> raceBroken{false}, resultDue{false};
PartyView party();
// The race the room ended in, as onlineConfig's text: the track, everyone's car (a row of the game's car table at 1EAC80, 28 bytes
// each: +0 the name, +4 the class, +6 the id; the grid's +6 is the id x 3, found 2026-12-17) and the names. ram: for the ids.
std::string raceConfig(const PartyView &v, const std::string &lobby, const std::string &myName, const uint8_t *ram);
// The waiting line before GO (rumble_net.inl sets it, the window draws it): empty when there is none.
void setWaiting(const std::string &text);
std::string waiting(); // the host's track of that room (asks the lobby, up to 2 s), -1 no room, -2 no answer
extern std::atomic<int> pingMs;     // there and back to the other, newest, in ms; -1: no online race, -2: this phone has lost the others, -3: nobody else is there now (shown by the overlay)
extern std::atomic<bool> relayed;  // the race goes through the lobby
// Nametags: where the cars are on the PS2's picture (GS coordinates, 2048 its middle), put by the game's thread each camera update,
// drawn over the picture by the window (android_overlay.inl). kind 1 a player (name), 2 a computer car.
struct Tag { float x, y, depth; uint8_t kind; char name[20]; };
void putTags(const Tag *tags, int n);
int takeTags(Tag *out, int most); // the newest put
std::string takeOnlineRequest();
void setEnv(const std::string &key, const std::string &value); // "" unsets
// What online.cfg holds for one online race. The players by seat (seat 0 the host, last on the grid; who: our seat), then the computer cars
// in front of them, as many as fit in 8. With a lobby and a room code: over the internet (D1); else hostAddress (Wi-Fi, two players).
struct GridPlayer { int seat = 0, car = 31, model = 93, cls = 0; std::string name; }; // car: the car table's row (grid +2); model: its id x 3 + class (+6); cls: +3
std::string onlineConfig(const std::vector<GridPlayer> &players, int who, int bots, int track, const std::string &hostAddress, const std::string &lobby, const std::string &code, uint32_t race);
std::string onlineConfig(bool host, const std::string &hostAddress, int track, const std::string &lobby = "", const std::string &code = ""); // two players, the cars of always

class Udp
{
public:
    ~Udp();
    bool open(uint16_t port);              // on every address of this machine
    bool peer(const char *hostAndPort);    // where send goes: "192.168.1.5:7777"
    bool send(const uint8_t *p, size_t n);
    bool again(uint16_t port = 0);                          // a new socket in place of this one (the phone changed its network); not on Windows
    int receive(uint8_t *p, size_t n);     // a packet's length (0: an empty one), -1: none waiting, -2: broken
    bool wait(int ms);                     // until a packet waits, at most ms; whether one does
    bool hasPeer() const { return aimed; }
    std::string answerLast();              // send to where the last packet came from (PS2_NET_PEER unset); that address
    static bool resolve(const char *hostAndPort, uint8_t out[16]); // "name or ip:port" to an address (D1: the lobby may be a name)
    bool sendTo(const uint8_t at[16], const uint8_t *p, size_t n);
    bool lastFrom(const uint8_t at[16]) const; // whether the last packet came from there (receiving thread)
    void lastAt(uint8_t out[16]) const { std::memcpy(out, last, sizeof last); } // where the last packet came from (receiving thread)
    static std::string name(const uint8_t at[16]); // "ip:port"
private:
    intptr_t s = -1; uint8_t to[16]{}, last[16]{}; std::atomic<bool> aimed{false}; mutable std::mutex aim; // aim: `to` may change on the receiving thread (D1)
};
} // namespace rr_net
