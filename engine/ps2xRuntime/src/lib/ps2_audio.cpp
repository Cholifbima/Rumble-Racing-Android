#include "rr_gfx.h"
#include <cmath>
#include <string>
#include <cstdlib>
#include <cstdio>
#include "runtime/ps2_audio.h"
#include "runtime/ps2_audio_reverb.h"
#include "runtime/ps2_memory.h"
#include "ps2_host_backend.h"
#include <cstring>
#include <vector>
#include <deque>
#include <array>
#include <algorithm>

namespace
{
    std::vector<uint8_t> buildWavFromPcm(const int16_t *pcm, size_t sampleCount, uint32_t sampleRate)
    {
        const uint32_t dataSize = static_cast<uint32_t>(sampleCount * 2);
        const uint32_t fileSize = 36 + dataSize;
        std::vector<uint8_t> wav(8 + fileSize);

        uint8_t *p = wav.data();
        p[0] = 'R';
        p[1] = 'I';
        p[2] = 'F';
        p[3] = 'F';
        p[4] = static_cast<uint8_t>(fileSize);
        p[5] = static_cast<uint8_t>(fileSize >> 8);
        p[6] = static_cast<uint8_t>(fileSize >> 16);
        p[7] = static_cast<uint8_t>(fileSize >> 24);
        p[8] = 'W';
        p[9] = 'A';
        p[10] = 'V';
        p[11] = 'E';
        p[12] = 'f';
        p[13] = 'm';
        p[14] = 't';
        p[15] = ' ';
        p[16] = 16;
        p[17] = 0;
        p[18] = 0;
        p[19] = 0;
        p[20] = 1;
        p[21] = 0;
        p[22] = 1;
        p[23] = 0;
        p[24] = static_cast<uint8_t>(sampleRate);
        p[25] = static_cast<uint8_t>(sampleRate >> 8);
        p[26] = static_cast<uint8_t>(sampleRate >> 16);
        p[27] = static_cast<uint8_t>(sampleRate >> 24);
        const uint32_t byteRate = sampleRate * 2;
        p[28] = static_cast<uint8_t>(byteRate);
        p[29] = static_cast<uint8_t>(byteRate >> 8);
        p[30] = static_cast<uint8_t>(byteRate >> 16);
        p[31] = static_cast<uint8_t>(byteRate >> 24);
        p[32] = 2;
        p[33] = 0;
        p[34] = 16;
        p[35] = 0;
        p[36] = 'd';
        p[37] = 'a';
        p[38] = 't';
        p[39] = 'a';
        p[40] = static_cast<uint8_t>(dataSize);
        p[41] = static_cast<uint8_t>(dataSize >> 8);
        p[42] = static_cast<uint8_t>(dataSize >> 16);
        p[43] = static_cast<uint8_t>(dataSize >> 24);
        std::memcpy(p + 44, pcm, dataSize);
        return wav;
    }
}

namespace ps2_vag
{
    bool decode(const uint8_t *data, uint32_t sizeBytes,
                std::vector<int16_t> &outPcm, uint32_t &outSampleRate);
}

// PS2_TEST_PCM=name (tests): what goes to the sound device, as raw 16-bit stereo: name.voices (48 kHz) and name.stream (music, films).
static void pcmDump(int which, const int16_t *samples, uint32_t frames)
{
    static const char *name = std::getenv("PS2_TEST_PCM"); static std::FILE *files[2]{};
    if (!name) return;
    if (!files[which]) files[which] = std::fopen((std::string(name) + (which ? ".stream" : ".voices")).c_str(), "wb");
    if (files[which]) std::fwrite(samples, 4, frames, files[which]);
}

// The Loudness setting. The game's own mix is quiet for a phone (a race -18 LUFS, films -23; phone games sit near -14, #377):
// louder by a fixed gain, and the peaks that would go over are turned down smoothly instead of being cut off.
struct Louder
{
    float level = 0.f, turned = 1.f;
    void run(int16_t *samples, uint32_t frames, uint32_t rate, float extraDb)
    {
        static constexpr float kDb[3] = {0.f, 5.f, 9.f};
        const int how = std::clamp(rr_gfx::get(rr_gfx::gLoud), 0, 2);
        if (!how) { level = 0.f; turned = 1.f; return; }
        const float gain = std::pow(10.f, (kDb[how] + extraDb) / 20.f), top = 29000.f;
        const float fall = std::exp(-1.f / (0.12f * float(rate))), down = 1.f - std::exp(-1.f / (0.0008f * float(rate)));
        for (uint32_t i = 0; i < frames; ++i)
        {
            const float l = samples[i * 2] * gain, r = samples[i * 2 + 1] * gain;
            level = std::max(std::max(std::fabs(l), std::fabs(r)), level * fall);
            const float want = level > top ? top / level : 1.f;
            turned = want < turned ? turned + (want - turned) * down : want;
            const auto soft = [](float v) { const float a = std::fabs(v); if (a <= 29000.f) return v; const float o = 29000.f + 3700.f * (1.f - std::exp(-(a - 29000.f) / 3700.f)); return v < 0 ? -o : o; };
            samples[i * 2] = int16_t(soft(l * turned)); samples[i * 2 + 1] = int16_t(soft(r * turned));
        }
    }
};

