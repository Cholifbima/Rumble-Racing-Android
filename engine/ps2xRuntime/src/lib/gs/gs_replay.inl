// local: replays a GS capture. PS2_GS_REPLAY=file PS2_GS_REPLAY_LOOPS=n PS2_GS_REPLAY_OUT=file.ppm
std::unique_ptr<GSRasterBackend> CreateDiligentGSBackend(const char *api);
int RunGSReplay(const char *file)
{
    const auto env = [](const char *n, const char *d) { const char *p = std::getenv(n); return p && *p ? p : d; };
    FILE *f = std::fopen(file, "rb");
    if (!f) { std::fprintf(stderr, "replay: cannot open %s\n", file); return 2; }
    struct Op { uint32_t kind; std::vector<uint8_t> data; };
    std::vector<Op> ops; std::vector<uint8_t> vram(4u << 20);
    uint32_t head[2];
    while (std::fread(head, 1, 8, f) == 8)
    {
        Op op{head[0], std::vector<uint8_t>(head[1])};
        if (std::fread(op.data.data(), 1, head[1], f) != head[1]) break;
        if (op.kind == 0) vram = op.data; else ops.push_back(std::move(op));
    }
    std::fclose(f);
    auto gs = CreateDiligentGSBackend(env("PS2_GS_GPU", "vulkan"));
    gs->Initialize(vram.data(), uint32_t(vram.size()));
    PresentationFrame shown; GSPresentationRequest last{};
    uint64_t presents = 0, got = 0; std::vector<uint8_t> sink(65536);
    const int loops = std::atoi(env("PS2_GS_REPLAY_LOOPS", "1"));
    auto start = std::chrono::steady_clock::now();
    for (int loop = 0; loop < loops; ++loop)
    {
        if (loop == 1) { start = std::chrono::steady_clock::now(); presents = got = 0; }
        for (auto &op : ops)
        {
            switch (op.kind)
            {
            case 1:
                if (static FILE *dump = std::getenv("PS2_GS_REPLAY_DUMP") ? std::fopen(std::getenv("PS2_GS_REPLAY_DUMP"), "w") : nullptr; dump && loop == 0) // PS2_GS_REPLAY_DUMP=file: one line per primitive of the first pass (context, scissor, offset, place, texture)
                    for (size_t i = 0; i < op.data.size() / sizeof(GSPrimitiveBatch); ++i)
                    {
                        const auto &b = reinterpret_cast<const GSPrimitiveBatch *>(op.data.data())[i]; const auto &c = b.state.context;
                        std::fprintf(dump, "p%llu ctx%d prim%d tme%d fbp%x sc %u-%u,%u-%u of %u,%u xy %.0f,%.0f-%.0f,%.0f tbp%x %ux%u rgba %u,%u,%u,%u\n", (unsigned long long)presents, int(b.state.prim.ctxt), int(b.state.prim.type), b.state.prim.tme, c.frame.fbp, c.scissor.x0, c.scissor.x1, c.scissor.y0, c.scissor.y1, c.xyoffset.ofx >> 4, c.xyoffset.ofy >> 4,
                            b.vertices[0].x, b.vertices[0].y, b.vertices[1].x, b.vertices[1].y, c.tex0.tbp0, b.state.textureWidth, b.state.textureHeight, b.vertices[1].r, b.vertices[1].g, b.vertices[1].b, b.vertices[1].a);
                    }
                gs->SubmitBatch({reinterpret_cast<const GSPrimitiveBatch *>(op.data.data()), op.data.size() / sizeof(GSPrimitiveBatch)}); break;
            case 2: gs->BeginTransfer(*reinterpret_cast<const GSTransferCommand *>(op.data.data())); break;
            case 3: gs->UploadImage(op.data.data(), uint32_t(op.data.size())); break;
            case 4: gs->Flush(); break;
            case 5: gs->TextureFlush(); break;
            case 6: gs->Sync(GSSyncReason(op.data[0])); break;
            case 7:
            {
                last = *reinterpret_cast<const GSPresentationRequest *>(op.data.data());
                PresentationFrame frame = gs->Present(last);
                ++presents;
                for (int spin = 0; frame.pending && spin < 4000 && std::getenv("PS2_GS_REPLAY_WAIT"); ++spin) { std::this_thread::sleep_for(std::chrono::microseconds(250)); frame = gs->Present(last); }
                if (frame) { shown = std::move(frame); ++got; }
                break;
            }
            case 8: { struct S { GSContext c; uint32_t rgba; }; auto *s = reinterpret_cast<const S *>(op.data.data()); gs->ClearFramebuffer(s->c, s->rgba); break; }
            case 9: gs->ConsumeLocalToHostBytes(sink.data(), std::min<uint32_t>(*reinterpret_cast<const uint32_t *>(op.data.data()), uint32_t(sink.size()))); break;
            case 11: { auto *a = reinterpret_cast<const uint32_t *>(op.data.data()); gs->WriteVram(a[0], a[1], a[2], a[3], a[4], a[5]); break; }
            }
        }
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    for (int i = 0; i < 400; ++i) // settle the deferred image of the last field
    {
        PresentationFrame frame = gs->Present(last);
        if (frame) shown = std::move(frame);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        if (i > 60 && shown) break;
    }
    char line[200];
    std::snprintf(line, sizeof line, "replay: %.3f ms/frame, %llu presents, %llu images, %ux%u", ms / std::max<uint64_t>(presents, 1),
        (unsigned long long)presents, (unsigned long long)got, shown.width, shown.height);
    std::fprintf(stderr, "%s\n", line);
    if (FILE *o = std::fopen(env("PS2_GS_REPLAY_OUT", "replay.ppm"), "wb"))
    {
        std::fprintf(o, "P6\n# %s\n%u %u\n255\n", line, shown.width, shown.height);
        for (uint32_t y = 0; y < shown.height; ++y)
            for (uint32_t x = 0; x < shown.width; ++x) std::fwrite(shown.pixels.data() + (size_t(y) * shown.stride + x) * 4, 1, 3, o);
        std::fclose(o);
    }
    std::fflush(nullptr);
    std::_Exit(0);
}
