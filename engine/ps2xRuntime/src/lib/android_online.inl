    // local: everything of Multiplayer: the pages (Online, its rooms, the trophy board, LAN), the account, the room while cars are picked.
    // Included by android_front.inl. Each page stands on one of the game's own pictures.
    // The way: Multiplayer > Online > Competitive | Make a room | Join a room | Trophy board | Account; LAN > make a room | look for one, then the same room page.
    // Over the internet (D1): the two meet at the lobby (server/lobby) by a room code the host shows and the other enters. Where
    // the lobby is, is not in the app: online.json in the release repository says it ({"lobby":"name or ip:port"}), so the server may
    // move; the last answer is kept in lobby.cfg for a start without one.
    static struct Online { bool host = true; int track = 1; std::string code = "", join, name; int typing = 0; } online; // typing: what the keyboard writes, 1 the code, 2 the name
    static std::string nameFile() { return rr_path::file("online_name.cfg"); }
    static constexpr const char *kLobbyList = "https://raw.githubusercontent.com/Cholifbima/Rumble-Racing-Android/main/online.json";
    static constexpr const char *kCodeChars = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; // no I, O, 0, 1: easy to say and read
    static std::mutex lobbyMutex; static std::string lobbyAt; static std::atomic<int> lobbyState{0}; // 0 not asked, 1 asking, 2 found, 3 none
    static std::string get(const std::string &url, size_t limit); // android_update.inl
    // Online accounts (DECISIONS D-ON4, server/lobby/src/accounts.rs): over HTTPS. Where they are comes from online.json as well
    // ({"accounts":"https://host/api/"}, 2026-12-20: the server may move without a new app); the last answer is kept in accounts.cfg,
    // and with neither, the first server's. Only https.
    static constexpr const char *kAccountsFirst = "https://43-133-141-237.sslip.io/api/";
    static std::mutex accountsMutex; static std::string accountsAt;
    static std::string field(const std::string &body, const char *key) // "key":"value" of a small JSON; empty if not there or too long
    {
        const size_t k = body.find(std::string("\"") + key + "\""); if (k == std::string::npos) return {};
        const size_t c = body.find(':', k), a = c == std::string::npos ? c : body.find('"', c + 1), b = a == std::string::npos ? a : body.find('"', a + 1);
        return b != std::string::npos && b - a - 1 < 120 ? body.substr(a + 1, b - a - 1) : std::string();
    }
    static bool goodAccounts(const std::string &u) { return u.rfind("https://", 0) == 0 && u.size() > 9 && u.size() < 120 && u.find_first_of(" \"\\<>") == std::string::npos; }
    static std::string accountsUrl()
    {
        const std::lock_guard<std::mutex> g(accountsMutex);
        if (accountsAt.empty())
        {
            if (FILE *f = std::fopen(rr_path::file("accounts.cfg").c_str(), "rb")) { char row[128] = ""; if (std::fgets(row, sizeof row, f)) accountsAt = row; std::fclose(f); }
            while (!accountsAt.empty() && (accountsAt.back() == '\n' || accountsAt.back() == '\r')) accountsAt.pop_back();
            if (!goodAccounts(accountsAt)) accountsAt = kAccountsFirst;
        }
        return accountsAt;
    }
    static void lobbyFind()
    {
        std::string at; const std::string body = get(kLobbyList, 4096); const size_t k = body.find("\"lobby\"");
        if (std::string u = field(body, "accounts"); goodAccounts(u))
        {
            if (u.back() != '/') u += '/';
            if (u != accountsUrl()) { if (FILE *f = std::fopen(rr_path::file("accounts.cfg").c_str(), "wb")) { std::fputs(u.c_str(), f); std::fclose(f); } RUNTIME_LOG("[online] accounts at " << u << std::endl); }
            const std::lock_guard<std::mutex> g(accountsMutex); accountsAt = u;
        }
        if (k != std::string::npos) { const size_t a = body.find('"', body.find(':', k) + 1), b = a == std::string::npos ? a : body.find('"', a + 1); if (b != std::string::npos && b - a - 1 < 80) at = body.substr(a + 1, b - a - 1); }
        if (!at.empty()) { if (FILE *f = std::fopen(rr_path::file("lobby.cfg").c_str(), "wb")) { std::fputs(at.c_str(), f); std::fclose(f); } }
        else if (FILE *f = std::fopen(rr_path::file("lobby.cfg").c_str(), "rb")) { char row[96] = ""; if (std::fgets(row, sizeof row, f)) at = row; std::fclose(f); while (!at.empty() && (at.back() == '\n' || at.back() == '\r')) at.pop_back(); }
        if (at.empty()) at = "43-133-141-237.sslip.io:47100"; // neither the list nor a kept answer: the accounts' server (a first start without GitHub, 18 Dec)
        RUNTIME_LOG("[online] lobby " << (at.empty() ? "not known" : at) << (body.empty() ? " (no answer from the list)" : "") << std::endl);
        { const std::lock_guard<std::mutex> g(lobbyMutex); lobbyAt = at; } lobbyState = at.empty() ? 3 : 2;
    }
    static std::string newCode() { std::string c; uint32_t r = uint32_t(std::chrono::steady_clock::now().time_since_epoch().count() ^ std::time(nullptr) * 2654435761u); for (int i = 0; i < 4; ++i) { c += kCodeChars[r % 32]; r = r / 32 * 1103515245u + 12345u; } return c; }
    static constexpr int kTracks[] = {1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 0};
    static constexpr const char *kTrackName[] = {"The Gauntlet", "Passing Through", "Falls Down", "Car Go", "Sun Burn", "Surf and Turf", "So Refined", "Coal Cuts", "True Grits", "Over Easy", "Circus Minimus", "Outer Limits", "Wild Kingdom", "Flip Out"};
    static std::string onlineWarn; // why Start did not start, shown on the Start row
    // Online accounts: the token kept in account.cfg; the name online is the account's. Where: accountsUrl() above.
    static std::string postText(const std::string &url, const std::string &body); // android_account.inl
    static struct Account { std::mutex m; std::string token, name, status, pass; int trophies = 0; std::atomic<int> busy{0}; bool checked = false; } account;
    static std::string accountFile() { return rr_path::file("account.cfg"); }
    static bool signedIn() { const std::lock_guard<std::mutex> g(account.m); return !account.token.empty() && !account.name.empty(); }
    static void accountAnswer(const std::string &a, bool keep) // "OK token name trophies" or "ERR why"
    {
        const std::lock_guard<std::mutex> g(account.m);
        if (a.rfind("OK ", 0) == 0)
        {
            char t[64] = "", n[16] = ""; int tr = 0;
            if (std::sscanf(a.c_str() + 3, "%63s %15s %d", t, n, &tr) >= 2)
            {
                account.token = t; account.name = n; account.trophies = tr; account.status.clear(); account.pass.clear(); online.name = n;
                if (FILE *f = std::fopen(accountFile().c_str(), "wb")) { std::fputs(t, f); std::fclose(f); }
                if (FILE *f = std::fopen(nameFile().c_str(), "wb")) { std::fputs(n, f); std::fclose(f); }
                return;
            }
        }
        const std::string why = a.size() > 4 ? a.substr(4) : "";
        account.status = why == "taken" ? (indo() ? "Nama sudah dipakai" : "That name is taken") : why == "wrong" ? (indo() ? "Nama atau sandi salah" : "Wrong name or password")
                       : why == "name" ? (indo() ? "Nama 3-11 huruf/angka" : "Name: 3-11 letters or digits") : why == "password" ? (indo() ? "Sandi minimal 6" : "Password: 6 or more")
                       : why == "busy" ? (indo() ? "Terlalu sering, tunggu 1 menit" : "Too many tries, wait a minute") : why == "token" ? "" : (indo() ? "Server tidak menjawab" : "No answer from the server");
        if (!keep || why == "token") { account.token.clear(); account.name.clear(); if (why == "token") std::remove(accountFile().c_str()); }
    }
    static void accountAsk(const char *what) // register, login or me, on its own thread
    {
        if (std::string(what) != "me")
        {
            const std::lock_guard<std::mutex> g(account.m);
            RUNTIME_LOG("[account] " << what << ": name " << online.name.size() << " letters, password " << account.pass.size() << std::endl);
            if (account.pass.size() < 6) { account.status = indo() ? "Ketik sandi dulu (minimal 6)" : "Type a password first (6 or more)"; return; }
            if (online.name.size() < 3) { account.status = indo() ? "Ketik nama dulu (3-11 huruf)" : "Type a name first (3-11 letters)"; return; }
        }
        if (account.busy.exchange(1)) return;
        std::string body; { const std::lock_guard<std::mutex> g(account.m); body = std::string(what) == "me" ? account.token : online.name + "\n" + account.pass; account.status = indo() ? "Menghubungi..." : "Asking..."; }
        std::thread([what, body] { const std::string a = postText(accountsUrl() + what, body); accountAnswer(a, std::string(what) == "me" && a.empty());
            if (std::string(what) == "me" && a.empty()) { const std::lock_guard<std::mutex> g(account.m); account.status = indo() ? "Offline: akun belum dicek" : "Offline: the account is not checked"; }
            RUNTIME_LOG("[account] " << what << ": " << a.substr(0, 3) << std::endl); account.busy = 0; }).detach();
    }
    // The cars (the game's table at 1EAC80, 28 bytes each, 36: +0 its name, +4 its class, +6 its id; the grid's +2 is the row,
    // +6 the id x 3 (+ a paint 0-2): found 2026-12-17 from a RAM dump, every car of the logged grids agrees). Read from the game.
    struct CarRow { std::string name; int id = 0, cls = 0; };
    static const std::vector<CarRow> &carList()
    {
        static std::vector<CarRow> cars;
        if (cars.empty() && ram)
            for (int i = 0; i < 36; ++i)
            {
                const uint32_t e = 0x1eac80 + uint32_t(i) * 28, at = peek<uint32_t>(e) & 0x1ffffff; CarRow c;
                for (uint32_t k = 0; k < 20 && at >= 0x100000 && at < 0x1ffff00; ++k) { const char x = peek<char>(at + k); if (x < 32 || x > 126) break; c.name += x; }
                c.cls = peek<uint8_t>(e + 4); c.id = peek<uint8_t>(e + 6);
                if (c.name.empty() || c.id >= 36) { cars.clear(); break; }
                cars.push_back(c);
            }
        return cars;
    }
    static std::string lanLobby; // where the LAN room is: this phone or its host
    static std::string roomLobby() { if (rr_net::lanRoom) return lanLobby; const std::lock_guard<std::mutex> g(lobbyMutex); return lobbyAt; }
    static uint32_t gameCrc() { return ram ? rr_net::crc32(ram + 0x100000, 0xd0000) : 0; }
    static void toRoom() { fadeTo([] { setPage = spRoom; press.armed = false; }); }
    static bool lanFailed = false; // the LAN room's port is taken
    static void lanEnter(const std::string &address, const std::string &code) // address "": this phone makes the room. No account's token goes to a LAN room.
    {
        ime::hide(); rr_net::lanClose(); const bool host = address.empty(); online.host = host; rr_net::lanRoom = true; lanFailed = false;
        lanLobby = (host ? std::string("127.0.0.1") : address) + ":" + std::to_string(rr_net::kLanPort);
        if (host && !rr_net::lanServe(gameCrc(), code)) lanFailed = true;
        rr_net::partyOpen(lanLobby, code, host, gameCrc(), online.name.empty() ? "Player" : online.name, kTracks[online.track]);
        RUNTIME_LOG("[lan] " << (host ? "makes a room" : "joins a room") << (lanFailed ? ": the port is taken" : "") << std::endl); toRoom();
    }
    static void roomEnter(bool quick = false)
    {
        const auto &o = online; std::string lobby; { const std::lock_guard<std::mutex> g(lobbyMutex); lobby = lobbyAt; }
        if (lobby.empty()) { onlineWarn = indo() ? "Server belum ditemukan." : "No server yet."; return; }
        if (!quick && !o.host && o.join.size() != 4) { onlineWarn = indo() ? "Ketik kode kamar dulu." : "Type the room code first."; return; }
        onlineWarn.clear(); ime::hide(); rr_net::lanRoom = false;
        rr_net::partyOpen(lobby, quick ? std::string("QUICK") : o.host ? o.code : o.join, o.host && !quick, ram ? rr_net::crc32(ram + 0x100000, 0xd0000) : 0, o.name.empty() ? "Player" : o.name, kTracks[o.track]);
        { const std::lock_guard<std::mutex> g(account.m); rr_net::partyAuth(account.token); }
        toRoom();
    }
    // The panels over the game speak with the menus' letters.
    static int plainWide(const char *t, int size) { const bool was = italic; italic = true; const float w = wordWidth(rr_lang::tr(t), size * 1.05f); italic = was; return int(w); }
    static void plain(const char *t, int x, int y, int size, Color c) { const bool was = italic; italic = true; say(t, float(x), y + size * 0.5f, size * 1.05f, c); italic = was; }
    // Before GO (rumble_net.inl says where it is): a line over the picture, instead of a still screen that looks hung.
    static void roomPanel();
    static void pageBackFree();
    static void onlineWaitDraw()
    {
        pageBackFree(); fadeDraw(); roomPanel();
        if (const int64_t ago = rr_net::steadyMs() - rr_net::returnedAt.load(); ago >= 0 && ago < 700) // back with the others: the cars are put in place in the dark
            DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), Color{0, 0, 0, uint8_t(ago < 350 ? 255 : 255 * (700 - ago) / 350)});
        const int left = rr_net::cutLeft.load();
        if (const int silent = rr_net::silentMs.load(); silent > 0 || left > 0) // the weak-line sign: the other's packets stopped; or we are cut off, and may come back for so long
        {
            const float sw = float(GetScreenWidth()), sh = float(GetScreenHeight()), size = sh * 0.040f;
            char t[96]; if (left > 0) std::snprintf(t, sizeof t, indo() ? "Menyambung lagi... %d" : "Reconnecting... %d", left); else std::snprintf(t, sizeof t, "%s", indo() ? "Koneksi lemah..." : "Weak connection...");
            const float w = float(plainWide(t, int(size))) + size * 2; const Rectangle r{sw / 2 - w / 2, sh * 0.16f, w, size * 1.7f};
            DrawRectangleRounded(r, 0.3f, 8, Color{150, 40, 20, 200}); plain(t, int(r.x + size), int(r.y + size * 0.35f), int(size), WHITE);
        }
        const std::string w = rr_net::waiting(); if (w.size() < 2) return;
        const std::string who = w.substr(2).empty() ? (indo() ? "lawan" : "the other") : w.substr(2);
        if (w[0] == '4' || w[0] == '5' || w[0] == '6' || w[0] == '7' || w[0] == '8' || w[0] == '9' || w[0] == 'A') // why the race goes on alone: shown 4 s, then gone
        {
            static std::string shown; static double since = 0; if (shown != w) { shown = w; since = GetTime(); }
            if (GetTime() - since > 4) { rr_net::setWaiting(""); shown.clear(); return; }
        }
        const std::string t = w[0] == '7' ? (indo() ? "Koneksi putus terlalu lama. Keluar dari balapan." : "The line was gone too long. Leaving the race.")
                            : w == "6|" ? (indo() ? "Koneksimu putus dari pemain lain. Balapan lanjut sendiri (tidak dihitung)." : "Lost the other players. The race goes on alone (not counted).")
                            : w[0] == '6' ? (indo() ? "Koneksi dengan " + who + " putus. Balapan lanjut tanpa sinkron (tidak dihitung)." : "Lost " + who + ". The race goes on unsynced (not counted).")
                            : w[0] == '5' ? (indo() ? who + " keluar. Balapan lanjut tanpa dia." : who + " left. The race goes on without them.")
                            : w[0] == '8' ? (indo() ? who + " terputus. Bot menggantikan sementara." : who + " lost the line. A bot drives for now.")
                            : w[0] == '9' ? (indo() ? who + " tersambung lagi." : who + " is back.")
                            : w[0] == 'A' ? (indo() ? "Tersambung lagi! Lanjut dari posisi bot." : "Back in the race, where the bot was.")
                            : w[0] == '4' ? (indo() ? "Setelan balapan beda. Balapan lanjut sendiri." : "Other race settings. The race goes on alone.")
                            : w[0] == '1' ? rr_net::lanRoom ? (indo() ? "Menghubungi tuan rumah..." : "Calling the host...") : (indo() ? "Menghubungi server..." : "Calling the server...")
                            : w[0] == '2' ? (indo() ? "Menyambung ke " + who + "..." : "Connecting to " + who + "...")
                                          : (indo() ? who + " tersambung. Menunggu semua siap..." : who + " is here. Waiting for everyone...");
        const float sw = float(GetScreenWidth()), sh = float(GetScreenHeight()), size = sh * 0.045f;
        const int tw = plainWide(t.c_str(), int(size)); const float dots = float(std::fmod(GetTime(), 1.2) / 1.2);
        DrawRectangleRounded({sw / 2 - tw / 2.0f - size, sh * 0.30f, tw + size * 2, size * 2.2f}, 0.35f, 8, Color{0, 0, 0, 170});
        plain(t.c_str(), int(sw / 2 - tw / 2.0f), int(sh * 0.30f + size * 0.6f), int(size), Color{255, 230, 120, 255});
        DrawRectangle(int(sw / 2 - tw / 2.0f), int(sh * 0.30f + size * 1.75f), int(tw * dots), int(size * 0.12f), Color{255, 230, 120, 200});
    }
    static std::string roomCarName(int car) // a car of the room: a driver + 36 x its class
    {
        const auto &cars = carList(); const int row = car % 36, cls = car / 36;
        static const char *classes[] = {"Rookie", "Pro", "Elite"};
        return (row < int(cars.size()) ? cars[size_t(row)].name : "#" + std::to_string(row)) + (cls ? std::string(" ") + classes[std::min(cls, 2)] : "");
    }
    static bool nativeOpen() // to the game's own car screen (rumble_touch.inl nativePick walks there): dark until it is there; the game lights it again
    {
        const rr_net::PartyView v = rr_net::party(); if (v.state != 1 || v.phase != 1) return false;
        const int want = v.seat == 0 && !v.quick ? 1 : 2;
        return fadeTo([want] { rr_net::pick.want = want; frontSettings = false; press.armed = false; }, [] { return rr_net::pick.stage.load() >= 2 || !rr_net::pick.want.load(); }, false);
    }
    static void roomRace(const rr_net::PartyView &v);
    // Every picture while in a room: the cars' time opens the game's car screen, a pick there is told to the room, and the room's
    // race starts it; over the game's screens a panel says who is in and who has picked.
    static void roomTick()
    {
        static bool raced = false;
        if (rr_net::backToRoom.exchange(false)) { if (!rr_net::lanRoom) accountAsk("me"); raced = true; frontSettings = true; setPage = spRoom; press.armed = false; fadeIn(); } // an online race is over
        if (setPage != spRoom && !rr_net::pick.want.load()) return;
        const rr_net::PartyView v = rr_net::party();
        if (v.state < 0 && rr_net::pick.want.load()) { rr_net::pick.want = 0; rr_net::pick.leave = 1; frontSettings = true; setPage = spRoom; press.armed = false; fadeIn(); return; } // the room is gone: its page says why
        if (v.state != 1) return;
        if (rr_net::pick.want.load() && v.phase == 0) { rr_net::pick.want = 0; rr_net::pick.leave = 1; frontSettings = true; setPage = spRoom; press.armed = false; fadeIn(); } // the others left: back to the room
        static int phaseWas = -1; if (v.phase != 1 || phaseWas == 1 || nativeOpen()) phaseWas = v.phase;
        static int sent = 0;
        if (const int s = rr_net::pick.serial.load(); s != sent && v.phase == 1) { sent = s; rr_net::partyPick(rr_net::pick.car, true, v.seat == 0 ? rr_net::pick.track.load() : -1); }
        if (v.phase != 2) raced = false; // back from a race while the others still race: not again
        if (v.phase == 2 && v.members.size() >= 2 && !raced) { raced = true; phaseWas = -1; roomRace(v); return; }
    }
    static void roomPanel() // drawn last (onlineWaitDraw): the panel over the game's car and track screens
    {
        if (!rr_net::pick.want.load() || frontSettings) return;
        const rr_net::PartyView v = rr_net::party(); if (v.state != 1 || v.phase != 1) return;
        const float sw = float(GetScreenWidth()), sh = float(GetScreenHeight()), size = sh * 0.034f, line = size * 1.35f;
        const int stage = rr_net::pick.stage.load();
        std::string head = (v.quick ? std::string(indo() ? "Kompetitif" : "Competitive") : rr_net::lanRoom ? std::string(indo() ? "Kamar LAN" : "LAN Room") : (indo() ? "Kamar " : "Room ") + v.code) + "  " + std::to_string(v.left) + (indo() ? " dtk" : " s");
        std::string mine = stage == 4 ? (indo() ? "Pilihanmu terkunci. Menunggu yang lain..." : "Your pick is in. Waiting for the others...")
                         : stage == 3 ? (indo() ? "Pilih trek, lalu X" : "Pick the track, then X") : (indo() ? "Pilih mobil, lalu X" : "Pick a car, then X");
        std::vector<std::pair<std::string, bool>> rows;
        for (const auto &m : v.members) rows.push_back({m.name + ": " + (m.ready ? roomCarName(m.car) : std::string(indo() ? "memilih..." : "picking...")), m.ready});
        float w = float(plainWide(head.c_str(), int(size))); w = std::max(w, float(plainWide(mine.c_str(), int(size))));
        for (const auto &r : rows) w = std::max(w, float(plainWide(r.first.c_str(), int(size))));
        const float bw = w + size * 2, bh = line * float(rows.size() + 2) + size * 0.6f, x = sw / 2 - bw / 2, y = sh * 0.012f;
        DrawRectangleRounded({x, y, bw, bh}, 0.2f, 8, Color{0, 0, 0, 150});
        float ty = y + size * 0.3f;
        plain(head.c_str(), int(x + size), int(ty), int(size), v.left <= 5 ? Color{255, 120, 100, 255} : Color{255, 230, 120, 255}); ty += line;
        for (const auto &r : rows) { plain(r.first.c_str(), int(x + size), int(ty), int(size), r.second ? Color{140, 240, 140, 255} : Color{220, 220, 230, 255}); ty += line; }
        plain(mine.c_str(), int(x + size), int(ty), int(size), WHITE);
        // a way out of the room from the game's own screens: Leave, right of the panel
        const char *out = indo() ? "Keluar" : "Leave"; const float ow = float(plainWide(out, int(size))) + size * 2;
        const Rectangle leave{x + bw + size * 0.5f, y, ow, line + size * 0.6f};
        DrawRectangleRounded(leave, 0.3f, 8, Color{150, 30, 30, 190}); plain(out, int(leave.x + size), int(leave.y + size * 0.3f), int(size), WHITE);
        for (int i = 0; i < GetTouchPointCount(); ++i)
            if (CheckCollisionPointRec(GetTouchPosition(i), leave))
            { fadeTo([] { rr_net::partyClose(); rr_net::pick.want = 0; rr_net::pick.leave = 1; frontSettings = true; setPage = rr_net::lanRoom ? spLan : spOnline; press.armed = false; RUNTIME_LOG("[online] left the room while picking" << std::endl); }); break; }
    }
    static void roomRace(const rr_net::PartyView &v) // the room says race: each phone starts its own, with everyone's cars
    {
        const std::string cfg = rr_net::raceConfig(v, roomLobby(), online.name, ram);
        rr_net::requestOnline(cfg); frontSettings = false; // the room stays through the race: afterwards everyone is back in it (BACK) press.armed = false; setPage = spOnline; rr_net::pick.want = 0;
        RUNTIME_LOG("[online] room " << v.code << ": racing on track " << v.track << std::endl);
    }
    static void onlineRead() // once: the kept name and account
    {
        if (account.checked) return;
        account.checked = true;
        const auto line = [](const std::string &file) { std::string t; if (FILE *f = std::fopen(file.c_str(), "rb")) { char b[64] = ""; if (std::fgets(b, sizeof b, f)) t = b; std::fclose(f); } while (!t.empty() && t.back() < 33) t.pop_back(); return t; };
        online.name = line(nameFile()).substr(0, 11); const std::string t = line(accountFile());
        if (t.empty()) return;
        { const std::lock_guard<std::mutex> g(account.m); account.token = t; account.name = online.name; }
        accountAsk("me");
    }
    // One of the game's own menu pictures behind a page (the wide ones beside the disc), else the main menu's stays, darker.
    static Texture2D backShown{}; static int backWhich = -1; static double backUsed = 0;
    static void pageBack(int which, int dark = 0)
    {
        if (backWhich != which)
        {
            if (backShown.id) UnloadTexture(backShown);
            backShown = {}; backWhich = which; char name[16]; std::snprintf(name, sizeof name, "%02d.jpg", which);
            auto file = readFile((menuDir() + name).c_str(), 4u << 20); const char *kind = ".jpg";
            if (file.empty()) { std::snprintf(name, sizeof name, "%02d.png", which); file = readFile((menuDir() + name).c_str(), 4u << 20); kind = ".png"; }
            if (!file.empty()) { Image image = LoadImageFromMemory(kind, file.data(), int(file.size())); if (image.data) { backShown = LoadTextureFromImage(image); UnloadImage(image); SetTextureFilter(backShown, TEXTURE_FILTER_BILINEAR); } }
        }
        backUsed = GetTime();
        if (backShown.id) DrawTexturePro(backShown, Rectangle{0, 0, float(backShown.width), backShown.height * 0.875f}, Rectangle{0, 0, W, H}, Vector2{0, 0}, 0, WHITE);
        else dark = std::max(dark, 130);
        if (dark) DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 12, uint8_t(dark)});
    }
    static void pageBackFree() { if (backWhich >= 0 && GetTime() - backUsed > 2) { if (backShown.id) UnloadTexture(backShown); backShown = {}; backWhich = -1; } } // a picture is 5 MB: not kept through a race
    // The account screen before the Online page (the owner: sign in first, two plain buttons, fields that look like fields).
    // 0: choose (Masuk / Daftar), 1: sign in, 2: a new account. Signed in (or a kept token): on to the Online page by itself.
    static int accountMode = 0;
    static void goPage(SetPage to, std::function<void()> then = {}) { fadeTo([to, then] { ime::hide(); setPage = to; press.armed = false; if (then) then(); }); }
    static void accountPage()
    {
        onlineRead();
        if (signedIn() && pageFade.way >= 0) { ime::hide(); fadeTo([] { accountMode = 0; setPage = spOnline; press.armed = false; }); }
        auto &o = online;
        if (ime::open && o.typing == 2) if (std::string t = ime::current(), c; true)
        {
            for (const char x : t) if ((std::isalnum(static_cast<unsigned char>(x)) || x == '-' || x == '_' || x == '.') && c.size() < 11) c += x;
            if (c != o.name) { o.name = c; if (FILE *f = std::fopen(nameFile().c_str(), "wb")) { std::fputs(c.c_str(), f); std::fclose(f); } }
        }
        if (ime::open && o.typing == 3) if (std::string t = ime::current(), c; true) { for (const char x : t) if (x >= 32 && x < 127 && c.size() < 64) c += x; const std::lock_guard<std::mutex> g(account.m); account.pass = c; }
        std::string status, pass; { const std::lock_guard<std::mutex> g(account.m); status = account.status; pass = account.pass; }
        const float W = float(GetScreenWidth()), cx = W / 2, pw = std::min(W * 0.62f, 1.25f * H);
        pageBack(2, 150);
        const Color dim{200, 204, 220, 255};
        if (accountMode == 0)
        {
            say(indo() ? "Akun Online" : "Online Account", cx, 0.15f * H, 0.075f * H, kYellow, true);
            say(indo() ? "Untuk main online kamu perlu akun." : "Online play needs an account.", cx, 0.25f * H, 0.045f * H, WHITE, true);
            say(indo() ? "Akun menyimpan namamu dan piala kemenanganmu." : "It keeps your name and your trophies.", cx, 0.31f * H, 0.038f * H, dim, true);
            const float bw = pw * 0.46f, bh = 0.17f * H, by = 0.42f * H;
            const Rectangle a{cx - bw - 0.02f * H, by, bw, bh}, b{cx + 0.02f * H, by, bw, bh};
            if (pill(a, indo() ? "MASUK" : "SIGN IN", true)) { accountMode = 1; { const std::lock_guard<std::mutex> g(account.m); account.status.clear(); account.pass.clear(); } press.armed = false; return; }
            if (pill(b, indo() ? "DAFTAR" : "SIGN UP", false)) { accountMode = 2; { const std::lock_guard<std::mutex> g(account.m); account.status.clear(); account.pass.clear(); } press.armed = false; return; }
            say(indo() ? "Sudah punya akun" : "I have an account", a.x + bw / 2, by + bh + 0.045f * H, 0.036f * H, dim, true);
            say(indo() ? "Baru pertama kali" : "I'm new here", b.x + bw / 2, by + bh + 0.045f * H, 0.036f * H, dim, true);
            if (!status.empty()) say(status.c_str(), cx, 0.78f * H, 0.040f * H, Color{255, 140, 120, 255}, true);
            if (backKnob()) goPage(spMabar);
            return;
        }
        const bool fresh = accountMode == 2;
        say(fresh ? (indo() ? "Daftar Akun Baru" : "New Account") : (indo() ? "Masuk" : "Sign In"), cx, 0.11f * H, 0.068f * H, kYellow, true);
        const float fx = cx - pw / 2, fh = 0.095f * H, ls = 0.040f * H;
        const auto field = [&](float y, const char *label, const std::string &shown, const char *hint, int typing) // a label, then a white box: tap to type
        {
            say(label, fx, y, ls, WHITE);
            const Rectangle r{fx, y + 0.035f * H, pw, fh}; const bool active = ime::open && o.typing == typing;
            DrawRectangleRounded(r, 0.25f, 8, active ? Color{255, 255, 235, 255} : Color{235, 236, 242, 255});
            DrawRectangleRoundedLinesEx(r, 0.25f, 8, active ? 4.0f : 2.0f, active ? kYellow : Color{150, 154, 170, 255});
            const bool empty = shown.empty();
            say(empty ? hint : (shown + (active && std::fmod(GetTime(), 1.0) < 0.5 ? "|" : "")).c_str(), r.x + 0.03f * H, r.y + fh / 2, 0.048f * H, empty ? Color{130, 132, 145, 255} : Color{10, 10, 30, 255});
            if (tapped(r)) { if (active) ime::hide(); else { o.typing = typing; if (typing == 3) { const std::lock_guard<std::mutex> g(account.m); account.pass.clear(); } ime::show(typing == 2 ? o.name : ""); } press.armed = false; }
        };
        field(0.21f * H, indo() ? "Nama pemain" : "Player name", o.name, indo() ? "Ketuk di sini untuk mengetik" : "Tap here to type", 2);
        field(0.40f * H, indo() ? "Kata sandi" : "Password", std::string(pass.size(), '*'), indo() ? "Ketuk di sini untuk mengetik" : "Tap here to type", 3);
        if (fresh) say(indo() ? "Nama 3-11 huruf/angka (tampil di atas mobilmu). Sandi minimal 6." : "Name: 3-11 letters or digits (shown over your car). Password: 6 or more.", cx, 0.585f * H, 0.034f * H, dim, true);
        const bool busy = account.busy.load() != 0;
        const Rectangle go{cx - pw * 0.30f, 0.63f * H, pw * 0.60f, 0.12f * H};
        if (pill(go, busy ? (indo() ? "Tunggu..." : "Wait...") : fresh ? (indo() ? "BUAT AKUN" : "CREATE ACCOUNT") : (indo() ? "MASUK" : "SIGN IN"), true) && !busy) { ime::hide(); accountAsk(fresh ? "register" : "login"); press.armed = false; }
        if (!status.empty()) say(status.c_str(), cx, 0.80f * H, 0.042f * H, busy ? kYellow : Color{255, 140, 120, 255}, true);
        const Rectangle swap{cx - pw * 0.35f, 0.845f * H, pw * 0.70f, 0.06f * H};
        say(fresh ? (indo() ? "Sudah punya akun? Masuk di sini" : "Have an account? Sign in here") : (indo() ? "Belum punya akun? Daftar di sini" : "New? Make an account here"), cx, swap.y + swap.height / 2, 0.036f * H, fingerOn(swap) ? kYellow : Color{140, 190, 255, 255}, true);
        if (tapped(swap)) { accountMode = fresh ? 1 : 2; { const std::lock_guard<std::mutex> g(account.m); account.status.clear(); } press.armed = false; }
        if (backKnob()) { ime::hide(); accountMode = 0; press.armed = false; }
    }

    // ---- the pages
    static const Color kDim{222, 225, 238, 255}, kBad{255, 140, 120, 255};
    static void pageTitle(const char *t) { say(t, W / 2, 0.115f * H, 0.072f * H, kYellow, true); }
    static bool nextKnob(const char *t, bool bright = true) { return pill({W - 0.07f * H - 0.42f * H, H - 0.150f * H, 0.42f * H, 0.095f * H}, t, bright); } // where the game has its Advance
    struct Choice { std::string label, about; };
    static float pageX() { return (backShown.id || menuWide() ? whole.x + 0.155f * whole.width : screen.x + 0.155f * screen.width); } // where the game's lists begin (listMenu)
    // Big rows, each with a line under it that says in plain words what it does. Returns the row tapped, -1 none.
    static int choices(const std::vector<Choice> &rows, float top, float x)
    {
        const float rowH = std::min(0.140f * H, (0.84f * H - top) / float(rows.size())), size = std::min(0.066f * H, rowH * 0.47f); int hit = -1;
        static int chosen = -1; static double chosenAt = 0; static SetPage chosenOn = spRoot; // the chosen row stays yellow while the page goes dark
        if (chosenOn != setPage || (pageFade.way >= 0 && GetTime() - chosenAt > 0.15)) chosen = -1;
        for (size_t i = 0; i < rows.size(); ++i)
        {
            const Rectangle r{x - 0.10f * H, top + rowH * float(i), 1.35f * H, rowH * 0.94f}; if (i == 0) focusFirst(r);
            const bool on = held(r) || chosen == int(i); const float y = r.y + rowH * 0.30f;
            if (on) spark(x - 0.045f * H, y, 0.045f * H);
            say(rows[i].label.c_str(), x, y, size, on ? kYellow : WHITE);
            sayFit(rows[i].about, x + 0.005f * H, r.y + rowH * 0.72f, std::max(size * 0.60f, 0.037f * H), std::min(1.35f * H, W - x - 0.18f * H), kDim);
            if (clicked(r) && chosen < 0) { hit = chosen = int(i); chosenAt = GetTime(); chosenOn = setPage; uiSound(0x48); }
        }
        return hit;
    }
    // A value with its arrows: -1, 1 or 0.
    static int stepper(Rectangle r, const char *label, const std::string &v, bool mine)
    {
        const float y = r.y + r.height / 2, size = 0.046f * H, lw = wordWidth(label, size) + 0.03f * H; const Rectangle box{r.x + lw, r.y, r.width - lw, r.height};
        say(label, r.x, y, size, WHITE); groove(box);
        sayFit(v, box.x + box.width / 2 - std::min(wordWidth(v.c_str(), size), box.width - 0.18f * H) / 2, y, size, box.width - 0.18f * H, mine ? kYellow : WHITE);
        if (!mine) return 0;
        const Rectangle less{box.x, r.y, box.width / 2, r.height}, more{box.x + box.width / 2, r.y, box.width / 2, r.height}; focusAdd(box, true); const int turn = padTurn(box);
        silverArrow(box.x + 0.045f * H, y, 0.056f * H, false, fingerOn(less) || focused(box)); silverArrow(box.x + box.width - 0.045f * H, y, 0.056f * H, true, fingerOn(more) || focused(box));
        const int d = tapped(less) || turn < 0 ? -1 : tapped(more) || turn > 0 ? 1 : 0; if (d) uiSound(0x47);
        return d;
    }
    static void mabarPage()
    {
        pageBack(14, 50); const bool id = indo(); const float x = pageX();
        const int hit = choices({{"Online", id ? "Balapan lewat internet, sampai 8 pemain." : "Race over the internet, up to 8 players."},
                                 {"LAN", id ? "Sampai 8 HP di satu Wi-Fi atau hotspot. Tanpa internet, tanpa akun." : "Up to 8 phones on one Wi-Fi or hotspot. No internet, no account."},
                                 {id ? "2 Pemain" : "2 Players", id ? "Satu HP, layar dibagi dua. Pemain 2 pakai gamepad." : "One phone, split screen. Player 2 uses a gamepad."}}, 0.30f * H, x);
        if (hit == 0) { onlineRead(); goPage(signedIn() ? spOnline : spAccount); }
        if (hit == 1) goPage(spLan);
        if (hit == 2) { if (mabarLeave == 0) { mabarLeave = GetTime(); rr_touch::twoChosen = true; ask(1, 1, 0x40); fadeTo([] {}, [] { return !frontSettings; }, false); } press.armed = false; }
        if (hit < 0 && backKnob()) fadeTo([] { frontSettings = false; press.armed = false; });
    }
    static void boardAsk();
    static void onlinePage()
    {
        onlineRead(); if (!signedIn()) goPage(spAccount); // signed out, or the server said the token is gone
        if (lobbyState == 0) { lobbyState = 1; std::thread(lobbyFind).detach(); }
        pageBack(14, 50); const bool id = indo(); int trophies = 0; { const std::lock_guard<std::mutex> g(account.m); trophies = account.trophies; }
        const int hit = choices({{id ? "Kompetitif" : "Competitive", id ? "Lawan dicarikan otomatis. Juara 1 dapat +1 piala." : "Players are found for you. First place wins a trophy."},
                                 {id ? "Buat Kamar" : "Make a Room", id ? "Main bareng teman. Kamu dapat kode untuk dibagikan." : "Race your friends. You get a code to share."},
                                 {id ? "Gabung Kamar" : "Join a Room", id ? "Punya kode dari teman? Masukkan di sini." : "Got a code from a friend? Enter it here."},
                                 {id ? "Papan Piala" : "Trophy Board", id ? "Peringkatmu sekarang dan pemain dengan piala terbanyak." : "Your place now, and who has the most trophies."},
                                 {id ? "Akun" : "Account", online.name + ", " + std::to_string(trophies) + (id ? " piala" : trophies == 1 ? " trophy" : " trophies")}}, 0.205f * H, pageX());
        if (hit == 0) roomEnter(true);
        if (hit == 1) { online.host = true; online.code = newCode(); roomEnter(); }
        if (hit == 2) goPage(spJoin, [] { online.join.clear(); onlineWarn.clear(); online.typing = 1; ime::show(""); });
        if (hit == 3) { boardAsk(); goPage(spBoard); }
        if (hit == 4) goPage(spMe);
        if (!onlineWarn.empty() && lobbyState != 3) onlineWarn.clear();
        if (lobbyState == 1 || !onlineWarn.empty()) say(lobbyState == 1 ? (id ? "Mencari server..." : "Looking for the server...") : (id ? "Server tidak ditemukan. Cek internetmu." : "No server found. Check your internet."), W / 2, H - 0.095f * H, 0.042f * H, lobbyState == 1 ? kDim : kBad, true);
        if (hit >= 0 && hit < 3 && lobbyState == 3) lobbyState = 0; // it is asked again
        if (hit < 0 && backKnob()) goPage(spMabar);
    }
    static void joinPage() // the code in four boxes, above the keyboard; the fourth letter goes in by itself
    {
        pageBack(2, 110); const bool id = indo(); auto &o = online;
        if (ime::open && o.typing == 1)
        {
            std::string c; for (const char x : ime::current()) { const char u = char(std::toupper(static_cast<unsigned char>(x))); if (u && std::strchr(kCodeChars, u) && c.size() < 4) c += u; }
            if (c != o.join) { o.join = c; if (c.size() == 4) { o.host = false; roomEnter(); } }
        }
        pageTitle(id ? "Gabung Kamar" : "Join a Room");
        say(id ? "Ketik 4 huruf kode dari temanmu." : "Type the 4 letters your friend gave you.", W / 2, 0.195f * H, 0.044f * H, WHITE, true);
        const float s = 0.15f * H, gap = 0.03f * H; float x = W / 2 - (s * 4 + gap * 3) / 2; const Rectangle all{x, 0.25f * H, s * 4 + gap * 3, s}; focusFirst(all);
        for (size_t i = 0; i < 4; ++i, x += s + gap)
        {
            const Rectangle r{x, all.y, s, s}; const bool next = ime::open && i == o.join.size();
            DrawRectangleRounded(r, 0.2f, 8, Color{4, 4, 26, 190}); DrawRectangleRoundedLinesEx(r, 0.2f, 8, next ? 4.0f : 2.0f, next ? kYellow : Color{150, 154, 190, 255});
            if (i < o.join.size()) say(std::string(1, o.join[i]).c_str(), x + s / 2, all.y + s / 2, 0.11f * H, kYellow, true);
            else if (next && std::fmod(GetTime(), 1.0) < 0.5) DrawRectangleRec({x + s / 2 - 2, all.y + s * 0.25f, 4, s * 0.5f}, kYellow);
        }
        if (clicked(all)) { o.typing = 1; o.join.clear(); ime::show(""); press.armed = false; }
        if (!onlineWarn.empty()) say(onlineWarn.c_str(), W / 2, 0.46f * H, 0.044f * H, kBad, true);
        else if (!ime::open) say(id ? "Ketuk kotaknya untuk mengetik." : "Tap the boxes to type.", W / 2, 0.46f * H, 0.040f * H, kDim, true);
        if (backKnob()) goPage(spOnline);
    }
    // The trophy board, as the game's Championship Standings: the 50 best, and under them always the player's own place among everyone.
    // The server's answer (accounts.rs /api/top): "<name> <trophies>" lines, then "ME <place> <trophies> <players> <trophies of the next
    // one up>" (names have 3 letters or more). A server without the ME line: the place is taken from the 50, if the player is in them.
    struct BoardRow { std::string name; int trophies = 0; };
    static struct Board { std::mutex m; std::vector<BoardRow> rows; int place = 0, mine = 0, players = 0, next = 0; std::atomic<int> state{0}; int from = 0; } board; // state: 0 none, 1 asking, 2 here, 3 no answer
    static void boardAsk()
    {
        if (board.state == 1) return;
        board.state = 1; board.from = 0; std::string token; { const std::lock_guard<std::mutex> g(account.m); token = account.token; }
        std::thread([token] {
            const std::string a = postText(accountsUrl() + "top", token); std::vector<BoardRow> rows; const bool ok = a.rfind("OK", 0) == 0; int me[4] = {};
            for (size_t at = a.find('\n'); ok && at != std::string::npos; at = a.find('\n', at + 1))
            {
                char n[16] = ""; int t = 0; const char *line = a.c_str() + at + 1;
                if (!std::strncmp(line, "ME ", 3)) { if (std::sscanf(line, "ME %d %d %d %d", me, me + 1, me + 2, me + 3) != 4) me[0] = 0; }
                else if (rows.size() < 50 && std::sscanf(line, "%15s %d", n, &t) == 2) rows.push_back({n, t});
            }
            { const std::lock_guard<std::mutex> g(board.m); board.rows = std::move(rows); board.place = me[0]; board.mine = me[1]; board.players = me[2]; board.next = me[3]; }
            if (me[0]) { const std::lock_guard<std::mutex> g(account.m); account.trophies = me[1]; }
            board.state = ok ? 2 : 3;
        }).detach();
    }
    static void boardPage()
    {
        pageBack(6, 40); const bool id = indo(); pageTitle(id ? "Papan Piala" : "Trophy Board");
        const float left = W / 2 - 0.62f * H, name = left + 0.13f * H, right = W / 2 + 0.52f * H, top = 0.275f * H, rowH = 0.060f * H, size = 0.050f * H; constexpr int kRows = 7;
        std::vector<BoardRow> rows; int place, mine, players, next; { const std::lock_guard<std::mutex> g(board.m); rows = board.rows; place = board.place; mine = board.mine; players = board.players; next = board.next; }
        std::string me; { const std::lock_guard<std::mutex> g(account.m); me = account.name; if (!place) mine = account.trophies; }
        const int state = board.state, n = int(rows.size());
        if (state != 2 || !n)
        {
            say(state == 1 ? (id ? "Mengambil data..." : "Asking the server...") : state == 2 ? (id ? "Belum ada pemain." : "No players yet.") : (id ? "Server tidak menjawab." : "The server does not answer."), W / 2, 0.45f * H, 0.055f * H, WHITE, true);
            if (state == 3 && nextKnob(id ? "Coba Lagi" : "Try Again")) boardAsk();
            if (backKnob()) goPage(spOnline);
            return;
        }
        say(id ? "Nama" : "Name", name, top - rowH * 0.95f, size * 0.8f, kYellow); say(id ? "Piala" : "Trophies", right, top - rowH * 0.95f, size * 0.8f, kYellow, true);
        for (int i = 0, p = 0, above = 0; i < n; ++i)
        {
            const BoardRow &r = rows[size_t(i)];
            if (!i || r.trophies != rows[size_t(i) - 1].trophies) { p = i + 1; above = i ? rows[size_t(i) - 1].trophies : r.trophies; } // as many trophies, the same place
            const bool self = r.name == me; if (self && !place) { place = p; mine = r.trophies; next = above; }
            if (i < board.from || i >= board.from + kRows) continue;
            const float y = top + rowH * float(i - board.from); const Color c = self ? kYellow : WHITE;
            say(std::to_string(p).c_str(), left, y, size, c); say(r.name.c_str(), name, y, size, c); say(std::to_string(r.trophies).c_str(), right, y, size, c, true);
        }
        { // where the player is now, against the next one up and the top
            const Rectangle box{left - 0.05f * H, top + rowH * (kRows - 0.35f), 1.34f * H, 0.135f * H}; const float y = box.y + 0.045f * H; char t[128];
            DrawRectangleRounded(box, 0.18f, 8, Color{4, 4, 26, 165}); DrawRectangleRoundedLinesEx(box, 0.18f, 8, 2, Color{170, 160, 60, 200});
            say(place ? std::to_string(place).c_str() : "-", left, y, size, kYellow); say(me.c_str(), name, y, size, kYellow); say(std::to_string(mine).c_str(), right, y, size, kYellow, true);
            const int best = rows[0].trophies; std::string s;
            if (!place) std::snprintf(t, sizeof t, id ? "Kamu belum masuk 50 besar. Ke puncak: %d piala lagi." : "Not in the best 50 yet. To the top: %d more.", std::max(0, best - mine));
            else if (place == 1) std::snprintf(t, sizeof t, "%s", id ? "Kamu di puncak!" : "You are at the top!");
            else std::snprintf(t, sizeof t, id ? "Naik peringkat: %d piala lagi. Ke puncak: %d piala lagi." : "Next place: %d more. To the top: %d more.", std::max(1, next - mine), std::max(1, best - mine));
            s = t; if (place && players) { std::snprintf(t, sizeof t, id ? "Dari %d pemain. " : "Of %d players. ", players); s = t + s; }
            sayFit(s, left, box.y + 0.100f * H, 0.036f * H, 1.24f * H, WHITE);
        }
        if (n > kRows)
        {
            char t[32]; std::snprintf(t, sizeof t, "%d - %d / %d", board.from + 1, std::min(board.from + kRows, n), n); const float y = H - 0.095f * H; say(t, W / 2, y, 0.044f * H, WHITE, true);
            const Rectangle less{W / 2 - 0.34f * H, y - 0.06f * H, 0.20f * H, 0.12f * H}, more{W / 2 + 0.14f * H, y - 0.06f * H, 0.20f * H, 0.12f * H};
            if (board.from > 0) { silverArrow(less.x + 0.10f * H, y, 0.085f * H, false, held(less)); if (clicked(less)) uiSound(0x47), board.from = std::max(0, board.from - kRows); }
            if (board.from + kRows < n) { focusFirst(more); silverArrow(more.x + 0.10f * H, y, 0.085f * H, true, held(more)); if (clicked(more)) uiSound(0x47), board.from += kRows; }
        }
        if (backKnob()) goPage(spOnline);
    }
    static void mePage()
    {
        pageBack(16, 60); const bool id = indo(); static double sure = -9; pageTitle(id ? "Akun" : "Account");
        std::string name, status; int trophies = 0; { const std::lock_guard<std::mutex> g(account.m); name = account.name; trophies = account.trophies; status = account.status; }
        if (name.empty()) goPage(spAccount);
        say(name.c_str(), W / 2, 0.34f * H, 0.10f * H, WHITE, true);
        say((std::to_string(trophies) + (id ? " piala" : trophies == 1 ? " trophy" : " trophies")).c_str(), W / 2, 0.46f * H, 0.064f * H, kYellow, true);
        say(id ? "Menangkan balapan Kompetitif untuk menambah piala." : "Win Competitive races for more trophies.", W / 2, 0.56f * H, 0.040f * H, kDim, true);
        if (!status.empty()) say(status.c_str(), W / 2, 0.65f * H, 0.040f * H, kBad, true);
        const bool asked = GetTime() - sure < 4;
        if (nextKnob(asked ? (id ? "Yakin? Ketuk lagi" : "Sure? Tap again") : (id ? "Keluar Akun" : "Sign Out"), asked))
        {
            if (!asked) { sure = GetTime(); press.armed = false; }
            else { sure = -9; { const std::lock_guard<std::mutex> g(account.m); account.token.clear(); account.name.clear(); account.trophies = 0; std::remove(accountFile().c_str()); } goPage(spAccount); }
        }
        if (backKnob()) { sure = -9; goPage(spOnline); }
    }
    static void roomLeave(SetPage to) { goPage(to, [] { rr_net::partyClose(); rr_net::pick.want = 0; rr_net::pick.leave = 1; }); }
    static void roomPage() // who is here, what happens next, and one button for it at the right
    {
        pageBack(16, 70); const bool id = indo(); const rr_net::PartyView v = rr_net::party(); const bool lan = rr_net::lanRoom; const SetPage up = lan ? spLan : spOnline;
        const bool quick = v.quick || v.code == "QUICK"; const std::string title = quick ? (id ? "Kompetitif" : "Competitive") : lan ? std::string(id ? "Kamar LAN" : "LAN Room") : (id ? "Kamar " : "Room ") + v.code;
        if (v.state != 1)
        {
            pageTitle(title.c_str());
            const char *why = lan ? (lanFailed ? (id ? "Tidak bisa membuka kamar. Tutup game lalu coba lagi." : "The room cannot be opened. Close the game and try again.") : v.state == 0 ? (id ? "Menghubungi tuan rumah..." : "Calling the host...")
                                     : v.state == -1 ? (id ? "Tuan rumah sudah menutup kamar." : "The host has closed the room.") : v.state == -2 ? (id ? "Kamar penuh atau sudah mulai balapan." : "The room is full or already racing.")
                                     : v.state == -3 ? (id ? "Versi game kalian berbeda. Perbarui dulu game-nya." : "Your games differ. Update the game first.") : (id ? "HP tuan rumah tidak menjawab. Cek Wi-Fi atau hotspotnya." : "The host's phone does not answer. Check the Wi-Fi or hotspot."))
                            : v.state == 0 ? (id ? "Menghubungi server..." : "Calling the server...") : v.state == -1 ? (id ? "Kamar tidak ditemukan. Cek lagi kodenya." : "No such room. Check the code.")
                            : v.state == -2 ? (id ? "Kamar penuh atau sudah mulai balapan." : "The room is full or already racing.") : v.state == -3 ? (id ? "Versi game kalian berbeda. Perbarui dulu game-nya." : "Your games differ. Update the game first.")
                                            : (id ? "Server tidak menjawab. Cek internetmu." : "The server does not answer. Check your internet.");
            say(why, W / 2, 0.45f * H, 0.052f * H, v.state < 0 ? kBad : WHITE, true);
            if (v.state < 0 && nextKnob(id ? "Coba Lagi" : "Try Again"))
            {
                if (lan) { if (online.host) { rr_net::partyClose(); lanEnter("", newCode()); } else goPage(spLanFind, [] { rr_net::partyClose(); rr_net::lanFind(gameCrc()); }); }
                else if (quick || online.host) { rr_net::partyClose(); roomEnter(quick); }
                else goPage(spJoin, [] { rr_net::partyClose(); online.join.clear(); online.typing = 1; ime::show(""); });
                return;
            }
            if (backKnob()) roomLeave(up);
            return;
        }
        const int players = int(v.members.size()), bots = std::min(v.bots, 8 - players); bool ready = false; for (const auto &m : v.members) if (m.seat == v.seat) ready = m.ready;
        const bool host = v.seat == 0 && !v.quick; char t[96];
        // the top: the code as large as it can be read out, and what is being waited for
        if (quick || lan) say(title.c_str(), W / 2, 0.095f * H, 0.072f * H, kYellow, true);
        else { const char *l = id ? "Kode kamar:" : "Room code:"; const float a = wordWidth(l, 0.050f * H), b = wordWidth(v.code.c_str(), 0.105f * H), x = W / 2 - (a + b + 0.04f * H) / 2; say(l, x, 0.100f * H, 0.050f * H, WHITE); say(v.code.c_str(), x + a + 0.04f * H, 0.095f * H, 0.105f * H, kYellow); }
        std::string now;
        if (v.phase == 2) now = id ? "Menunggu yang lain selesai balapan..." : "Waiting for the others to finish...";
        else if (v.phase == 1) { std::snprintf(t, sizeof t, id ? "Waktunya pilih mobil: %d detik lagi." : "Time to pick a car: %d seconds left.", v.left); now = t; }
        else if (quick && players < 2) now = id ? "Mencari pemain lain..." : "Looking for other players...";
        else if (quick) { std::snprintf(t, sizeof t, id ? "Mulai dalam %d detik, atau begitu semua siap." : "Starts in %d seconds, or once all are ready.", v.left); now = t; }
        else if (host) now = players < 2 ? lan ? (id ? "Di HP temanmu: Mabar > LAN > Cari Kamar." : "On your friends' phones: Multiplayer > LAN > Find a Room.") : (id ? "Kirim kode ini ke temanmu, lalu tunggu dia masuk." : "Send this code to your friends and wait for them.") : (id ? "Semua sudah masuk? Tekan Mulai." : "Is everyone here? Press Start.");
        else now = id ? "Menunggu tuan rumah memulai..." : "Waiting for the host to start...";
        say(now.c_str(), W / 2, 0.195f * H, 0.044f * H, WHITE, true);
        const float left = W / 2 - 0.62f * H, name = left + 0.10f * H, state = W / 2 + 0.20f * H, rowH = 0.056f * H, size = 0.046f * H; float y = 0.275f * H; int row = 0;
        DrawRectangleRounded({left - 0.05f * H, y - rowH * 0.72f, 1.34f * H, rowH * 8 + rowH * 0.44f}, 0.05f, 8, Color{4, 4, 26, 120});
        for (const auto &m : v.members)
        {
            const Color c = m.seat == v.seat ? kYellow : WHITE; say(std::to_string(++row).c_str(), left, y, size, c); say(m.name.c_str(), name, y, size, c);
            const std::string s = v.phase == 1 ? (m.ready ? roomCarName(m.car) : std::string(id ? "memilih mobil..." : "picking a car...")) : quick ? std::string(m.ready ? (id ? "SIAP" : "READY") : (id ? "belum siap" : "not ready")) : std::string(m.seat == 0 ? (id ? "tuan rumah" : "host") : (id ? "sudah masuk" : "is here"));
            sayFit(s, state, y, size, 0.44f * H, m.ready || (!quick && v.phase != 1) ? Color{140, 240, 140, 255} : kDim); y += rowH;
        }
        for (int i = 0; row < 8; ++i, y += rowH)
        {
            const bool bot = i < bots; const Color c{170, 174, 200, uint8_t(bot ? 255 : 120)}; say(std::to_string(++row).c_str(), left, y, size, c); say(bot ? "Bot" : (id ? "kosong" : "free"), name, y, size, c);
        }
        if (v.phase == 0 && !quick)
        {
            const float sy = 0.745f * H, sh = 0.070f * H;
            if (const int d = stepper({W / 2 - 0.66f * H, sy, 0.62f * H, sh}, id ? "Bot" : "Bots", std::to_string(bots), host)) rr_net::partyBots((v.bots + d + 7) % 7);
            if (const int d = stepper({W / 2 + 0.04f * H, sy, 0.62f * H, sh}, id ? "Putaran" : "Laps", std::to_string(v.laps), host)) rr_net::partyLaps((v.laps - 1 + d + 9) % 9 + 1);
        }
        if (v.phase == 1) { if (nextKnob(id ? "Pilih Mobil" : "Pick a Car")) nativeOpen(); }
        else if (v.phase == 0 && quick) { if (nextKnob(ready ? (id ? "Batal Siap" : "Not Ready") : (id ? "Siap" : "Ready"), !ready)) { rr_net::partyReady(!ready); press.armed = false; } }
        else if (v.phase == 0 && host && players >= 2) { if (nextKnob(id ? "Mulai" : "Start")) { rr_net::partyGo(); press.armed = false; } }
        if (setPage == spRoom && frontSettings && backKnob()) roomLeave(up);
    }
    static void lanPage()
    {
        onlineRead(); pageBack(14, 50); const bool id = indo(); auto &o = online;
        if (ime::open && o.typing == 2)
        {
            std::string c; for (const char x : ime::current()) if ((std::isalnum(static_cast<unsigned char>(x)) || x == '-' || x == '_' || x == '.') && c.size() < 11) c += x;
            if (c != o.name) { o.name = c; if (!signedIn()) if (FILE *f = std::fopen(nameFile().c_str(), "wb")) { std::fputs(c.c_str(), f); std::fclose(f); } }
        }
        const int hit = choices({{id ? "Buat Kamar" : "Make a Room", id ? "Kamu tuan rumahnya. Sampai 7 teman bisa masuk." : "You are the host. Up to 7 friends can come in."},
                                 {id ? "Cari Kamar" : "Find a Room", id ? "Temanmu sudah membuat kamar? Cari di sini." : "Has your friend made a room? Find it here."},
                                 {id ? "Nama" : "Name", (o.name.empty() ? std::string(id ? "Ketuk untuk mengetik namamu" : "Tap to type your name") : o.name) + (ime::open ? "_" : "")}}, 0.24f * H, pageX());
        if (hit == 0) lanEnter("", newCode());
        if (hit == 1) goPage(spLanFind, [] { rr_net::lanFind(gameCrc()); });
        if (hit == 2) { if (signedIn()) {} else if (ime::open) ime::hide(); else { o.typing = 2; ime::show(o.name); } press.armed = false; } // an account's name stays
        if (hit < 0 && backKnob()) goPage(spMabar);
    }
    static void lanFindPage() // the rooms on this Wi-Fi, as they are found
    {
        pageBack(2, 110); const bool id = indo(); pageTitle(id ? "Cari Kamar" : "Find a Room"); const auto hosts = rr_net::lanHosts(); std::vector<Choice> rows;
        for (const auto &h : hosts)
            rows.push_back({h.name, !h.same ? std::string(id ? "Versi game-nya berbeda." : "Another game version.") : std::to_string(h.players) + (id ? " dari 8 pemain. " : " of 8 players. ")
                                    + (h.phase ? (id ? "Sedang balapan, tunggu selesai." : "Racing now, wait for the end.") : h.players >= 8 ? (id ? "Penuh." : "Full.") : (id ? "Ketuk untuk masuk." : "Tap to come in."))});
        if (rows.empty())
        {
            say(id ? "Mencari kamar temanmu..." : "Looking for your friend's room...", W / 2, 0.40f * H, 0.052f * H, WHITE, true);
            say(id ? "Belum muncul? Pastikan temanmu sudah menekan Buat Kamar," : "Not there? Your friend must have pressed Make a Room,", W / 2, 0.50f * H, 0.040f * H, kDim, true);
            say(id ? "dan semua HP di Wi-Fi atau hotspot yang sama." : "and all phones must be on one Wi-Fi or hotspot.", W / 2, 0.555f * H, 0.040f * H, kDim, true);
        }
        else if (const int hit = choices(rows, 0.24f * H, pageX()); hit >= 0 && hosts[size_t(hit)].same && !hosts[size_t(hit)].phase && hosts[size_t(hit)].players < 8) { const auto h = hosts[size_t(hit)]; lanEnter(h.address, h.code); return; }
        if (backKnob()) goPage(spLan, [] { rr_net::lanClose(); });
    }
    static bool onlinePage1()
    {
        switch (setPage)
        {
        case spMabar: focusPage(12100); mabarPage(); return true;
        case spOnline: focusPage(12101); onlinePage(); return true;
        case spAccount: focusPage(12102); accountPage(); return true;
        case spJoin: focusPage(12103); joinPage(); return true;
        case spBoard: focusPage(12104); boardPage(); return true;
        case spMe: focusPage(12105); mePage(); return true;
        case spRoom: focusPage(12106); roomPage(); return true;
        case spLan: focusPage(12107); lanPage(); return true;
        case spLanFind: focusPage(12108); lanFindPage(); return true;
        default: return false;
        }
    }
    static bool onlinePages() { return onlinePage1(); } // from settingsList, every picture: whether the page is one of these