struct PS2AudioBackend::Impl
{
    struct TrackedSound
    {
        Sound snd;
        uint32_t sampleKey;
    };
    std::vector<TrackedSound> activeSounds;
    AudioStream stream{};
    Louder louder[2];
    std::deque<std::vector<int16_t>> pcm;
    size_t pcmOffset = 0;
    uint32_t rate = 0;
    uint64_t generation = 0, loadedGeneration = 0, submittedFrames = 0;
    uint8_t volume = 128;
    bool mono = false, requested = false, failed = false;
    static constexpr uint32_t kOutputFrames = 1024;
    struct PcmVoice
    {
        std::shared_ptr<const std::vector<int16_t>> pcm;
        size_t offset = 0;
        std::shared_ptr<const std::vector<int16_t>> loop;
        uint32_t loopStart = 0;
        bool repeats = true;
        uint64_t phase = 0; // Source position in Q12, retained across updates.
        uint16_t pitch = 0, adsr1 = 0, adsr2 = 0;
        int16_t left = 0, right = 0;
        int envelopeLevel = 0, envelopePhase = 0, envelopeCounter = 0;

        // local: one sample of envelope; returns how many samples after it keep this level.
        uint32_t stepEnvelope()
        {
            int increment = envelopeStep(true);
            if ((envelopePhase == 0 && envelopeLevel == 32767) ||
                (envelopePhase == 1 && envelopeLevel <= int(((adsr1 & 15) + 1) * 0x800))) return 0;
            increment = envelopeStep(false);
            return increment ? uint32_t(0x7fff - envelopeCounter) / uint32_t(increment) : 0x7fffffffu;
        }
        int envelopeStep(bool apply)
        {
            // Same provisional envelope model used for existing bank one-shots.
            // Linear interpolation is not hardware-exact SPU Gaussian mixing.
            const int shift = envelopePhase == 0 ? (adsr1 >> 10) & 31 :
                envelopePhase == 1 ? (adsr1 >> 4) & 15 : (adsr2 >> 8) & 31;
            const int step = envelopePhase == 0 ? (adsr1 >> 8) & 3 :
                envelopePhase == 1 ? 0 : (adsr2 >> 6) & 3;
            const bool decreasing = envelopePhase == 1 || (envelopePhase == 2 && (adsr2 & 0x4000));
            const bool exponential = envelopePhase == 1 || ((envelopePhase == 0 ? adsr1 : adsr2) & 0x8000);
            int delta = (decreasing ? -8 + step : 7 - step) * (1 << std::max(0, 11 - shift));
            int increment = 0x8000 >> std::max(0, shift - 11);
            if (exponential && !decreasing && envelopeLevel > 0x6000)
            {
                delta /= shift < 10 ? 4 : shift == 10 ? 2 : 1;
                increment /= shift >= 11 ? 4 : shift == 10 ? 2 : 1;
            }
            else if (exponential && decreasing) delta = (delta * envelopeLevel) >> 15;
            if (envelopePhase == 1 || shift * 4 + step != 127) increment = std::max(increment, 1);
            if (!apply) return increment;
            envelopeCounter += increment;
            if (envelopeCounter >= 0x8000)
            {
                envelopeCounter -= 0x8000;
                envelopeLevel = std::clamp(envelopeLevel + delta, 0, 32767);
            }
            if ((envelopePhase == 0 && envelopeLevel == 32767) ||
                (envelopePhase == 1 && envelopeLevel <= int(((adsr1 & 15) + 1) * 0x800)))
            { ++envelopePhase; envelopeCounter = 0; }
            return increment;
        }
        int readSample(uint64_t start, uint64_t end)
        {
            const size_t index = size_t(phase >> 12);
            const size_t next = index + 1 < loop->size() ? index + 1 : repeats ? loopStart : index;
            const int fraction = int(phase & 0xfff);
            const int sample = ((*loop)[index] * (4096 - fraction) + (*loop)[next] * fraction) / 4096;
            phase += pitch;
            if (repeats && phase >= end) phase = start + (phase - end) % (end - start);
            return int((int64_t(sample) * envelopeLevel) >> 15);
        }
    };
    std::array<PcmVoice, 64> voices{};
    std::array<std::unique_ptr<PS2ReverbProcessor>, 2> reverbs;
    std::array<ps2x::iop::PcmReverbUpdate, 2> reverbControls{};
    AudioStream voiceStream{};
    bool voicesRequested = false, voicesFailed = false;
    uint64_t voiceSubmittedFrames = 0;
    uint64_t voiceGeneration = 0, loadedVoiceGeneration = 0;

