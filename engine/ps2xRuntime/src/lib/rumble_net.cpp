// local: the UDP socket of include/rumble_net.h (docs/ONLINE_PLAN.md B1). Alone in this file: winsock clashes with raylib's names.
#include "rumble_net.h"
#include <array>
#include <cstdlib>
#include <string>
#include <thread>
#include <memory>
#include <chrono>
#include <algorithm>
#include <cctype>
#include <vector>
#include <utility>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
using Socket = SOCKET;
static bool wouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
static void shut(Socket s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <ifaddrs.h>
#include <net/if.h>
using Socket = int;
static constexpr Socket INVALID_SOCKET = -1;
static bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK; }
static void shut(Socket s) { close(s); }
#endif

namespace rr_net
{
static_assert(sizeof(sockaddr_in) <= 16, "address");
Udp::~Udp() { if (s != -1) shut(Socket(s)); }

bool Udp::open(uint16_t port)
{
#ifdef _WIN32
    static const bool started = [] { WSADATA w; return WSAStartup(MAKEWORD(2, 2), &w) == 0; }(); if (!started) return false;
#endif
    const Socket k = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); if (k == INVALID_SOCKET) return false;
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_ANY);
#ifndef _WIN32
    { const int one = 1; setsockopt(k, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); } // again() binds a new socket on the same port before the old one goes
#endif
    if (bind(k, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) { shut(k); return false; }
#ifdef _WIN32
    u_long one = 1; ioctlsocket(k, FIONBIO, &one);
    // Windows tells a later receive that an earlier send found no one listening: not wanted (the other game may not be up yet).
    BOOL no = FALSE; DWORD got = 0; WSAIoctl(k, _WSAIOW(IOC_VENDOR, 12), &no, sizeof no, nullptr, 0, &got, nullptr, nullptr);
#else
    fcntl(k, F_SETFL, fcntl(k, F_GETFL, 0) | O_NONBLOCK);
#endif
    s = intptr_t(k); return true;
}

// Put under the same number at once (dup2), so the other thread may go on sending meanwhile.
bool Udp::again(uint16_t port)
{
#ifdef _WIN32
    return false;
#else
    if (s == -1) return false;
    Udp fresh; if (!(port && fresh.open(port)) && !fresh.open(0)) return false; // the same port first: a game on the same Wi-Fi aims at it
    return dup2(int(fresh.s), int(s)) >= 0;
#endif
}
bool Udp::resolve(const char *hostAndPort, uint8_t out[16])
{
    const std::string v = hostAndPort ? hostAndPort : ""; const size_t c = v.rfind(':'); if (c == std::string::npos) return false;
    addrinfo want{}, *got = nullptr; want.ai_family = AF_INET; want.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(v.substr(0, c).c_str(), v.substr(c + 1).c_str(), &want, &got) != 0 || !got) return false;
    std::memcpy(out, got->ai_addr, sizeof(sockaddr_in)); freeaddrinfo(got); return true;
}
bool Udp::peer(const char *hostAndPort)
{
    uint8_t a[16]{}; if (!resolve(hostAndPort, a)) return false;
    const std::lock_guard<std::mutex> g(aim); std::memcpy(to, a, sizeof to); aimed = true; return true;
}
bool Udp::sendTo(const uint8_t at[16], const uint8_t *p, size_t n)
{
    if (s == -1) return false;
    return sendto(Socket(s), reinterpret_cast<const char *>(p), int(n), 0, reinterpret_cast<const sockaddr *>(at), sizeof(sockaddr_in)) == int(n);
}
bool Udp::lastFrom(const uint8_t at[16]) const
{
    sockaddr_in a, b; std::memcpy(&a, last, sizeof a); std::memcpy(&b, at, sizeof b);
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}
std::string Udp::name(const uint8_t at[16])
{
    sockaddr_in a; std::memcpy(&a, at, sizeof a); char n[64] = "?"; inet_ntop(AF_INET, &a.sin_addr, n, sizeof n);
    return std::string(n) + ":" + std::to_string(ntohs(a.sin_port));
}

