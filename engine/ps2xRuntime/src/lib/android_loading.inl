    // local: the words of the loading pictures, drawn over them (the painted ones are taken out by tools/wideload.py). Included by android_touch.inl.
    struct Hint { int picture; const char *id, *en; };
    static void loadingWords()
    {
        const int which = rr_lang::loading;
        // The game loads while this picture is up and draws it again only now and then (owner phone: gaps of seconds, the screen
        // keeps the last picture), so the words come once the picture has been drawn after the help file was read and stay until
        // the race clears rr_lang::loading; the game's black sheet fades them (below). A picture from before (the track's) does not count.
        static int had = 0; static uint32_t since = 0; static bool seen = false; static float level = 0;
        if (which != had) { had = which; since = rr_touch::now(); seen = false; level = 0; }
        if (const uint32_t full = rr_touch::fullShown.load(); which && full && int32_t(full - since) > 0) seen = true;
        if (!which || !rr_touch::menuFiles.load() || !seen) return; // pictures made on the phone keep their own words
        static const std::vector<Hint> all[13] = {{},
            {{0, "Kiri: tombol panah untuk setir", "Left: the arrows steer"}, {0, "Kanan: gas, rem, drift, klakson, spion", "Right: gas, brake, drift, horn, mirror"}, {0, "Ketuk ikon Power-Up untuk memakainya,|geser ke bawah untuk melempar ke belakang", "Tap a Power-Up to use it,|slide it down to throw it behind you"},
             {-1, "Tip: Letak semua tombol bisa diubah lewat menu jeda.", "Tip: The pause menu lets you move every button."}}, {}, {},
            {{65, "Bad Gas - Bikin mesin lawan mogok-mogokan.", "Bad Gas - Give 'em a little engine trouble."}, {67, "Freeze - Bekukan lawan sampai menggigil.", "Freeze - Chill 'em to the bone."}, {68, "Bomb - Ledakkan lawan dengan granat ini.", "Bomb - Show 'em your explosive side."},
             {-1, "Tip: Pakai tombol reset untuk cepat kembali ke jalan.", "Tip: Reset quickly puts you back on the road."}},
            {{74, "Oil Slick - Bikin ban lawan selip.", "Oil Slick - Grease their wheels."}, {81, "Twister - Kirim angin topan mengejar lawan.", "Twister - Send a storm after them."}, {72, "Landslide - Hujani lawan dengan batu.", "Landslide - A rock show they won't forget."},
             {-1, "Tip: Ikuti Twister dari dekat supaya bertahan lebih lama.", "Tip: Stay close behind your Twister to keep it alive."}},
            {{70, "Joker - Bisa untung, bisa buntung. Lagi hoki?", "Joker - It can help or hurt. Feeling lucky?"}, {66, "Big Hit - Pasang di bemper dan seruduk semuanya.", "Big Hit - Bowl right through them."},
             {-1, "Tip: Ada Power-Up yang membatalkan Power-Up lain.", "Tip: Some Power-Ups cancel others."}},
            {{73, "Nitro - Dorongan ekstra saat butuh ngebut.", "Nitro - An extra boost of speed."}, {75, "Invincible - Kebal dari semua bahaya di jalan.", "Invincible - Protection from road hazards."}, {77, "Shockwave - Lempar lawan dengan ledakan supersonik.", "Shockwave - Send opponents flying."},
             {-1, "Tip: Sering-sering stunt untuk dapat dorongan ekstra.", "Tip: Stunt whenever you can for an extra boost."}},
            {{65, "Bad Gas - Bikin mesin lawan mogok-mogokan.", "Bad Gas - Give 'em a little engine trouble."}, {74, "Oil Slick - Bikin ban lawan selip.", "Oil Slick - Grease their wheels."}, {79, "Super Traction - Ban makin menggigit jalan.", "Super Traction - A little extra grip."},
             {-1, "Tip: Banyak Power-Up bisa dijatuhkan ke belakang.", "Tip: Most Power-Ups can be dropped behind you."}},
            {{0, "Saat di udara, pakai kontrol Stunt|dan arahkan mobil sesukamu.", "In the air, use the Stunt control|and turn the car any way you like."}, {0, "Makin banyak stunt dalam satu lompatan,|makin besar poinnya.", "More stunts in a single jump|earn higher points."},
             {-1, "Tip: Jangan mulai stunt saat ban masih di tanah.", "Tip: Start your stunt once the tires leave the ground."}}, {}, {},
            {{0, "Balik arah dan gabungkan stunt|untuk poin besar.", "Reverse direction and combine stunts|for big points."}, {0, "Kumpulkan Stop Watch|untuk menambah waktu.", "Collect Stop Watches|for more time."},
             {-1, "Tip: Jangan balapan ke satu arah saja.", "Tip: Don't race in one direction only."}}};
        // Fade with the game's black sheet while it changes (a fade). The loading picture also has a steady black sheet that darkens
        // nothing (owner phone: words gone while the picture was fully up), so a sheet that keeps its strength does not count.
        // The game's black sheets are drawn only while it fades in and out (owner phone log: none while it loads, the screen keeps
        // the last picture; their strength jumps about). So the words come in once the sheets stop and go when they start again.
        const bool quiet = rr_touch::now() - rr_touch::coverShown.load() > 200;
        level = std::clamp(level + (quiet ? 1.f : -1.f) * GetFrameTime() / 0.25f, 0.f, 1.f);
        const float shown = level;
        if (shown <= 0.01f) return;
        const auto &list = all[which <= 3 ? 1 : which >= 9 && which <= 11 ? 9 : which];
        italic = true; int n = 0, count = 0;
        for (const auto &h : list) count += h.picture >= 0;
        for (const auto &h : list)
        {
            const std::string text = rr_lang::indonesian() ? h.id : h.en;
            if (h.picture < 0) { say(text.c_str(), W / 2, 0.86f * H, 0.046f * H, Fade(kYellow, shown), true); continue; }
            const bool pic = h.picture > 0; const float y = 0.20f * H + 0.40f * H * (float(n++) + 0.5f) / float(count), size = 0.054f * H, x = W / 2 - 0.52f * H;
            if (pic) show(find(h.picture), {}, x, y, 0.105f * H, 0, uint8_t(255 * shown));
            const size_t cut = text.find('|');
            const auto line = [&](const std::string &t, float at) { if (pic) say(t.c_str(), x + 0.085f * H, at, size, Fade(WHITE, shown)); else say(t.c_str(), W / 2, at, size, Fade(WHITE, shown), true); };
            if (cut == text.npos) line(text, y); else { line(text.substr(0, cut), y - 0.032f * H); line(text.substr(cut + 1), y + 0.032f * H); }
        }
        italic = false;
    }