    // local: voice by voice instead of sample by sample. Same sums; silent voices cost nothing.
    std::vector<int32_t> mix; // left, right, then per bus: send left/right, external left/right
    uint32_t readVoices(int16_t *output, uint32_t capacity)
    {
        mix.assign(size_t(capacity) * 10, 0);
        const auto track = [&](unsigned index) { return mix.data() + size_t(index) * capacity; };
        uint32_t frames = 0;
        for (unsigned index = 0; index < voices.size(); ++index)
        {
            if (!voices[index].loop && !voices[index].pcm) continue;
            int32_t *lefts[5]{track(0)}, *rights[5]{track(1)};
            unsigned leftCount = 1, rightCount = 1;
            const uint64_t bit = uint64_t(1) << index;
            for (unsigned bus = 0; bus < reverbs.size(); ++bus)
            {
                if (reverbControls[bus].sendLeft & bit) lefts[leftCount++] = track(2 + bus * 4);
                if (reverbControls[bus].sendRight & bit) rights[rightCount++] = track(3 + bus * 4);
                if (reverbControls[bus].externalLeft & bit) lefts[leftCount++] = track(4 + bus * 4);
                if (reverbControls[bus].externalRight & bit) rights[rightCount++] = track(5 + bus * 4);
            }
            PcmVoice voice = std::move(voices[index]); // a local copy stays in registers
            uint32_t frame = 0;
            bool ended = false;
            const uint64_t finish = voice.loop && !voice.repeats ? uint64_t(voice.loop->size()) << 12 : ~uint64_t(0);
            const uint64_t loopEnd = voice.loop ? uint64_t(voice.loop->size()) << 12 : 0, loopBegin = uint64_t(voice.loopStart) << 12;
            uint32_t steady = 0; // samples still at this envelope level
            int increment = 0;
            for (; frame < capacity && !ended; ++frame)
            {
                int32_t voiceLeft, voiceRight;
                if (voice.loop)
                {
                    if (steady) { --steady; voice.envelopeCounter += increment; }
                    else { steady = voice.stepEnvelope(); increment = steady ? voice.envelopeStep(false) : 0; }
                    const int sample = voice.readSample(loopBegin, loopEnd);
                    voiceLeft = int((int64_t(sample) * voice.left) >> 15);
                    voiceRight = int((int64_t(sample) * voice.right) >> 15);
                    ended = voice.phase >= finish;
                }
                else
                {
                    voiceLeft = (*voice.pcm)[voice.offset++];
                    voiceRight = (*voice.pcm)[voice.offset++];
                    ended = voice.offset == voice.pcm->size();
                }
                for (unsigned i = 0; i < leftCount; ++i) lefts[i][frame] += voiceLeft;
                for (unsigned i = 0; i < rightCount; ++i) rights[i][frame] += voiceRight;
            }
            voices[index] = ended ? PcmVoice{} : std::move(voice);
            frames = std::max(frames, frame);
        }
        for (unsigned bus = 0; bus < reverbs.size(); ++bus)
        {
            if (!reverbs[bus]) continue;
            const auto &control = reverbControls[bus];
            int32_t *left = track(0), *right = track(1);
            const int32_t *t = track(2 + bus * 4);
            for (uint32_t frame = 0; frame < capacity; ++frame)
            {
                int32_t send[2]{t[frame], t[capacity + frame]};
                for (unsigned side = 0; side < 2; ++side)
                    send[side] += int((int64_t(std::clamp(t[size_t(2 + side) * capacity + frame], -32768, 32767)) * control.externalGain) >> 15);
                const auto wet = reverbs[bus]->processFrame(send[0], send[1], control.writeEnabled);
                left[frame] += int((int64_t(wet[0]) * control.depthLeft) >> 15);
                right[frame] += int((int64_t(wet[1]) * control.depthRight) >> 15);
            }
            frames = capacity; // A retained tail continues after the final voice finishes.
        }
        const int32_t *left = track(0), *right = track(1);
        for (uint32_t frame = 0; frame < capacity; ++frame)
        {
            output[frame * 2] = int16_t(std::clamp(left[frame], -32768, 32767));
            output[frame * 2 + 1] = int16_t(std::clamp(right[frame], -32768, 32767));
        }
        return frames;
    }