bool Udp::send(const uint8_t *p, size_t n)
{
    if (s == -1 || !aimed) return false;
    uint8_t at[16]; { const std::lock_guard<std::mutex> g(aim); std::memcpy(at, to, sizeof at); }
    return sendto(Socket(s), reinterpret_cast<const char *>(p), int(n), 0, reinterpret_cast<const sockaddr *>(at), sizeof(sockaddr_in)) == int(n);
}

bool Udp::wait(int ms)
{
    if (s == -1) return false;
    fd_set r; FD_ZERO(&r); FD_SET(Socket(s), &r); timeval t{ms / 1000, (ms % 1000) * 1000};
    return select(int(s) + 1, &r, nullptr, nullptr, &t) > 0;
}

std::string Udp::answerLast() // the receiving thread calls it once, before anything is sent: no lock
{
    { const std::lock_guard<std::mutex> g(aim); std::memcpy(to, last, sizeof(sockaddr_in)); aimed = true; }
    return name(last);
}

int Udp::receive(uint8_t *p, size_t n)
{
    if (s == -1) return -2;
    sockaddr_in from{}; socklen_t size = sizeof from;
    const int r = int(recvfrom(Socket(s), reinterpret_cast<char *>(p), int(n), 0, reinterpret_cast<sockaddr *>(&from), &size));
    if (r >= 0) { std::memcpy(last, &from, sizeof from); return r; }
#ifdef _WIN32
    if (WSAGetLastError() == WSAEMSGSIZE) return int(n) + 1; // longer than wanted: cut off, said as too long
#endif
    return wouldBlock() ? -1 : -2;
}
std::string localAddress()
{
#ifdef _WIN32
    // the address a packet to the internet would leave from: a UDP socket "connected" sends nothing (after Udp::open started sockets)
    const SOCKET k = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); if (k == INVALID_SOCKET) return "";
    sockaddr_in to{}; to.sin_family = AF_INET; to.sin_port = htons(53); inet_pton(AF_INET, "8.8.8.8", &to.sin_addr);
    sockaddr_in me{}; int size = sizeof me; std::string r;
    if (connect(k, reinterpret_cast<sockaddr *>(&to), sizeof to) == 0 && getsockname(k, reinterpret_cast<sockaddr *>(&me), &size) == 0)
        { char n[64] = ""; inet_ntop(AF_INET, &me.sin_addr, n, sizeof n); r = n; }
    closesocket(k); return r;
#else
    ifaddrs *all = nullptr; if (getifaddrs(&all) != 0) return "";
    std::string best, any;
    for (ifaddrs *i = all; i; i = i->ifa_next)
    {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK) || !(i->ifa_flags & IFF_UP)) continue;
        char name[64]; inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(i->ifa_addr)->sin_addr, name, sizeof name);
        if (std::string(i->ifa_name).rfind("wlan", 0) == 0 && best.empty()) best = name; else if (any.empty()) any = name;
    }
    freeifaddrs(all); return best.empty() ? any : best;
#endif
}

// One online race (docs/ONLINE_PLAN.md): the settings two-phone tests used (PROGRESS 58), as lines of online.cfg, which main.cpp reads
// once at the next start and deletes. The grid is fixed for now (8 drivers; the host is slot 7, Thor, the other slot 6): choosing cars
// needs the grid sent before the race. Fixed steps are set only at a start, so the race needs one.
std::atomic<int> pingMs{-1}; std::atomic<bool> relayed{false};
static std::mutex tagMutex; static Tag tagsNow[8]; static int tagsN = 0;
static std::chrono::steady_clock::time_point tagsAt;
void putTags(const Tag *tags, int n) { const std::lock_guard<std::mutex> g(tagMutex); tagsAt = std::chrono::steady_clock::now(); tagsN = tags ? (std::max)(0, (std::min)(n, 8)) : 0; if (tagsN) std::memcpy(tagsNow, tags, sizeof(Tag) * size_t(tagsN)); }
int takeTags(Tag *out, int most) { const std::lock_guard<std::mutex> g(tagMutex); if (std::chrono::steady_clock::now() - tagsAt > std::chrono::milliseconds(300)) return 0; // none made lately: the race is over (menus kept the last ones, 2026-12-17)
    const int n = (std::min)(most, tagsN); std::memcpy(out, tagsNow, sizeof(Tag) * size_t(n)); return n; }
namespace
{
#include "rumble_lan.inl"
}
static std::string lanGame(uint32_t game) { char t[24]; std::snprintf(t, sizeof t, "%08x-%u", game, unsigned(kVersion)); return t; }
bool lanServe(uint32_t game, const std::string &code)
{
    const std::lock_guard<std::mutex> g(lanMutex); lanServer.reset(); lanServer = std::make_unique<LanServer>();
    if (lanServer->start(lanGame(game), code)) return true;
    lanServer.reset(); return false;
}
void lanServeStop() { const std::lock_guard<std::mutex> g(lanMutex); lanServer.reset(); }
void lanFind(uint32_t game) { uint32_t run; { const std::lock_guard<std::mutex> g(lanNow.m); run = ++lanNow.run; lanNow.hosts.clear(); } std::thread(lanRun, run, lanGame(game)).detach(); }
std::vector<LanHost> lanHosts() { const std::lock_guard<std::mutex> g(lanNow.m); return lanNow.hosts; }
void lanClose() { const std::lock_guard<std::mutex> g(lanNow.m); ++lanNow.run; lanNow.hosts.clear(); }

int roomTrack(const std::string &lobby, const std::string &code)
{
    Udp u; uint8_t at[16]; if (!u.open(0) || !Udp::resolve(lobby.c_str(), at)) return -2;
    const std::string q = "RRL1 INFO " + code;
    for (int tries = 0; tries < 4; ++tries)
    {
        u.sendTo(at, reinterpret_cast<const uint8_t *>(q.data()), q.size());
        for (int k = 0; k < 10 && u.wait(50); ++k)
        {
            uint8_t b[64]; const int n = u.receive(b, sizeof b - 1); if (n <= 0) continue; b[n] = 0;
            const char *t = reinterpret_cast<const char *>(b); int track = 0;
            if (!std::strncmp(t, "RRL1 NOROOM", 11)) return -1;
            if (std::sscanf(t, "RRL1 ROOM %d", &track) == 1) return track;
        }
    }
    return -2;
}
static std::mutex waitMutex; static std::string waitText;
void setWaiting(const std::string &text) { const std::lock_guard<std::mutex> g(waitMutex); waitText = text; }
std::string waiting() { const std::lock_guard<std::mutex> g(waitMutex); return waitText; }