    uint32_t read(int16_t *output, uint32_t capacity)
    {
        std::fill_n(output, size_t(capacity) * 2, int16_t(0));
        uint32_t frames = 0;
        while (frames < capacity && !pcm.empty())
        {
            const auto &chunk = pcm.front();
            int left = chunk[pcmOffset++];
            int right = chunk[pcmOffset++];
            if (mono) left = right = left + right;
            output[frames * 2] = static_cast<int16_t>(std::clamp(left * volume / 128, -32768, 32767));
            output[frames * 2 + 1] = static_cast<int16_t>(std::clamp(right * volume / 128, -32768, 32767));
            ++frames;
            if (pcmOffset == chunk.size()) { pcm.pop_front(); pcmOffset = 0; }
        }
        return frames;
    }
};

void PS2AudioBackend::setAudioReady(bool ready)
{
    std::lock_guard lock(m_mutex);
    m_audioReady = ready;
}

bool PS2AudioBackend::beginStereoStream(uint32_t rate)
{
#if defined(PLATFORM_VITA)
    return false; // This platform has no streaming sink wired up yet.
#else
    std::lock_guard lock(m_mutex);
    if (!m_audioReady || m_impl->requested || rate < 8000 || rate > 96000) return false;
    m_impl->pcm.clear();
    m_impl->pcmOffset = 0;
    m_impl->rate = rate;
    m_impl->requested = true;
    m_impl->failed = false;
    m_impl->submittedFrames = 0;
    ++m_impl->generation;
    return true;
#endif
}

bool PS2AudioBackend::queueStereoStream(const int16_t *samples, uint32_t frames)
{
    std::lock_guard lock(m_mutex);
    if (!m_impl->requested || m_impl->failed || !samples || !frames || frames > 65536 || m_impl->pcm.size() >= 3)
        return false;
    m_impl->pcm.emplace_back(samples, samples + size_t(frames) * 2);
    return true;
}

void PS2AudioBackend::mixStereoStream(uint8_t volume, bool mono)
{
    std::lock_guard lock(m_mutex);
    m_impl->volume = std::min<uint8_t>(volume, 128);
    m_impl->mono = mono;
}

void PS2AudioBackend::stopStereoStream()
{
    std::lock_guard lock(m_mutex);
    m_impl->requested = false;
    m_impl->pcm.clear();
    m_impl->pcmOffset = 0;
}

uint64_t PS2AudioBackend::stereoFramesSubmitted()
{
    std::lock_guard lock(m_mutex);
    return m_impl->submittedFrames;
}

uint32_t PS2AudioBackend::stereoBlocksQueued()
{
    std::lock_guard lock(m_mutex);
    return static_cast<uint32_t>(m_impl->pcm.size());
}

uint32_t PS2AudioBackend::readStereoStream(int16_t *samples, uint32_t frames)
{
    if (!samples || !frames) return 0;
    std::lock_guard lock(m_mutex);
    return m_impl->read(samples, frames);
}

bool PS2AudioBackend::queuePcmVoices(const int16_t *samples, uint32_t frames, uint64_t mask)
{
#if defined(PLATFORM_VITA)
    return false;
#else
    std::lock_guard lock(m_mutex);
    if (!m_audioReady || m_impl->voicesFailed || !samples || !frames || frames > 65536 ||
        !mask || (mask >> 48)) return false;
    auto owned = std::make_shared<const std::vector<int16_t>>(samples, samples + size_t(frames) * 2);
    if (!m_impl->voicesRequested) ++m_impl->voiceGeneration;
    for (unsigned voice = 0; voice < 48; ++voice)
        if (mask & (uint64_t(1) << voice)) m_impl->voices[voice] = {owned, 0};
    m_impl->voicesRequested = true;
    return true;
#endif
}