namespace
{
struct Party
{
    std::mutex lock; PartyView view; std::thread thread; std::atomic<bool> stop{false};
    std::string lobby, code, name; bool host = false; uint32_t game = 0; int track = 1, bots = 6, laps = 3, car = 31, pickTrack = -1; bool ready = false, go = false, picked = false, back = false;
    bool quick = false; std::string token, won; int readyAsk = -1, wonLeft = 0; // quick: a quick room (code QUICK until the lobby gives one); token: the account
    ~Party() { end(); }
    void end() { stop = true; if (thread.joinable()) thread.join(); }
    void run()
    {
        Udp u; uint8_t at[16]; if (!u.open(0) || !Udp::resolve(lobby.c_str(), at)) { const std::lock_guard<std::mutex> g(lock); view.state = -4; return; }
        auto sendLine = [&](const std::string &t) { u.sendTo(at, reinterpret_cast<const uint8_t *>(t.data()), t.size()); };
        char gameHex[16]; std::snprintf(gameHex, sizeof gameHex, "%08x-%u", game, kVersion); // the version too: only games alike meet
        auto lastSend = std::chrono::steady_clock::now() - std::chrono::seconds(2), lastHeard = std::chrono::steady_clock::now(), lastQuick = lastSend, lastAuth = lastSend - std::chrono::seconds(20), lastWon = lastSend;
        while (!stop)
        {
            const auto now = std::chrono::steady_clock::now(); bool goNow, pickNow; int c, pickTrack; bool r;
            { const std::lock_guard<std::mutex> g(lock); goNow = std::exchange(go, false); pickNow = std::exchange(picked, false); c = car; r = ready; pickTrack = this->pickTrack; }
            if (now - lastSend > std::chrono::seconds(1)) { lastSend = now; bool b; { const std::lock_guard<std::mutex> g(lock); b = back && view.phase == 2; if (view.phase != 2) back = false; } if (b) sendLine("RRL2 BACK " + code); int nb, nl; { const std::lock_guard<std::mutex> g(lock); nb = bots; nl = laps; } if (!(quick && code == "QUICK")) sendLine(host ? "RRL2 HOST " + code + " " + gameHex + " " + name + " " + std::to_string(track) + " " + std::to_string(nb) + " " + std::to_string(nl) : "RRL2 JOIN " + code + " " + gameHex + " " + name); }
            if (goNow) sendLine("RRL2 GO " + code);
            {
                std::string tk, wn, cd; int ra; bool q, send = false;
                { const std::lock_guard<std::mutex> g(lock); q = quick && code == "QUICK"; cd = code; tk = token; ra = std::exchange(readyAsk, -1); if (wonLeft > 0 && now - lastWon > std::chrono::seconds(1)) { lastWon = now; --wonLeft; wn = won; } send = !tk.empty() && !q && now - lastAuth > std::chrono::seconds(10); }
                if (q && now - lastQuick > std::chrono::seconds(1)) { lastQuick = now; sendLine("RRL2 QUICK QUICK " + std::string(gameHex) + " " + name); }
                if (send) { lastAuth = now; sendLine("RRL2 AUTH " + cd + " " + tk); }
                if (ra >= 0 && !q) sendLine("RRL2 READY " + cd + (ra ? " 1" : " 0"));
                if (!wn.empty() && !q) sendLine("RRL2 WON " + cd + " " + wn);
            }
            if (pickNow) sendLine("RRL2 PICK " + code + " " + std::to_string(c) + " " + (r ? "1" : "0") + (pickTrack >= 0 ? " " + std::to_string(pickTrack) : ""));
            if (now - lastHeard > std::chrono::seconds(5)) { const std::lock_guard<std::mutex> g(lock); if (view.state >= 0) view.state = -4; }
            if (!u.wait(100)) continue;
            uint8_t b[900]; const int n = u.receive(b, sizeof b - 1); if (n <= 0 || !u.lastFrom(at)) continue; b[n] = 0;
            const std::string t(reinterpret_cast<const char *>(b)); lastHeard = now;
            PartyView v; v.code = code;
            if (t.rfind("RRL2 NOROOM", 0) == 0) v.state = -1;
            else if (t.rfind("RRL2 FULL", 0) == 0) v.state = -2;
            else if (t.rfind("RRL2 MISMATCH", 0) == 0) v.state = -3;
            else if (t.rfind("RRL2 ROOM ", 0) == 0)
            {
                char c4[16]; int count = 0, used = 0;
                if (std::sscanf(t.c_str(), "RRL2 ROOM %15s %d %d %d %d %d %d %d%n", c4, &v.phase, &v.left, &v.track, &v.bots, &v.laps, &v.seat, &count, &used) < 8) continue;
                { const std::lock_guard<std::mutex> g(lock); if (quick && code == "QUICK") { code = c4; lastAuth = now - std::chrono::seconds(20); } if (code != c4) continue; v.code = code; v.quick = quick; }
                const char *p = t.c_str() + used;
                for (int i = 0; i < count && i < 8; ++i)
                {
                    PartyMember m; int rd = 0, k = 0; char nm[16] = "";
                    if (std::sscanf(p, " %d,%d,%d,%15[^ ]%n", &m.seat, &m.car, &rd, nm, &k) < 4) break;
                    m.ready = rd != 0; m.name = nm; v.members.push_back(m); p += k;
                }
                { unsigned race = 0; if (std::sscanf(p, " r%u", &race) == 1) v.race = race; }
                v.state = 1;
            }
            else continue;
            const std::lock_guard<std::mutex> g(lock); view = v;
        }
        if (!host || true) sendLine("RRL2 LEAVE " + code);
    }
};
std::unique_ptr<Party> partyNow; std::mutex partyMutex;
}
void partyOpen(const std::string &lobby, const std::string &code, bool host, uint32_t game, const std::string &name, int track)
{
    const std::lock_guard<std::mutex> g(partyMutex);
    partyNow.reset(); partyNow = std::make_unique<Party>();
    auto &p = *partyNow; p.lobby = lobby; p.code = code; p.host = host && code != "QUICK"; p.quick = code == "QUICK"; p.game = game; p.track = track;
    for (const char c : name) p.name += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '.') ? c : '_';
    if (p.name.empty()) p.name = "Player";
    p.view.code = code; p.view.quick = p.quick; p.thread = std::thread([&p] { p.run(); });
}
void partyPick(int car, bool ready, int track) { const std::lock_guard<std::mutex> g(partyMutex); if (partyNow) { const std::lock_guard<std::mutex> h(partyNow->lock); partyNow->car = car; partyNow->ready = ready; partyNow->pickTrack = track; partyNow->picked = true; } }
void partyAuth(const std::string &token) { const std::lock_guard<std::mutex> g(partyMutex); if (partyNow) { const std::lock_guard<std::mutex> h(partyNow->lock); partyNow->token = token; } }
void partyReady(bool ready) { const std::lock_guard<std::mutex> g(partyMutex); if (partyNow) { const std::lock_guard<std::mutex> h(partyNow->lock); partyNow->readyAsk = ready ? 1 : 0; } }
void partyWon(const std::string &name) { const std::lock_guard<std::mutex> g(partyMutex); if (partyNow) { const std::lock_guard<std::mutex> h(partyNow->lock); partyNow->won = name; partyNow->wonLeft = 3; } }
void partyBack() { const std::lock_guard<std::mutex> g(partyMutex); if (partyNow) { const std::lock_guard<std::mutex> h(partyNow->lock); partyNow->back = true; } }
void partyLaps(int laps) { const std::lock_guard<std::mutex> g(partyMutex); if (partyNow) { const std::lock_guard<std::mutex> h(partyNow->lock); partyNow->laps = std::clamp(laps, 1, 9); } }
void partyBots(int bots) { const std::lock_guard<std::mutex> g(partyMutex); if (partyNow) { const std::lock_guard<std::mutex> h(partyNow->lock); partyNow->bots = std::clamp(bots, 0, 6); } }
void partyGo() { const std::lock_guard<std::mutex> g(partyMutex); if (partyNow) { const std::lock_guard<std::mutex> h(partyNow->lock); partyNow->go = true; } }
void partyClose() { { const std::lock_guard<std::mutex> g(partyMutex); partyNow.reset(); } lanServeStop(); }
PartyView party() { const std::lock_guard<std::mutex> g(partyMutex); if (!partyNow) return {}; const std::lock_guard<std::mutex> h(partyNow->lock); return partyNow->view; }