bool PS2AudioBackend::queuePcmVoiceBatch(const std::array<std::vector<int16_t>, 64> &voices,
    const std::array<ps2x::iop::PcmLoopVoiceUpdate, 64> &loops,
        const std::array<ps2x::iop::PcmReverbUpdate, 2> &effects)
{
#if defined(PLATFORM_VITA)
    return false;
#else
    std::lock_guard lock(m_mutex);
    if (!m_audioReady || m_impl->voicesFailed) return false;
    using Action = ps2x::iop::PcmLoopVoiceUpdate::Action;
    using EffectAction = ps2x::iop::PcmReverbUpdate::Action;
    bool any = false;
    for (const auto &effect : effects)
    {
        if (effect.action == EffectAction::Keep || effect.action == EffectAction::Reset) continue;
        if (effect.action != EffectAction::Configure || !effect.wordCount ||
            effect.startWord >= PS2ReverbNetwork::kRamWords ||
            effect.wordCount > PS2ReverbNetwork::kRamWords - effect.startWord) return false;
    }
    // Validate every entry before allocating or touching a playing voice.
    for (size_t i = 0; i < voices.size(); ++i)
    {
        const auto &pcm = voices[i];
        const auto &loop = loops[i];
        if (pcm.size() % 2 || pcm.size() > 262144u * 2) return false;
        if (loop.action != Action::Keep && !pcm.empty()) return false;
        switch (loop.action)
        {
        case Action::Keep:
        case Action::Stop:
            if (!loop.samples.empty()) return false;
            break;
        case Action::Start:
            if (loop.samples.empty() || loop.samples.size() > 262144u || loop.loopStart >= loop.samples.size()) return false;
            if (!loop.repeats && loop.loopStart != 0) return false;
            break;
        case Action::Update:
            if (!loop.samples.empty() || m_impl->voices[i].pcm) return false;
            if (m_impl->voices[i].loop ? m_impl->voices[i].repeats != loop.repeats : loop.repeats) return false;
            break;
        default: return false;
        }
        if ((loop.action == Action::Start || loop.action == Action::Update) &&
            (loop.pitch > 0x3fff || loop.left < -0x4000 || loop.left > 0x3fff ||
             loop.right < -0x4000 || loop.right > 0x3fff)) return false;
    }
    auto next = m_impl->voices;
    for (unsigned voice = 0; voice < voices.size(); ++voice)
    {
        if (!voices[voice].empty())
        {
            next[voice] = {};
            next[voice].pcm = std::make_shared<const std::vector<int16_t>>(voices[voice]);
            any = true;
        }
        const auto &update = loops[voice];
        if (update.action == Action::Keep) continue;
        any = true;
        auto &target = next[voice];
        if (update.action == Action::Stop) { target = {}; continue; }
        // A finite voice may complete on the audio thread after the owner read
        // its active mask. Do not resurrect it or reject unrelated batch work.
        if (update.action == Action::Update && !target.loop) continue;
        if (update.action == Action::Start)
        {
            target = {};
            target.loop = std::make_shared<const std::vector<int16_t>>(update.samples);
            target.loopStart = update.loopStart;
            target.repeats = update.repeats;
            target.adsr1 = update.adsr1;
            target.adsr2 = update.adsr2;
        }
        target.pitch = update.pitch;
        target.left = update.left;
        target.right = update.right;
    }
    // Allocate new processors before committing any part of the transaction.
    // Existing processors retain their delay RAM and allocate nothing on update.
    std::array<std::unique_ptr<PS2ReverbProcessor>, 2> prepared;
    for (unsigned bus = 0; bus < effects.size(); ++bus)
    {
        const auto &effect = effects[bus];
        if (effect.action == EffectAction::Keep) continue;
        any = true;
        if (effect.action == EffectAction::Configure && !m_impl->reverbs[bus])
        {
            prepared[bus] = std::make_unique<PS2ReverbProcessor>();
            prepared[bus]->configure(effect.registers, effect.startWord, effect.wordCount, effect.clear);
        }
    }
    if (!any) return true;
    for (unsigned bus = 0; bus < effects.size(); ++bus)
    {
        const auto &effect = effects[bus];
        if (effect.action == EffectAction::Keep) continue;
        if (effect.action == EffectAction::Reset)
        {
            m_impl->reverbs[bus].reset();
            m_impl->reverbControls[bus] = {};
            continue;
        }
        if (prepared[bus]) m_impl->reverbs[bus] = std::move(prepared[bus]);
        else m_impl->reverbs[bus]->configure(effect.registers, effect.startWord, effect.wordCount, effect.clear);
        m_impl->reverbControls[bus] = effect;
    }
    if (!m_impl->voicesRequested) ++m_impl->voiceGeneration;
    m_impl->voices = std::move(next);
    m_impl->voicesRequested = true;
    return true;
#endif
}

uint64_t PS2AudioBackend::activePcmVoiceMask()
{
    std::lock_guard lock(m_mutex);
    uint64_t mask = 0;
    for (unsigned voice = 0; voice < m_impl->voices.size(); ++voice)
        if (m_impl->voices[voice].pcm || m_impl->voices[voice].loop) mask |= uint64_t(1) << voice;
    return mask;
}

void PS2AudioBackend::stopPcmVoices()
{
    std::lock_guard lock(m_mutex);
    m_impl->voices = {};
    for (auto &effect : m_impl->reverbs) effect.reset();
    m_impl->reverbControls = {};
    m_impl->voicesRequested = false;
    m_impl->voicesFailed = false;
    m_impl->voiceSubmittedFrames = 0;
}

uint32_t PS2AudioBackend::readPcmVoices(int16_t *samples, uint32_t frames)
{
    if (!samples || !frames) return 0;
    std::lock_guard lock(m_mutex);
    return m_impl->readVoices(samples, frames);
}

uint64_t PS2AudioBackend::pcmVoiceFramesSubmitted()
{
    std::lock_guard lock(m_mutex);
    return m_impl->voiceSubmittedFrames;
}

void PS2AudioBackend::updateStereoStream()
{
    std::lock_guard lock(m_mutex);
#if !defined(PLATFORM_VITA)
    auto &s = *m_impl;
    // Device calls stay on the desktop thread. Voice PCM is independent of
    // the movie stream, including its rate, volume and queue ownership.
    if (s.voiceStream.buffer && (!s.voicesRequested || s.loadedVoiceGeneration != s.voiceGeneration))
    {
        StopAudioStream(s.voiceStream);
        UnloadAudioStream(s.voiceStream);
        s.voiceStream = {};
    }
    if (s.voicesRequested && m_audioReady && !s.voicesFailed)
    {
        if (!s.voiceStream.buffer)
        {
            SetAudioStreamBufferSizeDefault(Impl::kOutputFrames);
            s.voiceStream = LoadAudioStream(48000, 16, 2);
            SetAudioStreamBufferSizeDefault(0);
            if (!s.voiceStream.buffer) s.voicesFailed = true;
            else { s.loadedVoiceGeneration = s.voiceGeneration; PlayAudioStream(s.voiceStream); }
        }
        if (!s.voicesFailed)
            for (unsigned part = 0; part < 2 && IsAudioStreamProcessed(s.voiceStream); ++part)
            {
                std::array<int16_t, Impl::kOutputFrames * 2> output{};
                const auto frames = s.readVoices(output.data(), Impl::kOutputFrames);
                s.louder[0].run(output.data(), Impl::kOutputFrames, 48000, 0.f);
                pcmDump(0, output.data(), Impl::kOutputFrames);
                UpdateAudioStream(s.voiceStream, output.data(), Impl::kOutputFrames);
                s.voiceSubmittedFrames += frames;
            }
    }
    if (s.stream.buffer && (!s.requested || s.loadedGeneration != s.generation))
    {
        StopAudioStream(s.stream);
        UnloadAudioStream(s.stream);
        s.stream = {};
    }
    if (!s.requested || !m_audioReady || s.failed) return;
    if (!s.stream.buffer)
    {
        SetAudioStreamBufferSizeDefault(Impl::kOutputFrames);
        s.stream = LoadAudioStream(s.rate, 16, 2);
        SetAudioStreamBufferSizeDefault(0);
        if (!s.stream.buffer) { s.failed = true; return; }
        s.loadedGeneration = s.generation;
        PlayAudioStream(s.stream);
    }
    // Two device buffers plus at most three owned PCM chunks. Never drain
    // more than the device can accept, even when the guest runs ahead.
    for (unsigned part = 0; part < 2 && IsAudioStreamProcessed(s.stream); ++part)
    {
        std::array<int16_t, Impl::kOutputFrames * 2> output{};
        const uint32_t frames = s.read(output.data(), Impl::kOutputFrames);
        s.louder[1].run(output.data(), Impl::kOutputFrames, s.rate, 2.f); // films and menu music are quieter still
        pcmDump(1, output.data(), Impl::kOutputFrames);
        UpdateAudioStream(s.stream, output.data(), Impl::kOutputFrames);
        s.submittedFrames += frames;
    }
#endif
}