std::string raceConfig(const PartyView &v, const std::string &lobby, const std::string &myName, const uint8_t *ram)
{
    // the model: the car's id x 3 + its class (the _A, _B, _C files of a car are its Rookie, Pro and Elite looks)
    const auto model = [ram](int car) { const int row = car % 36, id = ram ? ram[0x1eac80 + row * 28 + 6] : row; return (id < 36 ? id : row) * 3 + car / 36; };
    std::vector<GridPlayer> all; for (const auto &m : v.members) all.push_back({m.seat, m.car % 36, model(m.car), m.car / 36, m.name}); // a car: a driver + 36 x its class
    return onlineConfig(all, v.seat, v.bots, v.track, "", lobby, v.code, v.race) + "PS2_NET_LAPS=" + std::to_string(std::clamp(std::getenv("PS2_TEST_LAPS") ? std::atoi(std::getenv("PS2_TEST_LAPS")) : v.laps, 1, 9)) + "\nPS2_NET_NAME=" + (myName.empty() ? std::string("Player") : myName) + "\n" + (lanRoom ? "PS2_NET_RELAY=1\n" : "");
}

static std::mutex onlineMutex; static std::string onlineAsked;
void requestOnline(const std::string &config) { const std::lock_guard<std::mutex> g(onlineMutex); onlineAsked = config; }
std::string takeOnlineRequest() { const std::lock_guard<std::mutex> g(onlineMutex); std::string c; c.swap(onlineAsked); return c; }
void setEnv(const std::string &key, const std::string &value)
{
#ifdef _WIN32
    _putenv_s(key.c_str(), value.c_str());
#else
    if (value.empty()) unsetenv(key.c_str()); else setenv(key.c_str(), value.c_str(), 1);
#endif
}
std::string onlineConfig(const std::vector<GridPlayer> &given, int who, int bots, int track, const std::string &hostAddress, const std::string &lobby, const std::string &code, uint32_t race)
{
    // The grid, 8 bytes a car: +0 how many race (the first only), +1 who drives (0 the player, ff a computer car; each game its own), +2 the
    // driver, +3 the class, +4 a number of its own, +6 the model, +7. The computer cars are the first of these, the players behind them.
    static constexpr uint8_t computer[6][8] = {{0, 0xff, 6, 0, 1, 0, 0x48, 5}, {0, 0xff, 1, 0, 2, 0, 0x3c, 6}, {0, 0xff, 0, 0, 3, 0, 0x42, 4}, {0, 0xff, 2, 0, 4, 0, 0, 4}, {0, 0xff, 4, 0, 5, 0, 0x2a, 4}, {0, 0xff, 9, 0, 6, 0, 0x12, 4}};
    std::vector<GridPlayer> players = given; std::sort(players.begin(), players.end(), [](const GridPlayer &a, const GridPlayer &b) { return a.seat > b.seat; }); // the host last
    if (players.size() > 8) players.resize(8);
    const int n = int(players.size()); bots = std::clamp(bots, 0, (std::min)(6, 8 - n)); uint8_t grid[8][8]{};
    for (int i = 0; i < bots; ++i) std::memcpy(grid[i], computer[i], 8);
    std::string seats, names; int mine = 31, cls = 0;
    for (int i = 0; i < n; ++i)
    {
        const GridPlayer &p = players[size_t(i)]; const int slot = bots + i; uint8_t *g = grid[slot];
        // a computer car that has a player's car gets one nobody has
        for (int k = 0; k < bots; ++k) if (grid[k][2] == p.car)
            for (const auto &other : {std::pair<int, int>{31, 93}, {32, 96}, {3, 6}, {5, 57}, {7, 39}, {8, 84}, {10, 21}, {11, 15}, {12, 30}, {13, 81}, {14, 75}, {15, 69}, {16, 36}, {17, 48}, {18, 63}})
            {
                bool taken = false; for (int j = 0; j < bots; ++j) taken |= grid[j][2] == other.first; for (const auto &q : players) taken |= q.car == other.first;
                if (!taken) { grid[k][2] = uint8_t(other.first); grid[k][6] = uint8_t(other.second); break; }
            }
        g[1] = p.seat == who ? 0 : 0xff; g[2] = uint8_t(p.car); g[3] = uint8_t(p.cls); g[4] = p.seat == 0 ? 0 : uint8_t(slot + 1); g[6] = uint8_t(p.model); g[7] = p.seat == 0 ? 0 : 4;
        if (p.seat == who) { mine = p.car; cls = p.cls; }
        seats += (seats.empty() ? "" : ",") + std::to_string(p.seat) + ":" + std::to_string(slot); names += (names.empty() ? "" : ",") + std::to_string(slot) + ":" + (p.name.empty() ? std::string("Player") : p.name);
    }
    grid[0][0] = uint8_t(bots + n);
    std::string g; for (const auto &row : grid) for (const uint8_t b : row) { char h[3]; std::snprintf(h, sizeof h, "%02x", b); g += h; }
    std::string s = "PS2_FIXED_STEP=1\nPS2_TEST_GRID=" + g + "\nPS2_RUMBLE_DEV_RACE=" + std::to_string(mine) + " " + std::to_string(track) + " " + std::to_string(cls) + "\nPS2_NET_PORT=" + std::to_string(47001 + who) + "\nPS2_NET_SEAT=" + std::to_string(who)
                  + "\nPS2_NET_SEATS=" + seats + "\nPS2_NET_NAMES=" + names + "\nPS2_NET_RACE=" + std::to_string(race) + "\n";
    if (!lobby.empty() && !code.empty()) return s + "PS2_NET_LOBBY=" + lobby + "\nPS2_NET_CODE=" + code + "\n";
    return who ? s + "PS2_NET_PEER=" + hostAddress + ":47001\n" : s;
}
std::string onlineConfig(bool host, const std::string &hostAddress, int track, const std::string &lobby, const std::string &code)
{
    return onlineConfig({{0, 31, 93, 0, ""}, {1, 32, 96, 0, ""}}, host ? 0 : 1, 6, track, hostAddress, lobby, code, 0);
}
} // namespace rr_net