PS2AudioBackend::PS2AudioBackend() : m_impl(std::make_unique<Impl>())
{
}

PS2AudioBackend::~PS2AudioBackend()
{
    if (m_impl)
        stopAll();
}

void PS2AudioBackend::onVagTransfer(const uint8_t *rdram, uint32_t srcAddr, uint32_t sizeBytes)
{
    if (!rdram || sizeBytes < 48)
        return;

    const uint32_t physAddr = srcAddr & PS2_RAM_MASK;
    if (physAddr + sizeBytes > PS2_RAM_SIZE)
        return;

    std::vector<int16_t> pcm;
    uint32_t sampleRate = 44100;
    if (!ps2_vag::decode(rdram + physAddr, sizeBytes, pcm, sampleRate))
        return;

    std::lock_guard<std::mutex> lock(m_mutex);
    DecodedSample sample;
    sample.pcm = std::move(pcm);
    sample.sampleRate = sampleRate;
    m_sampleBank[physAddr] = std::move(sample);
    m_mostRecentSampleKey = physAddr;
}

void PS2AudioBackend::onVagTransferFromBuffer(const uint8_t *data, uint32_t sizeBytes, uint32_t keyAddr)
{
    if (!data || sizeBytes < 48)
        return;

    std::vector<int16_t> pcm;
    uint32_t sampleRate = 44100;
    if (!ps2_vag::decode(data, sizeBytes, pcm, sampleRate))
        return;

    const uint32_t physAddr = keyAddr & PS2_RAM_MASK;
    std::lock_guard<std::mutex> lock(m_mutex);
    DecodedSample sample;
    sample.pcm = std::move(pcm);
    sample.sampleRate = sampleRate;
    m_sampleBank[physAddr] = sample;
    m_mostRecentSampleKey = physAddr;
    m_loadOrderSamples.push_back(std::move(sample));
    m_loadOrderSampleKeys.push_back(physAddr);
    constexpr size_t kMaxLoadOrderSamples = 32;
    if (m_loadOrderSamples.size() > kMaxLoadOrderSamples)
    {
        m_loadOrderSamples.erase(m_loadOrderSamples.begin());
        m_loadOrderSampleKeys.erase(m_loadOrderSampleKeys.begin());
    }
}

namespace
{
    constexpr uint32_t LIBSD_CMD_SET_VOICE = 0x8010u;
}

void PS2AudioBackend::onSoundCommand(uint32_t sid, uint32_t rpcNum,
                                     const uint8_t *sendBuf, uint32_t sendSize,
                                     uint8_t *recvBuf, uint32_t recvSize)
{
    if (sid != 0x80000701u)
        return;

    if ((rpcNum == LIBSD_CMD_SET_VOICE || (rpcNum & 0xFF00u) == 0x8100u) &&
        sendBuf && sendSize >= 20)
    {
        uint32_t sampleAddr = 0;
        uint32_t voiceIndex = 0xFFFFFFFFu;
        for (int vo = 4; vo >= 0 && voiceIndex == 0xFFFFFFFFu; vo -= 4)
        {
            if (vo < static_cast<int>(sendSize))
            {
                uint32_t v = 0;
                std::memcpy(&v, sendBuf + vo, sizeof(v));
                if (v < 24u)
                    voiceIndex = v;
            }
        }

        constexpr uint32_t kMinPlausibleAddr = 0x1000u;
        for (int off = 12; off <= 24 && sampleAddr == 0; off += 4)
        {
            if (sendSize >= static_cast<uint32_t>(off + 4))
            {
                uint32_t cand = 0;
                std::memcpy(&cand, sendBuf + off, sizeof(cand));
                if (cand >= kMinPlausibleAddr && (cand <= PS2_RAM_MASK || (cand & ~PS2_RAM_MASK) == 0))
                    sampleAddr = cand;
            }
        }
        if (sampleAddr == 0)
            sampleAddr = m_mostRecentSampleKey;

        float pitch = 1.0f;
        if (sendSize >= 12)
        {
            uint16_t pitchHalf = 0;
            std::memcpy(&pitchHalf, sendBuf + 8, sizeof(pitchHalf));
            if (pitchHalf != 0)
                pitch = 4096.0f / static_cast<float>(pitchHalf);
        }
        play(sampleAddr, pitch, 1.0f, voiceIndex);
    }
}

void PS2AudioBackend::play(uint32_t sampleAddr, float pitch, float volume, uint32_t voiceIndex)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    DecodedSample *sampleToPlay = nullptr;
    uint32_t sampleKey = 0;

    auto it = m_sampleBank.find(sampleAddr & PS2_RAM_MASK);
    if (it != m_sampleBank.end())
    {
        sampleToPlay = &it->second;
        sampleKey = it->first;
    }
    else if (voiceIndex != 0xFFFFFFFFu &&
             voiceIndex < m_loadOrderSamples.size() &&
             voiceIndex < m_loadOrderSampleKeys.size())
    {
        sampleToPlay = &m_loadOrderSamples[voiceIndex];
        sampleKey = m_loadOrderSampleKeys[voiceIndex];
    }
    else
    {
        it = m_sampleBank.find(m_mostRecentSampleKey);
        if (it == m_sampleBank.end())
            return;
        sampleToPlay = &it->second;
        sampleKey = it->first;
    }
    if (!sampleToPlay || sampleToPlay->pcm.empty())
        return;

    const bool isBgm = (sampleToPlay->pcm.size() > static_cast<size_t>(sampleToPlay->sampleRate * 5));
    playDecodedSample(sampleKey, *sampleToPlay, pitch, volume, isBgm);
}

void PS2AudioBackend::pruneFinishedSounds()
{
#if defined(PLATFORM_VITA)
    return;
#else
    auto &sounds = m_impl->activeSounds;
    auto it = sounds.begin();
    while (it != sounds.end())
    {
        if (!IsSoundPlaying(it->snd))
        {
            UnloadSound(it->snd);
            it = sounds.erase(it);
        }
        else
        {
            ++it;
        }
    }
#endif
}

void PS2AudioBackend::playDecodedSample(uint32_t sampleKey, DecodedSample &sample, float pitch, float volume,
                                        bool isBgm)
{
#if defined(PLATFORM_VITA)
    (void)sampleKey;
    (void)sample;
    (void)pitch;
    (void)volume;
    (void)isBgm;
    return;
#else
    if (!m_audioReady || sample.pcm.empty())
        return;

    pruneFinishedSounds();

    for (const auto &t : m_impl->activeSounds)
    {
        if (t.sampleKey == sampleKey && IsSoundPlaying(t.snd))
            return;
    }

    auto &sounds = m_impl->activeSounds;
    if (isBgm)
    {
        for (auto it = sounds.begin(); it != sounds.end();)
        {
            if (IsSoundPlaying(it->snd))
            {
                StopSound(it->snd);
                UnloadSound(it->snd);
                it = sounds.erase(it);
            }
            else
                ++it;
        }
    }

    constexpr int kMaxConcurrentSounds = 4;
    while (static_cast<int>(sounds.size()) >= kMaxConcurrentSounds)
    {
        StopSound(sounds.front().snd);
        UnloadSound(sounds.front().snd);
        sounds.erase(sounds.begin());
    }

    std::vector<uint8_t> wav = buildWavFromPcm(sample.pcm.data(), sample.pcm.size(), sample.sampleRate);
    Wave wave = LoadWaveFromMemory(".wav", wav.data(), static_cast<int>(wav.size()));
    if (wave.frameCount <= 0)
        return;
    Sound snd = LoadSoundFromWave(wave);
    UnloadWave(wave);
    SetSoundPitch(snd, pitch);
    SetSoundVolume(snd, volume);
    m_impl->activeSounds.push_back({snd, sampleKey});
    PlaySound(snd);
#endif
}

void PS2AudioBackend::stop(uint32_t voiceId)
{
    (void)voiceId;
}

void PS2AudioBackend::stopAll()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_impl->requested = false;
    m_impl->pcm.clear();
    m_impl->pcmOffset = 0;
#if defined(PLATFORM_VITA)
    return;
#else
    m_impl->voices = {};
    m_impl->voicesRequested = false;
    if (m_impl->voiceStream.buffer)
    {
        StopAudioStream(m_impl->voiceStream);
        UnloadAudioStream(m_impl->voiceStream);
        m_impl->voiceStream = {};
    }
    if (m_impl->stream.buffer)
    {
        StopAudioStream(m_impl->stream);
        UnloadAudioStream(m_impl->stream);
        m_impl->stream = {};
    }
    for (auto &t : m_impl->activeSounds)
    {
        StopSound(t.snd);
        UnloadSound(t.snd);
    }
    m_impl->activeSounds.clear();
#endif
}
