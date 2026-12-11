#include <tuple>
#include "iop_service.h"
#include "module_factories.h"
#include "ps2x/iop/rumble_reverb.h"

#include <unordered_map>
#include <array>
#include <algorithm>
#include <bit>
#include <cstring>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <sstream>

static constexpr unsigned kVoices = 64; // local: the SPU2 had 48 and dropped sounds beyond that; bits of a 64-bit mask

namespace ps2x::iop::detail
{
    namespace
    {
        // February AUDIO.IRX: thread 0x856C calls transfer init 0xCE20 with
        // 0x100000 bytes. 0xCCF4 exchanges SREG 30/31 using command 0x80000001.
        // This is the verified transport startup, not a replacement audio mixer.
        class RumbleAudio final : public IopService
        {
        public:
            explicit RumbleAudio(IopHost &host, bool retail = false) : m_host(host), m_retail(retail)
            {
                const char *flag = std::getenv("PS2_RUMBLE_DEV_NO_AUDIO");
                m_diagnosticSilent = retail && flag && std::strcmp(flag, "1") == 0;
                m_status = initialStatus();
                if (m_diagnosticSilent) m_host.log(LogLevel::Warning,
                    "Rumble AUDIO: diagnostic sound OFF; protocol replies retained, audio execution bypassed");
            }
            ~RumbleAudio() override { reset(); }
            std::string_view name() const override
            { return m_retail ? "Rumble retail AUDIO transport" : "Rumble February AUDIO transport"; }
            std::span<const uint32_t> sids() const override { return {}; }
            RpcResult handleRpc(const RpcRequest &) override { return {}; }

            void reset() override
            {
                std::lock_guard lock(m_mutex);
                if (m_iopBuffer) m_host.freeIopMemory(m_iopBuffer);
                m_iopBuffer = m_eeBuffer = m_eeSize = 0;
                m_ready = false;
                m_commands = m_unsupported = m_lastKind = m_loggedKinds = 0;
                m_batches = m_statusAcks = m_lastBatchCount = m_lastOpcode = 0;
                m_controlStage = 0;
                m_silentCommands = 0;
                m_engineRejection = {};
                m_lastEngineUpdateMask = m_lastEngineInitMask = m_lastPlayerUpdateMask = 0;
                m_statusPending = false;
                m_statusSlot = 0;
                m_movie = {};
                m_music = {};
                m_voiceover.clear();
                m_voiceoverReleases = 0;
                m_voiceoverUploads = m_voiceoverHash = 0;
                m_speech = {};
                m_audioPaused = false;
                m_speechStarts = m_speechCompletions = 0;
                m_speechFrames = m_speechHash = 0;
                m_deferredStatus = {};
                m_streamStopRequested = false;
                m_soundEnabled = false;
                m_host.stopStereoStream();
                m_host.stopPcmVoices();
                m_cuePcm.clear();
                m_cueAttempted = false;
                m_cueVoice = m_cueCommands = 0;
                m_cueEnabled = true;
                m_retailLevelRecord = {};
                m_engines = {};
                m_skidPitches = {};
                m_roadPitches = {};
                m_effect20Pitches = {};
                m_selectorPitches = {};
                m_selectorRepeats = {};
                m_effect32Voices = {};
                m_playerEffect32Voices = {};
                m_effect4Voices = {};
                m_effect8Voices = {};
                m_alternateEngineVoices = {};
                m_listeners = {};
                m_emitters = {};
                m_tornado = {};
                m_tornadoCommands = 0;
                m_shotRandom = {};
                m_shotRequests = m_shotStarts = m_lastShotPitch = 0;
                m_engineAliasesReady = false;
                m_engineUpdates = 0;
                m_soundTables = {};
                m_pendingBank = {};
                m_soundBanks = {};
                m_soundDefinitions.clear();
                m_bankAllocatedBytes = 0;
                m_bankVoiceCommands = m_lastBankSound = m_lastBankVoiceFrames = m_lastBankVoiceHash = 0;
                m_environmentEnabled = false;
                m_reverb = {}; m_reverbMask = 0;
                m_reverbTables = {}; m_reverbTablesReady = false;
                m_immediateCommands = 0;
                m_levelResets = 0;
                m_ambientStream = m_engineStream = 0xffffffffu;
                m_ambientObject = 0;
                m_enginePlayer = 0xffffffffu;
                m_ambientPosition = {};
                m_status = initialStatus();
            }

            SifCommandResult handleSifCommand(const SifCommand &command) override
            {
                std::lock_guard lock(m_mutex);
                if (command.id == 0x80000001u)
                {
                    // Retail 0xE2F0, called by thread 0x8DAC, uses the same
                    // owned 1-MiB allocation, alignment and SREG 30/31 exchange.
                    // Sharing this handshake does not enable February opcodes.
                    std::array<uint32_t, 6> packet{};
                    if (command.packet.size != sizeof(packet) ||
                        !m_host.readGuest(command.packet.address, packet.data(), sizeof(packet)))
                        return {};
                    const auto index = packet[4];
                    const auto value = packet[5];
                    if (index != 30 && index != 31) return {};
                    ++m_commands;
                    if (index == 30)
                    {
                        m_eeBuffer = value;
                        return {true, true, {}};
                    }
                    m_eeSize = value;
                    uint32_t begin = 0, end = 0;
                    if (value <= 1 || value > 0x02000000u || m_eeBuffer == 0 ||
                        uint64_t(m_eeBuffer) + value > 0x100000000ull ||
                        !m_host.normalizeGuestAddress(m_eeBuffer, begin) ||
                        !m_host.normalizeGuestAddress(m_eeBuffer + value - 1, end) ||
                        uint64_t(begin) + value - 1 != end)
                    {
                        m_ready = false;
                        std::ostringstream out;
                        out << "Rumble AUDIO: EE buffer unavailable; address=0x" << std::hex
                            << m_eeBuffer << " size=0x" << value;
                        m_host.log(LogLevel::Warning, out.str());
                        return {true, true, {{31, 1}}};
                    }
                    if (!m_iopBuffer) m_iopBuffer = m_host.allocateIopMemory(kBufferSize + 64);
                    if (!m_iopBuffer)
                        return {true, true, {{31, 1}}};
                    const uint32_t aligned = (m_iopBuffer + 63u) & ~63u;
                    const uint32_t usable = kBufferSize - (aligned - m_iopBuffer);
                    m_ready = true;
                    m_host.log(LogLevel::Info, "Rumble AUDIO: exchanged EE/IOP transfer buffers");
                    return {true, true, {{30, aligned}, {31, usable}}};
                }
                if (command.id != 0 || !m_ready) return {};
                std::string batchCommands;
                std::array<uint8_t, 64> packet{};
                if (command.packet.size != packet.size() ||
                    !m_host.readGuest(command.packet.address, packet.data(), packet.size()))
                    return {true, false, {}};
                ++m_commands;
                m_lastKind = packet[0x1d];
                // 0x86F8 uses the saved outgoing slot's kind, not the ACK's kind.
                auto *closing = m_movie.closePending ? &m_movie : m_music.closePending ? &m_music : nullptr;
                if (packet[0x1c] == 3 && closing &&
                    packet[0x1e] == closing->closeSlot && command.extra.size == 0)
                {
                    closing->closePending = false;
                    ++closing->closeAcks;
                    // Original 0xD010/0xD130 serializes outgoing commands. The
                    // close callback is acknowledged before status is sent.
                    SifCommandReply status = std::move(m_deferredStatus);
                    m_deferredStatus = {};
                    return {true, true, {}, {std::move(status)}};
                }
                if (packet[0x1c] == 3 && m_statusPending && !closing &&
                    packet[0x1e] == m_statusSlot)
                {
                    m_statusPending = false;
                    m_movie.releasePending = false;
                    m_music.releasePending = false;
                    m_statusSlot = (m_statusSlot + 1) & 7;
                    ++m_statusAcks;
                    return {true, true, {}};
                }
                // Explicit retail-only experiment. Keep transfer ownership and
                // completion messages, but do not parse/decode/retain sound banks.
                if (m_diagnosticSilent && packet[0x1c] == 2 && packet[0x1e] < 8 &&
                    packet[0x1f] == 0 && (m_lastKind <= 2 || m_lastKind == 4))
                {
                    const uint32_t size = readWord(packet.data() + 0x14);
                    const uint32_t begin = (m_iopBuffer + 63u) & ~63u;
                    if (size < 64 || size > kBufferSize ||
                        command.extra.size != ((size + 15u) & ~15u) ||
                        command.extraDestination != readWord(packet.data() + 0x20) ||
                        (command.extraDestination & 63u) || command.extraDestination < begin ||
                        uint64_t(command.extraDestination) + command.extra.size > uint64_t(m_iopBuffer) + kBufferSize ||
                        (m_lastKind == 4 && m_voiceoverReleases == 10)) return {true, false, {}};
                    if (m_lastKind == 4) { ++m_voiceoverReleases; ++m_voiceoverUploads; }
                    ++m_silentCommands;
                    return {true, true, {}, {makeAck(packet)}};
                }
                if (m_retail && packet[0x1c] == 2 && packet[0x1e] < 8 &&
                    m_lastKind == 2 && packet[0x1f] == 0 && retainSoundTable(command, packet))
                    return {true, true, {}, {makeAck(packet)}};
                if (m_retail && packet[0x1c] == 2 && packet[0x1e] < 8 &&
                    m_lastKind <= 1 && packet[0x1f] == 0 && retainSoundBank(command, packet))
                    return {true, true, {}, {makeAck(packet)}};
                if (m_retail && packet[0x1c] == 2 && packet[0x1e] < 8 &&
                    m_lastKind == 4 && packet[0x1f] == 0 && retainVoiceover(command, packet))
                    return {true, true, {}, {makeAck(packet)}};
                if (packet[0x1c] == 2 && packet[0x1e] < 8 && m_lastKind == 6 &&
                    command.extra.size == 0 && readWord(packet.data() + 0x14) == 0)
                {
                    // 0x67B0 subcommand 0 -> 0x82EC stops the shared active
                    // stream. Activation is still rejected, so no held buffer
                    // exists to release. Subcommand 4 opens the movie FIFO.
                    // Reopening requires the original close notification and
                    // release events; do not silently erase an existing queue.
                    // Retail 0x6E7C -> 0x889C / 0xCD08 has the same protocol.
                    if ((packet[0x1f] == 0 && !m_movie.playing && !m_music.playing) ||
                        (m_retail && packet[0x1f] == 2 && !m_music.open && !m_music.releasePending) ||
                        (packet[0x1f] == 4 && !m_movie.open && !m_movie.releasePending))
                    {
                        // Retail 0xCC38 -> 0xCEA0 opens the independent music FIFO.
                        if (packet[0x1f] == 2) m_music.open = true;
                        if (packet[0x1f] == 4) m_movie.open = true;
                        ++m_immediateCommands;
                        return {true, true, {}, {makeAck(packet)}};
                    }
                }
                const bool musicInput = m_retail && m_lastKind == 3;
                auto &inputStream = musicInput ? m_music : m_movie;
                if (packet[0x1c] == 2 && packet[0x1e] < 8 && (musicInput || m_lastKind == 7) &&
                    packet[0x1f] == 0 && inputStream.open && inputStream.count < (musicInput ? 10u : 3u))
                {
                    // 0xBA58 -> 0xBBE0 retains the copied IOP chunk. The ACK
                    // releases its EE source, not the IOP slot: event 12 follows
                    // only when 0x7DA4 advances past the consumed audio buffer.
                    // Retail 0xCD58 -> 0xCEE0 retains the same three-buffer
                    // FIFO; 0x8310 advances planar channels at +0x40/+0x3000.
                    // Retail music 0xCC88 uses ten slots and release event 6.
                    const uint32_t address = command.extraDestination;
                    const uint32_t size = readWord(packet.data() + 0x14);
                    const uint32_t begin = (m_iopBuffer + 63u) & ~63u;
                    bool valid = size >= 0x40 && size <= 0x6000 &&
                        command.extra.size == ((size + 15u) & ~15u) &&
                        address == readWord(packet.data() + 0x20) && (address & 63u) == 0 &&
                        uint64_t(address) >= uint64_t(begin) + 0xcc0 &&
                        uint64_t(address) + 0x6000 <= uint64_t(m_iopBuffer) + kBufferSize;
                    for (const auto *queue : {&m_movie, &m_music})
                        for (unsigned i = 0; valid && i < queue->count; ++i)
                            valid = uint64_t(address) + 0x6000 <= queue->buffers[i].address ||
                                uint64_t(queue->buffers[i].address) + 0x6000 <= address;
                    MovieBuffer buffer;
                    if (valid)
                    {
                        buffer.bytes.resize(m_diagnosticSilent ? 64 : size);
                        valid = m_host.readGuest(address, buffer.bytes.data(), buffer.bytes.size()) &&
                            readWord(buffer.bytes.data() + 4) == size;
                    }
                    if (valid)
                    {
                        buffer.address = address;
                        inputStream.bytes += buffer.bytes.size();
                        inputStream.buffers[inputStream.count++] = std::move(buffer);
                        return {true, true, {}, {makeAck(packet)}};
                    }
                }
                if (packet[0x1c] == 2 && m_lastKind == 5 && packet[0x1e] < 8 &&
                    packet[0x1f] == 0 && !m_statusPending && command.extra.size == 0xcc0 &&
                    command.extraDestination == ((m_iopBuffer + 63u) & ~63u))
                {
                    std::array<uint8_t, 0xcc0> batch{};
                    if (!m_host.readGuest(command.extraDestination, batch.data(), batch.size()))
                        return {true, false, {}};
                    m_lastBatchCount = readWord(batch.data());
                    m_lastOpcode = m_lastBatchCount ? batch[0x40] : 0;
                    if (m_diagnosticSilent)
                        return handleSilentBatch(packet, batch);
                    m_controlStage = 1;
                    // Keep rejected batch evidence in the existing bounded log.
                    // Eight header bytes include the signed preview category.
                    if (!(m_loggedKinds & (1u << 5)))
                    {
                        std::ostringstream commands;
                        for (unsigned i = 0; i < std::min(m_lastBatchCount, 40u); ++i)
                        {
                            const auto *record = batch.data() + 0x40 + i * 64;
                            if (i) commands << ',';
                            commands << unsigned(record[0]) << ':' << unsigned(record[1])
                                     << ':' << unsigned(record[2]) << ':' << unsigned(record[3])
                                     << ':' << unsigned(record[4]) << ':' << unsigned(record[5])
                                     << ':' << unsigned(record[6]) << ':' << unsigned(record[7]);
                        }
                        batchCommands = commands.str();
                    }
                    // 0x7E70 updates control state before dispatching sound commands.
                    // Support control batches first; never consume active sound
                    // or engine/ambient updates without implementing their effects.
                    // Retail 0x83DC uses the retained player count, changed by
                    // opcode 31; February reads it from the batch header.
                    const unsigned players = m_retail ? m_status[2] : batch[6];
                    // Record every section of the rejected packet, not just its
                    // first ordinary opcode. Retail 0x83DC processes engine and
                    // player updates before the command list.
                    m_lastEngineUpdateMask = m_lastEngineInitMask = m_lastPlayerUpdateMask = 0;
                    for (unsigned player = 0; player < std::min(players, 2u); ++player)
                        if (batch[0xc40 + player * 64 + 0x3d]) m_lastPlayerUpdateMask |= 1u << player;
                    if (batch[0x14])
                        for (unsigned engine = 0; engine < 8; ++engine)
                            if (batch[0xa40 + engine * 64])
                            {
                                m_lastEngineUpdateMask |= 1u << engine;
                                if (m_retail && batch[0xa40 + engine * 64 + 0x22])
                                    m_lastEngineInitMask |= 1u << engine;
                            }
                    bool idle = m_lastBatchCount <= 40 && players <= 2;
                    bool startMovie = false;
                    bool stopMovie = false;
                    bool startMusic = false;
                    bool stopMusic = false;
                    unsigned cueCount = 0;
                    unsigned cueVoice = m_cueVoice;
                    uint64_t cueMask = 0;
                    bool cueEnabled = m_cueEnabled, stopCue = false;
                    bool pauseVoices = false, audioPaused = m_audioPaused;
                    bool closeEngines = false, releaseBanks = false;
                    std::array<std::vector<int16_t>, kVoices> bankVoices{};
                    std::vector<uint8_t> nextVariants;
                    for (const auto &definition : m_soundDefinitions) nextVariants.push_back(definition.lastVariant);
                    uint64_t occupiedVoices = m_host.activePcmVoiceMask();
                    auto speech = m_speech;
                    const bool speechDone = speech.playing &&
                        !(occupiedVoices & (uint64_t(1) << (speech.handle - 1)));
                    if (speechDone) speech = {};
                    if (speech.handle) occupiedVoices |= uint64_t(1) << (speech.handle - 1);
                    PcmLoopVoiceUpdate speechUpdate{};
                    unsigned speechSlot = kVoices;
                    bool startSpeech = false;
                    uint64_t speechFrames = 0, speechHash = 0;
                    uint32_t speechAmbient = m_ambientStream;
                    unsigned bankVoiceCommands = 0, lastBankSound = 0;
                    uint64_t lastBankFrames = 0, lastBankHash = 0;
                    auto engines = m_engines;
                    auto skidPitches = m_skidPitches;
                    auto roadPitches = m_roadPitches;
                    auto effect20Pitches = m_effect20Pitches;
                    auto selectorPitches = m_selectorPitches;
                    auto selectorRepeats = m_selectorRepeats;
                    auto effect32Voices = m_effect32Voices;
                    auto playerEffect32Voices = m_playerEffect32Voices;
                    auto effect4Voices = m_effect4Voices;
                    auto effect8Voices = m_effect8Voices;
                    auto alternateEngineVoices = m_alternateEngineVoices;
                    auto listeners = m_listeners;
                    auto reverb = m_reverb;
                    auto reverbMask = m_reverbMask & occupiedVoices;
                    auto emitters = m_emitters;
                    auto tornado = m_tornado;
                    unsigned tornadoCommands = 0;
                    auto shotRandom = m_shotRandom;
                    unsigned shotRequests = 0, shotStarts = 0;
                    uint32_t lastShotPitch = m_lastShotPitch;
                    struct Shot {
                        Emitter emitter;
                        std::array<uint8_t, 16> status;
                        bool enabled;
                    };
                    std::array<Shot, 40> shots{};
                    // Reconcile completion before any command can reuse an idle
                    // slot. The later allocation mask also contains new voices.
                    // A5EC clears the matching engine-owned effect on completion.
                    for (unsigned index = 0; index < engines.size(); ++index)
                    {
                        const auto effect32 = readWord(engines[index].data() + 0x3c);
                        if (effect32 && !(occupiedVoices & (uint64_t(1) << (effect32 - 1))))
                        {
                            writeWord(engines[index].data() + 0x3c, 0);
                            effect32Voices[index] = {};
                        }
                        const auto playerEffect32 = readWord(engines[index].data() + 0x40);
                        if (playerEffect32 && !(occupiedVoices & (uint64_t(1) << (playerEffect32 - 1))))
                        {
                            writeWord(engines[index].data() + 0x40, 0);
                            playerEffect32Voices[index] = {};
                        }
                        const auto effect4 = readWord(engines[index].data() + 0x50);
                        if (effect4 && !(occupiedVoices & (uint64_t(1) << (effect4 - 1))))
                        {
                            writeWord(engines[index].data() + 0x50, 0);
                            effect4Voices[index] = {};
                        }
                        const auto effect8 = readWord(engines[index].data() + 0x54);
                        if (effect8 && !(occupiedVoices & (uint64_t(1) << (effect8 - 1))))
                        {
                            writeWord(engines[index].data() + 0x54, 0);
                            effect8Voices[index] = {};
                        }
                        const auto alternate = readWord(engines[index].data() + 0x60);
                        if (alternate && !(occupiedVoices & (uint64_t(1) << (alternate - 1))))
                        {
                            writeWord(engines[index].data() + 0x60, 0);
                            alternateEngineVoices[index] = {};
                        }
                        const auto program2 = readWord(engines[index].data() + 0x58);
                        if (program2 && !(occupiedVoices & (uint64_t(1) << (program2 - 1))))
                            writeWord(engines[index].data() + 0x58, 0);
                        const auto handle = readWord(engines[index].data() + 0x5c);
                        if (handle && !(occupiedVoices & (uint64_t(1) << (handle - 1))))
                        {
                            writeWord(engines[index].data() + 0x5c, 0);
                            selectorPitches[index] = 0;
                        }
                    }
                    for (auto &emitter : emitters)
                        if (emitter.handle && !(occupiedVoices & (uint64_t(1) << (emitter.handle - 1))))
                            emitter.handle = 0;
                    for (auto &voice : tornado)
                        if (voice.handle && !(occupiedVoices & (uint64_t(1) << (voice.handle - 1))))
                            voice.handle = 0;
                    bool engineAliasesReady = m_engineAliasesReady;
                    uint64_t engineUpdates = m_engineUpdates;
                    if (idle) m_controlStage = 2;
                    for (unsigned i = 0; idle && i < m_lastBatchCount; ++i)
                    {
                        const auto *record = batch.data() + 0x40 + i * 64;
                        idle = (record[0] == 10 && record[1] >= 1 && record[1] <= 5) ||
                            (m_retail ? ((record[0] == 31 && record[1] <= 2) || record[0] == 32 || record[0] == 33 ||
                                record[0] == 1 || record[0] == 2 || record[0] == 3 || record[0] == 4 || record[0] == 5 || record[0] == 9 ||
                                record[0] == 11 || record[0] == 14 || record[0] == 15 || record[0] == 17 || record[0] == 20 || record[0] == 22 || record[0] == 23 || record[0] == 24 || record[0] == 25 || record[0] == 26 ||
                                record[0] == 27 || (record[0] == 28 && record[1] <= 2 && record[4] < 64) ||
                                (record[0] == 16 && record[3] <= 8 && record[4] <= 2)) :
                               (record[0] == 2 || record[0] == 4 || record[0] == 5 || record[0] == 9 || record[0] == 14 ||
                                record[0] == 11 || record[0] == 16 || record[0] == 20 || record[0] == 21 || record[0] == 22));
                        if (m_retail && record[0] == 32)
                        {
                            ++cueCount;
                            if (cueEnabled) cueMask |= uint64_t(1) << cueVoice;
                            cueVoice = (cueVoice + 1) % 24;
                        }
                        if (m_retail && record[0] == 20) speechAmbient = readWord(record + 4);
                        if (m_retail && record[0] == 23)
                        {
                            // 0x79BC reserves a voice; 0x77AC (opcode24) keys it
                            // on separately. Positional/replacement speech needs
                            // its original update/stop protocol before admission.
                            const uint32_t id = readWord(record + 4);
                            idle = idle && !speech.handle && speechSlot == kVoices &&
                                (speechAmbient == 0xffffffffu || id != speechAmbient);
                            const unsigned slot = freeVoice(occupiedVoices, !cueEnabled);
                            idle = idle && slot < kVoices;
                            if (idle)
                            {
                                speech.handle = slot + 1;
                                speech.id = id;
                                occupiedVoices |= uint64_t(1) << slot;
                            }
                        }
                        if (m_retail && record[0] == 24)
                        {
                            idle = idle && speech.handle && !speech.playing &&
                                decodeVoiceover(speechUpdate);
                            if (idle)
                            {
                                speechSlot = speech.handle - 1;
                                speech.playing = true;
                                startSpeech = true;
                                speechFrames = speechUpdate.samples.size();
                                speechHash = 14695981039346656037ull;
                                for (int16_t value : speechUpdate.samples)
                                    for (unsigned byte = 0; byte < 2; ++byte)
                                        speechHash = (speechHash ^ ((uint16_t(value) >> (byte * 8)) & 255)) * 1099511628211ull;
                            }
                        }
                        if (m_retail && (record[0] == 2 || record[0] == 5 || record[0] == 17) && speech.handle)
                        {
                            // 0x75DC(0) stops without event2; reject a same-batch
                            // key-on/key-off until ordered sink transactions exist.
                            if (startSpeech) idle = false;
                            else
                            {
                                speechSlot = speech.handle - 1;
                                speechUpdate.action = PcmLoopVoiceUpdate::Action::Stop;
                                occupiedVoices &= ~(uint64_t(1) << speechSlot);
                                speech = {};
                            }
                        }
                        if (m_retail && record[0] == 25)
                        {
                            // 9F64 preserves a live speech voice at pitch zero;
                            // DF28 releases every other voice through its owner.
                            // Opposite transitions in one batch require ordered work.
                            idle = idle && !pauseVoices && !startSpeech && speechSlot == kVoices &&
                                (!speech.handle || speech.playing);
                            pauseVoices = true;
                            audioPaused = true;
                            if (speech.handle && idle)
                            {
                                speechSlot = speech.handle - 1;
                                speechUpdate.action = PcmLoopVoiceUpdate::Action::Update;
                                speechUpdate.repeats = false;
                                speechUpdate.pitch = 0;
                                speech.paused = true;
                            }
                        }
                        if (m_retail && record[0] == 4)
                        {
                            idle = idle && !pauseVoices;
                            audioPaused = false;
                            if (speech.handle)
                            {
                                idle = idle && speech.paused && speechSlot == kVoices;
                                if (idle)
                                {
                                    speechSlot = speech.handle - 1;
                                    speechUpdate.action = PcmLoopVoiceUpdate::Action::Update;
                                    speechUpdate.repeats = false;
                                    speechUpdate.pitch = 0x759; // 772C: retain source position.
                                    speech.paused = false;
                                }
                            }
                        }
                        if (speech.handle && (record[0] == 16 || record[0] == 20)) idle = false;
                        if (m_retail && record[0] == 28)
                            // A later registration after a bulk key-off needs
                            // ordered stop/restart submission to the host sink.
                            idle = idle && !stopCue && prepareEmitterCommand(record, emitters);
                        if (m_retail && record[0] == 33 && record[1] != 0)
                        {
                            // 0x8A60 category < 0 is an independent core-1 voice,
                            // gain 0x1FFF. Category-controlled/looping previews
                            // need their own update/release lifecycle first.
                            idle = static_cast<int8_t>(record[4]) < 0;
                            const unsigned voice = freeVoice(occupiedVoices, !cueEnabled);
                            if (voice == kVoices) idle = false;
                            if (idle) idle = prepareBankOneShot(readHalf(record + 2), nextVariants, bankVoices[voice]);
                            if (idle)
                            {
                                occupiedVoices |= uint64_t(1) << voice;
                                ++bankVoiceCommands;
                                lastBankSound = readHalf(record + 2);
                                lastBankFrames = bankVoices[voice].size() / 2;
                                lastBankHash = 14695981039346656037ull;
                                for (int16_t sample : bankVoices[voice])
                                    for (unsigned byte = 0; byte < 2; ++byte)
                                    {
                                        lastBankHash ^= (uint16_t(sample) >> (byte * 8)) & 255;
                                        lastBankHash *= 1099511628211ull;
                                    }
                            }
                        }
                        if (m_retail && record[0] == 16)
                        {
                            // 0x934C -> 0x22C clears the cue's voice settings
                            // and keys off all core-0 voices. Later key-ons are
                            // silent until module initialization restores them.
                            cueEnabled = false;
                            cueMask = 0;
                            stopCue = true;
                        }
                        if (m_retail && (record[0] == 5 || record[0] == 17))
                        {
                            // 0x9EDC(0) -> 0xDF28(0) keys off both SPU cores.
                            // Unlike level init it does not clear cue settings.
                            cueMask = 0;
                            stopCue = true;
                        }
                        if (record[0] == 11 || (m_retail && record[0] == 1))
                        {
                            auto &stream = record[0] == 1 ? m_music : m_movie;
                            idle = idle && !startMovie && !stopMovie && !startMusic && !stopMusic &&
                                !m_movie.playing && !m_music.playing && stream.open && stream.count != 0;
                            if (record[0] == 1) startMusic = true;
                            else startMovie = true;
                            // Validate all primed chunks before starting the sink.
                            auto history = stream.history;
                            std::vector<int16_t> pcm;
                            for (unsigned chunk = 0; idle && chunk < stream.count; ++chunk)
                                idle = decodeStereoChunk(stream.buffers[chunk], history, pcm);
                        }
                        // These controls need active-stream teardown/resume work.
                        // Preserve unsupported requests rather than dropping audio.
                        if ((m_movie.playing || startMovie) && (record[0] == 2 || record[0] == 4 || record[0] == 25 ||
                            record[0] == 5 || record[0] == 16 || record[0] == 17)) idle = false;
                        if ((m_music.playing || startMusic) && record[0] == 16) idle = false;
                        if (!idle) m_lastOpcode = record[0];
                        if (record[0] == 14 && m_movie.open)
                        {
                            // Mixed start/stop batches need ordered stream
                            // transitions; do not silently collapse them.
                            if (startMovie || startMusic || m_music.playing || stopMusic) idle = false;
                            stopMovie = true;
                        }
                        if (m_retail && (record[0] == 9 || record[0] == 5 || record[0] == 17 || record[0] == 25) && m_music.open)
                        {
                            if (startMovie || startMusic || m_movie.playing || stopMovie) idle = false;
                            stopMusic = true;
                        }
                        if (!idle) m_lastOpcode = record[0];
                    }
                    if (idle) m_controlStage = 3;
                    for (unsigned player = 0; idle && player < std::min<unsigned>(players, 2); ++player)
                    {
                        const auto *record = batch.data() + 0xc40 + player * 64;
                        if (!record[0x3d]) continue;
                        // 0x5C28 owns position and the 3x3 Q16 listener matrix.
                        // 43C ignores preset bytes >=4 while position/matrix
                        // still update. Actual selections require original tables.
                        idle = m_retail && players <= 2 &&
                            (record[0x3c] >= 4 || loadRetailReverbTables());
                        if (idle)
                        {
                            std::copy_n(record, 12, listeners[player].begin());
                            std::copy_n(record + 24, 36, listeners[player].begin() + 12);
                            listeners[player][48] = record[60];
                        }
                    }
                    if (idle && batch[0x14]) m_controlStage = 4;
                    if (batch[0x14])
                        for (unsigned engine = 0; idle && engine < 8; ++engine)
                            if (batch[0xa40 + engine * 64])
                                idle = m_retail && prepareEngineState(engine, batch.data() + 0xa40 + engine * 64,
                                    engines, engineAliasesReady, engineUpdates, listeners, shotRandom);
                    // A key-on after a same-batch key-off needs an atomic host
                    // stop/restart transaction; keep it unsupported for now.
                    if (stopCue && cueMask) idle = false;
                    if (bankVoiceCommands && (stopCue || startMovie || startMusic)) idle = false;
                    if (pauseVoices && (stopCue || cueMask || bankVoiceCommands || startMovie || startMusic)) idle = false;
                    if (idle && cueMask && !loadRetailCue()) idle = false;
                    if (idle && m_eeSize >= 0x2c0) do
                    {
                        auto status = m_status;
                        auto ambientStream = m_ambientStream;
                        auto ambientObject = m_ambientObject;
                        auto ambientPosition = m_ambientPosition;
                        auto engineStream = m_engineStream;
                        auto enginePlayer = m_enginePlayer;
                        auto streamStopRequested = m_streamStopRequested;
                        auto soundEnabled = m_soundEnabled;
                        auto levelResets = m_levelResets;
                        auto retailLevelRecord = m_retailLevelRecord;
                        auto environmentEnabled = m_environmentEnabled;
                        if (status[1] != batch[5]) status[1] = static_cast<int8_t>(batch[5]) < 3 ? batch[5] : 0;
                        if (!m_retail) status[2] = batch[6];
                        const auto volume = [](uint8_t value) -> uint8_t
                        { return value < 128 ? value : 0; }; // signed char arguments in AUDIO.IRX
                        if (status[3] != batch[7])
                        {
                            status[3] = volume(batch[7]);
                            status[4] = (uint32_t(status[3]) * 0x3333) >> 14;
                            status[7] = std::min(status[3], status[5]);
                        }
                        if (status[5] != batch[9])
                        {
                            status[5] = volume(batch[9]);
                            status[6] = musicLevel(status[5]);
                            status[7] = std::min(status[3], status[5]);
                        }
                        if (status[7] != batch[11]) status[7] = volume(batch[11]);
                        status[8] = status[9] = volume(batch[12]);
                        status[10] = volume(batch[14]);
                        status[11] = engineLevel(status[10]);
                        // 0x7E70 opcode 10: apply volume commands in record order.
                        std::array<PcmLoopVoiceUpdate, kVoices> engineVoices{};
                        bool engineVoiceWork = false;
                        // D300 is also called by pause, disable, and level close.
                        if (pauseVoices || stopCue) tornado = {};
                        for (unsigned i = 0; i < m_lastBatchCount; ++i)
                        {
                            const auto *record = batch.data() + 0x40 + i * 64;
                            switch (record[0])
                            {
                            case 31: status[2] = record[1]; continue; // Retail 0x95D8.
                            case 32: continue; // Commit all key-ons after batch validation.
                            case 33: continue; // Stop is idle until a selected preview is admitted.
                            case 3: case 26: {
                                // Retail 0x9CB0 consumes RNG even if 0x9ACC finds
                                // the module disabled, the alias absent or the source out of range.
                                auto &shot = shots[shotRequests++];
                                shot.status = status;
                                shot.enabled = soundEnabled;
                                shot.emitter.active = true;
                                shot.emitter.alias = readHalf(record + 2);
                                if (record[0] == 3)
                                {
                                    // 0x9C7C passes explicit Q16 gain/pitch to
                                    // 0x9ACC without the 0x9CB0 random draw.
                                    std::copy_n(record + 8, 12, shot.emitter.position.begin());
                                    shot.emitter.gain = readWord(record + 20);
                                    lastShotPitch = readWord(record + 24);
                                }
                                else
                                {
                                    std::copy_n(record + 4, 12, shot.emitter.position.begin());
                                    shot.emitter.gain = readWord(record + 16) << 10;
                                    lastShotPitch = 0x10000 - uint32_t((uint64_t(shotRandom.next()) * 0x6000) >> 32);
                                }
                                shot.emitter.pitch = lastShotPitch;
                                continue;
                            }
                            case 28: continue; // Positional commands were staged in the first pass.
                            case 27:
                                // A mixed global key-off/start needs ordered sink
                                // transactions. Retain it rather than collapse it.
                                if ((record[1] && (pauseVoices || stopCue)) ||
                                    !prepareTornado(record, tornado, status, listeners,
                                        occupiedVoices, engineVoices, engineVoiceWork,
                                        nextVariants, !cueEnabled)) idle = false;
                                ++tornadoCommands;
                                continue;
                            case 1: case 11: continue; // Commit only after the full batch validates.
                            case 23: case 24: continue; // Speech work is staged before committing.
                            case 25:
                                soundEnabled = environmentEnabled = false;
                                reverb.enable(false);
                                continue;
                            case 4: case 5:
                                // 0x9650 toggles e470. Disable stops music,
                                // ambient/voice work and keys off all 48 voices;
                                // enable resumes a paused stream if one exists.
                                // Music teardown is committed below. Ordinary
                                // bank one-shots are stopped with the other voices;
                                // general-stream playback remains unsupported.
                                // Active movies reject this path.
                                soundEnabled = record[0] == 4;
                                if (m_retail)
                                {
                                    environmentEnabled = soundEnabled; // 0x7EC flag bit 1.
                                    reverb.enable(soundEnabled);
                                    if (!soundEnabled) streamStopRequested = true;
                                }
                                continue;
                            case 2:
                                // 0x6FD4 -> 0x6F3C(0) -> 0xB8E0(0): stop flag,
                                // retail 0x7674 -> 0x75DC(0) -> 0xCBE0(0).
                                // no event 2; native voice stop is staged above.
                                streamStopRequested = true;
                                continue;
                            case 9:
                                // 0x79B4 checks music-active f408, distinct from
                                // movie-active f40c. Commit music teardown below;
                                // an inactive music queue cannot stop a movie.
                                // Retail 0x7F20 uses music-active 0x12238;
                                // movie-active 0x1223C is separate as well.
                                continue;
                            case 14:
                                // Commit stop/close only after the full batch
                                // validates and the reply buffer is writable.
                                continue;
                            case 15:
                                // Retail 0xA598 -> 0xC6F4 releases each engine's
                                // voices/flags, then sets its engine count to 0.
                                closeEngines = true;
                                retailLevelRecord[3] = 0;
                                for (auto &engine : engines) writeWord(engine.data() + 0x94, 0);
                                continue;
                            case 17:
                                // Retail 0x93E8 -> 0x7304: stop audio, unload all
                                // banks/variants/aliases and both descriptor tables.
                                // Release owned storage only after sink/reply checks.
                                releaseBanks = true;
                                soundEnabled = environmentEnabled = false;
                                reverb.flags = 0; // 3E8 terminates the effect controller.
                                streamStopRequested = true;
                                engineAliasesReady = false;
                                continue;
                            case 16:
                                // 0x8AC4 clears per-level engine/voice state.
                                // Retail stops admitted one-shot voices below;
                                // active engine/ambient playback remains unsupported.
                                ++levelResets;
                                if (m_retail)
                                {
                                    // Retail 0x934C consumes a record, unlike
                                    // February. Own its environment and engine
                                    // configuration for subsequent level work.
                                    std::copy_n(record, 64, retailLevelRecord.begin());
                                    engines = {};
                                    skidPitches = {};
                                    roadPitches = {};
                                    effect20Pitches = {};
                                    selectorPitches = {};
                                    selectorRepeats = {};
                                    effect32Voices = {};
                                    playerEffect32Voices = {};
                                    effect4Voices = {};
                                    effect8Voices = {};
                                    alternateEngineVoices = {};
                                    engineAliasesReady = false;
                                    for (unsigned engine = 0; engine < record[3]; ++engine)
                                    {
                                        // Engine type = the listener it belongs to (0xC788: player 1, 2), negative = opponent. Split
                                        // screen is mixed from player 1's listener only (local, not the original two-listener mix):
                                        // player 2's car is heard as an opponent.
                                        engines[engine][0] = static_cast<int8_t>(record[7 + engine * 4]) > 0 ? 0xff : record[7 + engine * 4];
                                        engines[engine][2] = record[6 + engine * 4];
                                        engines[engine][0x7a] = 0xff;
                                        writeWord(engines[engine].data() + 0x94, 1);
                                    }
                                    status[2] = record[4]; // 0x95D8.
                                    environmentEnabled = true; // 0x318 initializes flags to 2.
                                    reverb.initialize(unsigned(record[1]) * 2 + record[2]);
                                }
                                continue;
                            case 20:
                                // 0x8BF8: disabling retains the previous object/position.
                                ambientStream = readWord(record + 4);
                                if (ambientStream != 0xffffffffu)
                                {
                                    ambientObject = readWord(record + 8);
                                    for (unsigned axis = 0; axis < 3; ++axis)
                                        ambientPosition[axis] = readWord(record + 12 + axis * 4);
                                }
                                continue;
                            case 21:
                                // 0x8C3C updates only the currently selected source.
                                if (ambientStream != 0xffffffffu && ambientStream == readWord(record + 4) &&
                                    ambientObject == readWord(record + 8))
                                    for (unsigned axis = 0; axis < 3; ++axis)
                                        ambientPosition[axis] = readWord(record + 12 + axis * 4);
                                continue;
                            case 22:
                                // Retail 0x9430 / February 0x8B5C store only the
                                // stream/player association. This is not a
                                // playback request and does not open a stream.
                                engineStream = readWord(record + 4);
                                enginePlayer = readWord(record + 8);
                                continue;
                            }
                            const uint8_t value = volume(record[2]);
                            switch (record[1])
                            {
                            case 1:
                                status[3] = value;
                                status[4] = (uint32_t(value) * 0x3333) >> 14;
                                status[7] = std::min(status[3], status[5]);
                                break;
                            case 2:
                                status[5] = value;
                                status[6] = musicLevel(value);
                                status[7] = std::min(status[3], status[5]);
                                break;
                            case 3: status[7] = value; break;
                            case 4: status[8] = status[9] = value; break;
                            case 5: status[10] = value; status[11] = engineLevel(value); break;
                            }
                        }
                        if (!idle) break;
                        if (m_retail && batch[0xc7d] && !reverb.select(batch[0xc7c])) break;
                        if (pauseVoices || stopCue)
                        {
                            for (unsigned voice = 0; voice < kVoices; ++voice)
                                if ((occupiedVoices & (uint64_t(1) << voice)) && (stopCue || voice + 1 != speech.handle))
                                {
                                    engineVoices[voice].action = PcmLoopVoiceUpdate::Action::Stop;
                                    occupiedVoices &= ~(uint64_t(1) << voice);
                                    engineVoiceWork = true;
                                }
                        }
                        if (speechSlot < kVoices)
                        {
                            speechUpdate.left = speechUpdate.right = int16_t(status[9] << 7);
                            engineVoices[speechSlot] = std::move(speechUpdate);
                            engineVoiceWork = true;
                        }
                        m_controlStage = 5;
                        if (m_retail)
                        {
                            auto before = std::make_tuple(engines, occupiedVoices, engineVoices, engineVoiceWork, skidPitches, roadPitches, effect20Pitches, selectorPitches, selectorRepeats, effect32Voices, playerEffect32Voices, effect4Voices, effect8Voices, alternateEngineVoices, nextVariants, shotRandom);
                            if (!prepareEnginePlayback(engines, status, retailLevelRecord,
                            soundEnabled && !stopCue && !closeEngines, occupiedVoices, engineVoices, engineVoiceWork, skidPitches, roadPitches, effect20Pitches, selectorPitches, selectorRepeats, effect32Voices, playerEffect32Voices, effect4Voices, effect8Voices, alternateEngineVoices, nextVariants, shotRandom, listeners, !cueEnabled))
                            {
                                std::tie(engines, occupiedVoices, engineVoices, engineVoiceWork, skidPitches, roadPitches, effect20Pitches, selectorPitches, selectorRepeats, effect32Voices, playerEffect32Voices, effect4Voices, effect8Voices, alternateEngineVoices, nextVariants, shotRandom) = std::move(before);
                                noteSkipped("engine sound", m_engineRejection.index);
                            }
                        }
                        m_controlStage = 6;
                        if (m_retail && !prepareEmitterPlayback(emitters, status, listeners,
                            soundEnabled && !audioPaused, stopCue || releaseBanks, occupiedVoices, engineVoices, engineVoiceWork, nextVariants, !cueEnabled)) break;
                        // Bulk stop mixed with one-shot starts needs ordered
                        // sink transactions. Do not collapse that sequence.
                        if (shotRequests && (stopCue || releaseBanks || pauseVoices)) break;
                        m_controlStage = 7;
                        bool shotsReady = true;
                        for (unsigned i = 0; shotsReady && i < shotRequests; ++i)
                        {
                            auto &shot = shots[i];
                            shotsReady = prepareEmitterPlayback(std::span<Emitter>(&shot.emitter, 1),
                                shot.status, listeners, shot.enabled, false, occupiedVoices,
                                engineVoices, engineVoiceWork, nextVariants, !cueEnabled, true);
                            if (shotsReady) lastShotPitch = shot.emitter.pitch;
                            if (shot.emitter.handle) ++shotStarts;
                        }
                        if (!shotsReady) break;
                        m_controlStage = 8;
                        for (unsigned voice = 0; voice < kVoices; ++voice)
                        {
                            const auto action = engineVoices[voice].action;
                            const uint64_t bit = uint64_t(1) << voice;
                            if (action == PcmLoopVoiceUpdate::Action::Stop || !bankVoices[voice].empty() ||
                                voice + 1 == speech.handle) reverbMask &= ~bit;
                            else if (action == PcmLoopVoiceUpdate::Action::Start) reverbMask |= bit;
                        }
                        // D40C allocates the background pair with flag1: DBF0
                        // calls 2984 (dry). The positional pair uses reverb.
                        for (unsigned layer = 0; layer < 2; ++layer)
                            if (tornado[layer].handle)
                                reverbMask &= ~(uint64_t(1) << (tornado[layer].handle - 1));
                        std::array<PcmReverbUpdate, 2> effectUpdates{};
                        if (m_retail && reverb.preset >= 0 && (reverb.flags & 1))
                        {
                            if (!loadRetailReverbTables()) break;
                            effectUpdates[1] = reverb.advance(m_reverbTables, reverbMask);
                        }
                        const bool effectWork = effectUpdates[1].action != PcmReverbUpdate::Action::Keep;
                        std::array<uint8_t, 0x2c0> payload{};
                        std::copy(status.begin(), status.end(), payload.begin() + 4);
                        if (m_voiceoverReleases + unsigned(speechDone) + unsigned(stopMovie || stopMusic) > 10) break;
                        unsigned events = m_voiceoverReleases;
                        for (unsigned i = 0; i < events; ++i) payload[0x40 + i * 64] = 8;
                        if (speechDone) payload[0x40 + events++ * 64] = 2;
                        writeWord(payload.data(), events);
                        // Check the reply destination before handing owned audio
                        // to the sink. Nothing consumes a pending status payload.
                        if (!m_host.writeGuest(m_eeBuffer, payload.data(), payload.size()))
                            return {true, false, {}};
                        if (bankVoiceCommands || engineVoiceWork || effectWork)
                        {
                            for (unsigned voice = 0; voice < 24; ++voice)
                                if (cueMask & (uint64_t(1) << voice)) bankVoices[voice] = m_cuePcm;
                            if (!m_host.queuePcmVoiceBatch(bankVoices, engineVoices, effectUpdates)) noteSkipped("a voice update", m_lastOpcode);
                        }
                        else if (cueMask)
                        {
                            if (!m_host.queuePcmVoices(m_cuePcm.data(), uint32_t(m_cuePcm.size() / 2), cueMask))
                                noteSkipped("a cue", 0);
                        }
                        // Key-off retires voices through the same transaction;
                        // it must not erase the separately retained effect tail.
                        SifCommandReply close{0, {}};
                        if (stopMovie || stopMusic)
                        {
                            // Retail 0xCDDC closes either queue through the same
                            // serialized transport: music subcommand 1/event 7,
                            // movie subcommand 3/event 13. Release all remaining
                            // inputs only after the close notification is ACKed.
                            auto &stream = stopMusic ? m_music : m_movie;
                            m_host.stopStereoStream();
                            stream.playing = stream.open = false;
                            stream.count = 0;
                            stream.bytes = 0;
                            stream.buffers = {};
                            stream.history = {};
                            stream.closeSlot = m_statusSlot;
                            m_statusSlot = (m_statusSlot + 1) & 7;
                            stream.closePending = true;
                            stream.releasePending = true;
                            ++stream.closes;
                            close.packet.resize(64);
                            writeWord(close.packet.data(), 64);
                            close.packet[0x1c] = 2;
                            close.packet[0x1d] = 6;
                            close.packet[0x1e] = stream.closeSlot;
                            close.packet[0x1f] = stopMusic ? 1 : 3;
                            payload[0x40 + events++ * 64] = stopMusic ? 7 : 13;
                            writeWord(payload.data(), events);
                            if (!m_host.writeGuest(m_eeBuffer, payload.data(), payload.size()))
                                return {true, false, {}};
                        }
                        if (startMovie || startMusic)
                        {
                            if (!m_host.beginStereoStream(22050))
                            {
                                m_host.log(LogLevel::Warning, "Rumble AUDIO: stereo output unavailable; stream start skipped");
                            }
                            (startMusic ? m_music : m_movie).playing = true;
                        }
                        if (m_movie.playing || m_music.playing)
                        {
                            auto &stream = m_music.playing ? m_music : m_movie;
                            m_host.mixStereoStream(status[m_music.playing ? 6 : 7], status[1] == 0);
                            while (stream.count && events < 10)
                            {
                                auto history = stream.history;
                                std::vector<int16_t> pcm;
                                if (!decodeStereoChunk(stream.buffers[0], history, pcm) ||
                                    !m_host.queueStereoStream(pcm.data(), static_cast<uint32_t>(pcm.size() / 2))) break;
                                // Both channels are now owned by the bounded host
                                // staging queue (the SPU-storage equivalent).
                                stream.history = history;
                                stream.stagedFrames += pcm.size() / 2;
                                stream.bytes -= stream.buffers[0].bytes.size();
                                for (unsigned slot = 1; slot < stream.count; ++slot)
                                    stream.buffers[slot - 1] = std::move(stream.buffers[slot]);
                                stream.buffers[--stream.count] = {};
                                payload[0x40 + events++ * 64] = m_music.playing ? 6 : 12;
                                ++stream.released;
                            }
                            writeWord(payload.data(), events);
                            if (!m_host.writeGuest(m_eeBuffer, payload.data(), payload.size()))
                                return {true, false, {}};
                        }
                        SifCommandReply ack{0, {packet.begin(), packet.end()}};
                        writeWord(ack.packet.data(), 64);
                        writeWord(ack.packet.data() + 4, 0);
                        writeWord(ack.packet.data() + 8, 0);
                        ack.packet[0x1c] = 3;
                        SifCommandReply update{0, std::vector<uint8_t>(64)};
                        writeWord(update.packet.data(), 64u | (0x2c0u << 8));
                        writeWord(update.packet.data() + 4, m_eeBuffer);
                        writeWord(update.packet.data() + 0x14, 0x2c0);
                        update.packet[0x1c] = 2;
                        update.packet[0x1d] = 5;
                        update.packet[0x1e] = m_statusSlot;
                        writeWord(update.packet.data() + 0x20, m_eeBuffer);
                        m_status = status;
                        m_ambientStream = ambientStream;
                        m_ambientObject = ambientObject;
                        m_ambientPosition = ambientPosition;
                        m_engineStream = engineStream;
                        m_enginePlayer = enginePlayer;
                        m_streamStopRequested = streamStopRequested;
                        m_soundEnabled = soundEnabled;
                        m_levelResets = levelResets;
                        m_retailLevelRecord = retailLevelRecord;
                        m_engines = engines;
                        m_skidPitches = skidPitches;
                        m_roadPitches = roadPitches;
                        m_effect20Pitches = effect20Pitches;
                        m_selectorPitches = selectorPitches;
                        m_selectorRepeats = selectorRepeats;
                        m_effect32Voices = effect32Voices;
                        m_playerEffect32Voices = playerEffect32Voices;
                        m_effect4Voices = effect4Voices;
                        m_effect8Voices = effect8Voices;
                        m_alternateEngineVoices = alternateEngineVoices;
                        m_listeners = listeners;
                        m_emitters = emitters;
                        m_tornado = tornado;
                        m_tornadoCommands += tornadoCommands;
                        m_shotRandom = shotRandom;
                        m_shotRequests += shotRequests;
                        m_shotStarts += shotStarts;
                        m_lastShotPitch = lastShotPitch;
                        m_engineAliasesReady = engineAliasesReady;
                        m_engineUpdates = engineUpdates;
                        m_environmentEnabled = environmentEnabled;
                        m_reverb = reverb; m_reverbMask = reverbMask;
                        m_cueEnabled = cueEnabled;
                        m_cueVoice = cueVoice;
                        m_cueCommands += cueCount;
                        if (releaseBanks)
                        {
                            m_soundBanks = {};
                            m_soundTables = {};
                            m_pendingBank = {};
                            m_soundDefinitions.clear();
                            m_bankAllocatedBytes = 0;
                        }
                        else for (unsigned i = 0; i < nextVariants.size(); ++i)
                            m_soundDefinitions[i].lastVariant = nextVariants[i];
                        m_bankVoiceCommands += bankVoiceCommands;
                        if (bankVoiceCommands)
                        {
                            m_lastBankSound = lastBankSound;
                            m_lastBankVoiceFrames = lastBankFrames;
                            m_lastBankVoiceHash = lastBankHash;
                        }
                        m_controlStage = 0;
                        m_statusPending = true;
                        m_speech = speech;
                        m_audioPaused = audioPaused;
                        m_speechStarts += startSpeech;
                        m_speechCompletions += speechDone;
                        if (startSpeech) { m_speechFrames = speechFrames; m_speechHash = speechHash; }
                        m_voiceoverReleases = 0;
                        ++m_batches;
                        if (stopMovie || stopMusic)
                        {
                            m_deferredStatus = std::move(update);
                            return {true, true, {}, {std::move(ack), std::move(close)}};
                        }
                        return {true, true, {}, {std::move(ack), std::move(update)}};
                    } while (false);
                    m_rejectLine = m_controlStage;
                    noteSkipped("a whole batch, opcode", m_lastOpcode);
                    if (auto result = handleSilentBatch(packet, batch, true); result.success) return result;
                }
                ++m_unsupported;
                // Do not acknowledge work that has not been implemented. Record
                // one diagnostic per kind (bounded), so the next reverse step is visible.
                const uint32_t bit = 1u << (m_lastKind < 31 ? m_lastKind : 31);
                if (!(m_loggedKinds & bit))
                {
                    m_loggedKinds |= bit;
                    std::ostringstream out;
                    out << "Rumble AUDIO: pending command support; state=" << unsigned(packet[0x1c])
                        << " kind=" << m_lastKind << " slot=" << unsigned(packet[0x1e])
                        << " subcommand=" << unsigned(packet[0x1f])
                        << " bytes=" << command.extra.size;
                    if (m_lastKind == 5)
                        out << " control_stage=" << m_controlStage << " batch_count=" << m_lastBatchCount << " first_opcode=" << m_lastOpcode
                            << " command_headers=" << batchCommands
                            << " engine_update_mask=0x" << std::hex << m_lastEngineUpdateMask
                            << " engine_init_mask=0x" << m_lastEngineInitMask
                            << " player_update_mask=0x" << m_lastPlayerUpdateMask << std::dec;
                    if (m_lastKind == 5 && m_engineRejection.command == m_commands)
                        out << " engine_rejection=" << unsigned(m_engineRejection.reason)
                            << " engine_index=" << m_engineRejection.index;
                    // Control opcode fields are stale for resource transfers.
                    // Keep just their bounded header evidence in the same log.
                    if (m_lastKind <= 2 && command.extra.size >= 40)
                    {
                        std::array<uint8_t, 40> header{};
                        if (m_host.readGuest(command.extraDestination, header.data(), header.size()))
                            out << " resource_tag=0x" << std::hex << readWord(header.data() + 0x1c)
                                << " source=0x" << readWord(packet.data() + 0x10)
                                << " payload_pointer=0x" << readWord(header.data())
                                << " destination=0x" << command.extraDestination << std::dec
                                << " payload_bytes=" << readWord(header.data() + 0x24);
                    }
                    m_host.log(LogLevel::Warning, out.str());
                }
                // local: without an acknowledgement the game waits for ever. Carry on without this sound.
                if (packet[0x1c] == 2)
                {
                    if (m_lastKind == 4 && m_voiceoverReleases < 10) ++m_voiceoverReleases;
                    return {true, true, {}, {makeAck(packet)}};
                }
                return {true, false, {}};
            }

            void appendDebugMetrics(std::vector<DebugMetric> &metrics) const override
            {
                std::lock_guard lock(m_mutex);
                metrics.push_back({"diagnostic_sound_disabled", m_diagnosticSilent});
                metrics.push_back({"diagnostic_sound_skipped_commands", m_silentCommands});
                metrics.push_back({"transfer_ready", m_ready});
                metrics.push_back({"ee_buffer", m_eeBuffer, true});
                metrics.push_back({"ee_size", m_eeSize, true});
                metrics.push_back({"iop_allocation", m_iopBuffer, true});
                metrics.push_back({"commands", m_commands});
                metrics.push_back({"unsupported_commands", m_unsupported});
                metrics.push_back({"last_kind", m_lastKind});
                metrics.push_back({"control_batches", m_batches});
                metrics.push_back({"status_acknowledgements", m_statusAcks});
                metrics.push_back({"status_pending", m_statusPending});
                metrics.push_back({"last_batch_count", m_lastBatchCount});
                metrics.push_back({"last_opcode", m_lastOpcode});
                // 1 packet,2 commands,3 listener,4 engine state,5 engine playback,
                // 6 emitters,7 positional shots,8 publication/sink;0 accepted.
                metrics.push_back({"control_rejection_stage", m_controlStage});
                metrics.push_back({"general_voice_capacity", m_cueEnabled ? kVoices - 24u : kVoices});
                metrics.push_back({"pcm_active_voice_mask", m_host.activePcmVoiceMask(), true});
                metrics.push_back({"stream_stop_requested", m_streamStopRequested});
                metrics.push_back({"voiceover_bytes", m_voiceover.size()});
                metrics.push_back({"voiceover_uploads", m_voiceoverUploads});
                metrics.push_back({"voiceover_data_hash", m_voiceoverHash});
                metrics.push_back({"voiceover_pending_releases", m_voiceoverReleases});
                metrics.push_back({"speech_handle", m_speech.handle});
                metrics.push_back({"speech_id", m_speech.id});
                metrics.push_back({"speech_playing", m_speech.playing});
                metrics.push_back({"speech_paused", m_speech.paused});
                metrics.push_back({"audio_paused", m_audioPaused});
                metrics.push_back({"speech_starts", m_speechStarts});
                metrics.push_back({"speech_completions", m_speechCompletions});
                metrics.push_back({"speech_pcm_frames", m_speechFrames});
                metrics.push_back({"speech_pcm_hash", m_speechHash});
                metrics.push_back({"sound_enabled", m_soundEnabled});
                metrics.push_back({"cue_commands", m_cueCommands});
                metrics.push_back({"cue_next_voice", m_cueVoice});
                metrics.push_back({"cue_enabled", m_retail && m_cueEnabled});
                metrics.push_back({"cue_pcm_frames", m_cuePcm.size() / 2});
                metrics.push_back({"cue_submitted_frames", m_host.pcmVoiceFramesSubmitted()});
                metrics.push_back({"bank_voice_commands", m_bankVoiceCommands});
                metrics.push_back({"bank_voice_last_sound", m_lastBankSound});
                metrics.push_back({"bank_voice_last_frames", m_lastBankVoiceFrames});
                metrics.push_back({"bank_voice_last_pcm_hash", m_lastBankVoiceHash});
                metrics.push_back({"bank_voice_active_mask", m_host.activePcmVoiceMask() & 0xffffff000000ull});
                metrics.push_back({"immediate_commands", m_immediateCommands});
                metrics.push_back({"movie_queue_open", m_movie.open});
                metrics.push_back({"movie_queued_buffers", m_movie.count});
                metrics.push_back({"movie_queued_bytes", m_movie.bytes});
                metrics.push_back({"movie_playing", m_movie.playing});
                metrics.push_back({"movie_staged_frames", m_movie.stagedFrames});
                metrics.push_back({"movie_released_inputs", m_movie.released});
                metrics.push_back({"movie_close_pending", m_movie.closePending});
                metrics.push_back({"movie_release_pending", m_movie.releasePending});
                metrics.push_back({"movie_closes", m_movie.closes});
                metrics.push_back({"movie_close_acknowledgements", m_movie.closeAcks});
                metrics.push_back({"music_queue_open", m_music.open});
                metrics.push_back({"music_queued_buffers", m_music.count});
                metrics.push_back({"music_queued_bytes", m_music.bytes});
                metrics.push_back({"music_playing", m_music.playing});
                metrics.push_back({"music_staged_frames", m_music.stagedFrames});
                metrics.push_back({"music_released_inputs", m_music.released});
                metrics.push_back({"music_close_pending", m_music.closePending});
                metrics.push_back({"music_release_pending", m_music.releasePending});
                metrics.push_back({"music_closes", m_music.closes});
                metrics.push_back({"music_close_acknowledgements", m_music.closeAcks});
                metrics.push_back({"level_resets", m_levelResets});
                metrics.push_back({"last_engine_update_mask", m_lastEngineUpdateMask, true});
                metrics.push_back({"last_engine_init_mask", m_lastEngineInitMask, true});
                metrics.push_back({"last_player_update_mask", m_lastPlayerUpdateMask, true});
                if (m_retail)
                {
                    unsigned tableCount = 0;
                    for (unsigned i = 0; i < m_soundTables.size(); ++i)
                    {
                        const auto &table = m_soundTables[i];
                        if (table.payload.empty()) continue;
                        ++tableCount;
                        const auto prefix = "sound_table_" + std::to_string(i);
                        uint64_t hash = 14695981039346656037ull;
                        for (const auto byte : table.payload) hash = (hash ^ byte) * 1099511628211ull;
                        metrics.push_back({prefix + "_bytes", table.payload.size()});
                        metrics.push_back({prefix + "_banks", readHalf(table.payload.data() + 2)});
                        metrics.push_back({prefix + "_descriptors", table.descriptors});
                        metrics.push_back({prefix + "_hash", hash, true});
                    }
                    metrics.push_back({"sound_table_count", tableCount});
                    metrics.push_back({"bank_header_pending", !m_pendingBank.header.empty()});
                    metrics.push_back({"bank_allocated_bytes", m_bankAllocatedBytes});
                    metrics.push_back({"sound_definition_count", m_soundDefinitions.size()});
                    unsigned variants = 0, bankCount = 0;
                    for (const auto &definition : m_soundDefinitions) variants += unsigned(definition.variants.size());
                    metrics.push_back({"sound_variant_count", variants});
                    for (unsigned i = 0; i < m_soundBanks.size(); ++i)
                    {
                        const auto &bank = m_soundBanks[i];
                        if (bank.header.empty()) continue;
                        ++bankCount;
                        const auto prefix = "sound_bank_" + std::to_string(i);
                        unsigned loops = 0;
                        uint64_t hash = 14695981039346656037ull;
                        for (const auto byte : bank.body) hash = (hash ^ byte) * 1099511628211ull;
                        for (const auto &sample : bank.samples) loops += sample.repeats;
                        metrics.push_back({prefix + "_id", bank.identity});
                        metrics.push_back({prefix + "_bytes", bank.body.size()});
                        metrics.push_back({prefix + "_samples", bank.samples.size()});
                        metrics.push_back({prefix + "_loops", loops});
                        metrics.push_back({prefix + "_hash", hash, true});
                    }
                    metrics.push_back({"sound_bank_count", bankCount});
                    metrics.push_back({"level_environment", unsigned(m_retailLevelRecord[1]) * 2 + m_retailLevelRecord[2]});
                    metrics.push_back({"level_engine_count", m_retailLevelRecord[3]});
                    metrics.push_back({"engine_aliases_ready", m_engineAliasesReady});
                metrics.push_back({"engine_updates", m_engineUpdates});
                // One retained failure, overwritten on the next rejection. The
                // command ID distinguishes this evidence from later failures.
                if (m_engineRejection.reason != EngineReject::None)
                {
                    const auto &rejected = m_engineRejection;
                    metrics.push_back({"engine_rejection_command", rejected.command});
                    metrics.push_back({"engine_rejection_reason", uint64_t(rejected.reason)});
                    metrics.push_back({"engine_rejection_index", rejected.index});
                    metrics.push_back({"engine_rejection_state_type", rejected.state[0], true});
                    metrics.push_back({"engine_rejection_bank_slot", rejected.state[2]});
                    metrics.push_back({"engine_rejection_flags", readWord(rejected.state.data() + 0x94), true});
                    for (unsigned word = 0; word < rejected.record.size() / 4; ++word)
                        metrics.push_back({"engine_rejection_record_" + std::to_string(word),
                            readWord(rejected.record.data() + word * 4), true});
                    for (unsigned word = 0; word < 3; ++word)
                        metrics.push_back({"engine_rejection_listener_" + std::to_string(word),
                            readWord(rejected.listener.data() + word * 4), true});
                }
                    metrics.push_back({"level_environment_enabled", m_environmentEnabled});
                    metrics.push_back({"reverb_tables_ready", m_reverbTablesReady});
                    metrics.push_back({"reverb_mode", uint64_t(m_reverb.mode)});
                    metrics.push_back({"reverb_preset", uint64_t(int64_t(m_reverb.preset))});
                    metrics.push_back({"reverb_depth_q16", uint64_t(m_reverb.depth)});
                    metrics.push_back({"reverb_flags", m_reverb.flags});
                    metrics.push_back({"reverb_voice_mask", m_reverbMask, true});
                    for (unsigned engine = 0; engine < m_retailLevelRecord[3]; ++engine)
                    {
                        metrics.push_back({"level_engine_config_" + std::to_string(engine),
                            readWord(m_retailLevelRecord.data() + 6 + engine * 4), true});
                        const auto prefix = "engine_" + std::to_string(engine);
                        const auto &state = m_engines[engine];
                        metrics.push_back({prefix + "_bank_slot", state[2]});
                        metrics.push_back({prefix + "_gear", state[3], true});
                        metrics.push_back({prefix + "_voice_handle", readWord(state.data() + 0x38)});
                        metrics.push_back({prefix + "_skid_voice_handle", readWord(state.data() + 0x48)});
                        metrics.push_back({prefix + "_skid_base_pitch", m_skidPitches[engine]});
                        metrics.push_back({prefix + "_road_voice_handle", readWord(state.data() + 0x44)});
                        metrics.push_back({prefix + "_road_base_pitch", m_roadPitches[engine]});
                        metrics.push_back({prefix + "_effect20_voice_handle", readWord(state.data() + 0x4c)});
                        metrics.push_back({prefix + "_effect32_voice_handle", readWord(state.data() + 0x3c)});
                        metrics.push_back({prefix + "_effect32_alias", m_effect32Voices[engine].alias});
                        metrics.push_back({prefix + "_effect32_secondary_handle", readWord(state.data() + 0x40)});
                        metrics.push_back({prefix + "_effect32_countdown", readWord(state.data() + 0x70)});
                        metrics.push_back({prefix + "_effect32_ramp", readHalf(state.data() + 0x74)});
                        metrics.push_back({prefix + "_effect32_trigger", readHalf(state.data() + 0x76)});
                        metrics.push_back({prefix + "_effect4_voice_handle", readWord(m_engines[engine].data() + 0x50)});
                        metrics.push_back({prefix + "_effect8_voice_handle", readWord(state.data() + 0x54)});
                        metrics.push_back({prefix + "_effect32_start_offset", m_effect32Voices[engine].startOffset, true});
                        metrics.push_back({prefix + "_program2_voice_handle", readWord(state.data() + 0x58)});
                        metrics.push_back({prefix + "_program2_pitch_scale", readWord(state.data() + 0x88)});
                        metrics.push_back({prefix + "_selector_effect_voice_handle", readWord(state.data() + 0x5c)});
                        metrics.push_back({prefix + "_alternate_engine_voice_handle", readWord(state.data() + 0x60)});
                        metrics.push_back({prefix + "_mapped_rpm", readWord(state.data() + 0x20)});
                        metrics.push_back({prefix + "_flags", readWord(state.data() + 0x94), true});
                        metrics.push_back({prefix + "_x", readWord(state.data() + 0x28), true});
                    }
                }
                metrics.push_back({"positional_shot_requests", m_shotRequests});
                metrics.push_back({"positional_shot_starts", m_shotStarts});
                metrics.push_back({"positional_shot_last_pitch", m_lastShotPitch});
                metrics.push_back({"positional_shot_rng_cursor", uint64_t(m_shotRandom.cursor)});
                metrics.push_back({"listener_0_x", readWord(m_listeners[0].data()), true});
                metrics.push_back({"positional_emitters", uint64_t(std::count_if(m_emitters.begin(), m_emitters.end(),
                    [](const auto &e) { return e.active; }))});
                metrics.push_back({"positional_voices", uint64_t(std::count_if(m_emitters.begin(), m_emitters.end(),
                    [](const auto &e) { return e.handle != 0; }))});
                metrics.push_back({"listener_0_matrix_xx", readWord(m_listeners[0].data() + 12), true});
                metrics.push_back({"ambient_stream", m_ambientStream, true});
                metrics.push_back({"ambient_object", m_ambientObject, true});
                metrics.push_back({"ambient_x_bits", m_ambientPosition[0], true});
                metrics.push_back({"ambient_y_bits", m_ambientPosition[1], true});
                metrics.push_back({"ambient_z_bits", m_ambientPosition[2], true});
                metrics.push_back({"tornado_commands", m_tornadoCommands});
                for (unsigned i = 0; i < m_tornado.size(); ++i)
                    metrics.push_back({"tornado_voice_" + std::to_string(i), m_tornado[i].handle});
                metrics.push_back({"engine_stream", m_engineStream, true});
                metrics.push_back({"engine_player", m_enginePlayer});
            }

        private:
            // Not an audio implementation. This opt-in test completes known
            // sound requests silently; stream consumption is intentionally eager.
            // EE sound command generation/transfers still run to preserve the game.
            SifCommandResult handleSilentBatch(const std::array<uint8_t, 64> &packet,
                const std::array<uint8_t, 0xcc0> &batch, bool lastResort = false)
            {
                if (m_lastBatchCount > 40 || m_eeSize < 0x2c0) return {true, false, {}};
                auto status = m_status;
                auto movie = m_movie;
                auto music = m_music;
                bool stopMovie = false, stopMusic = false, speechDone = false;
                status[1] = batch[5];
                for (unsigned i = 0; i < m_lastBatchCount; ++i)
                {
                    const auto *record = batch.data() + 0x40 + i * 64;
                    switch (record[0])
                    {
                    case 1: if (!music.open) { if (lastResort) break; return {true, false, {}}; } music.playing = !lastResort || m_host.beginStereoStream(22050); break;
                    case 11: if (!movie.open) { if (lastResort) break; return {true, false, {}}; } movie.playing = !lastResort || m_host.beginStereoStream(22050); break;
                    case 14: stopMovie = movie.open; break;
                    case 9: case 5: case 17: case 25: stopMusic = music.open; break;
                    case 24: speechDone = true; break;
                    case 2: speechDone = false; break;
                    case 31:
                        if (record[1] > 2) return {true, false, {}};
                        status[2] = record[1]; break;
                    case 10: {
                        const uint8_t v = record[2];
                        switch (record[1]) {
                        case 1: status[3] = v; status[4] = (uint32_t(v) * 0x3333) >> 14; status[7] = std::min(v, status[5]); break;
                        case 2: status[5] = v; status[6] = musicLevel(v); status[7] = std::min(v, status[3]); break;
                        case 3: status[7] = v; break;
                        case 4: status[8] = status[9] = v; break;
                        case 5: status[10] = v; status[11] = engineLevel(v); break;
                        default: return {true, false, {}};
                        }
                        break;
                    }
                    case 3: case 4: case 15: case 16: case 20: case 22: case 23:
                    case 26: case 27: case 28: case 32: case 33: break;
                    default: if (lastResort) break; ++m_unsupported; return {true, false, {}};
                    }
                }
                if (stopMovie && stopMusic) return {true, false, {}};
                unsigned events = m_voiceoverReleases;
                if (events + unsigned(speechDone) + unsigned(stopMovie || stopMusic) > 10)
                    return {true, false, {}};
                std::array<uint8_t, 0x2c0> payload{};
                std::copy(status.begin(), status.end(), payload.begin() + 4);
                for (unsigned i = 0; i < events; ++i) payload[0x40 + i * 64] = 8;
                if (speechDone) payload[0x40 + events++ * 64] = 2;
                auto nextSlot = m_statusSlot;
                SifCommandReply close{0, {}};
                if (stopMovie || stopMusic)
                {
                    auto &stream = stopMusic ? music : movie;
                    stream.open = stream.playing = false;
                    stream.count = 0; stream.bytes = 0; stream.buffers = {}; stream.history = {};
                    stream.closeSlot = nextSlot;
                    nextSlot = (nextSlot + 1) & 7;
                    stream.closePending = stream.releasePending = true;
                    ++stream.closes;
                    close.packet.resize(64);
                    writeWord(close.packet.data(), 64);
                    close.packet[0x1c] = 2; close.packet[0x1d] = 6;
                    close.packet[0x1e] = stream.closeSlot; close.packet[0x1f] = stopMusic ? 1 : 3;
                    payload[0x40 + events++ * 64] = stopMusic ? 7 : 13;
                }
                if (!lastResort) for (auto *stream : {&music, &movie}) // the sink takes them with the next batch
                    while (stream->playing && stream->count && events < 10)
                    {
                        stream->bytes -= stream->buffers[0].bytes.size();
                        for (unsigned i = 1; i < stream->count; ++i)
                            stream->buffers[i - 1] = std::move(stream->buffers[i]);
                        stream->buffers[--stream->count] = {};
                        ++stream->released;
                        payload[0x40 + events++ * 64] = stream == &music ? 6 : 12;
                    }
                writeWord(payload.data(), events);
                if (!m_host.writeGuest(m_eeBuffer, payload.data(), payload.size())) return {true, false, {}};
                SifCommandReply update{0, std::vector<uint8_t>(64)};
                writeWord(update.packet.data(), 64u | (0x2c0u << 8));
                writeWord(update.packet.data() + 4, m_eeBuffer);
                writeWord(update.packet.data() + 0x14, 0x2c0);
                writeWord(update.packet.data() + 0x20, m_eeBuffer);
                update.packet[0x1c] = 2; update.packet[0x1d] = 5; update.packet[0x1e] = nextSlot;
                m_status = status; m_movie = std::move(movie); m_music = std::move(music);
                m_statusSlot = nextSlot; m_statusPending = true; m_voiceoverReleases = 0;
                ++m_batches; m_silentCommands += m_lastBatchCount;
                if (lastResort)
                {
                    if (stopMovie || stopMusic) m_host.stopStereoStream();
                    bool stopAll = false;
                    for (unsigned i = 0; i < m_lastBatchCount; ++i)
                    {
                        const auto opcode = batch[0x40 + i * 64];
                        if (opcode == 5 || opcode == 16 || opcode == 17 || opcode == 25) stopAll = true;
                        if (opcode == 4) { m_soundEnabled = m_environmentEnabled = true; m_audioPaused = false; }
                        if (opcode == 5 || opcode == 17 || opcode == 25) m_soundEnabled = m_environmentEnabled = false;
                        if (opcode == 25) m_audioPaused = true;
                        if (opcode == 2 || opcode == 5 || opcode == 17 || opcode == 24) m_speech = {};
                        if (opcode == 17)
                        {
                            m_soundBanks = {}; m_soundTables = {}; m_pendingBank = {};
                            m_soundDefinitions.clear(); m_bankAllocatedBytes = 0; m_engineAliasesReady = false;
                        }
                    }
                    if (stopAll)
                    {
                        std::array<std::vector<int16_t>, kVoices> none{};
                        std::array<PcmLoopVoiceUpdate, kVoices> stops{};
                        for (unsigned voice = 0; voice < kVoices; ++voice)
                            if (m_host.activePcmVoiceMask() & (uint64_t(1) << voice)) stops[voice].action = PcmLoopVoiceUpdate::Action::Stop;
                        std::array<PcmReverbUpdate, 2> keep{};
                        m_host.queuePcmVoiceBatch(none, stops, keep);
                    }
                }
                if (stopMovie || stopMusic) {
                    m_deferredStatus = std::move(update);
                    return {true, true, {}, {makeAck(packet), std::move(close)}};
                }
                return {true, true, {}, {makeAck(packet), std::move(update)}};
            }
            struct Emitter
            {
                bool active = false, repeats = false;
                uint16_t alias = 0, basePitch = 0;
                uint8_t handle = 0;
                std::array<uint8_t, 12> position{};
                uint32_t gain = 0x10000, pitch = 0x10000;
            };
            // AUDIO.IRX 0x4D48/0x4BF0 seed the 20-word ring; 0x4C88
            // returns the wrapped sum in v0 (despite its inferred void type).
            struct ShotRandom {
                std::array<uint32_t, 20> words{};
                int cursor = 20;
                ShotRandom() {
                    uint32_t seed = 0xdeadbeef;
                    for (auto &word : words) {
                        const uint32_t upper = (seed >> 16) * 0x41a7;
                        seed = (seed & 0xffff) * 0x41a7 + (upper & 0x7fff) * 0x10000 + (upper >> 15);
                        if (seed & 0x80000000u) seed -= 0x7fffffffu;
                        word = seed;
                    }
                }
                uint32_t next() {
                    int index = cursor - 1, other = cursor + 2;
                    if (index < 0) index = 19;
                    else if (other > 19) other = cursor - 18;
                    cursor = index;
                    return words[index] += words[other];
                }
            };
            using Emitters = std::array<Emitter, 64>;
            using Listeners = std::array<std::array<uint8_t, 52>, 2>;
            using SkidPitches = std::array<uint16_t, 8>;
            struct EngineEffectVoice {
                uint16_t pitch = 0, alias = 0;
                uint32_t startOffset = 0;
                bool repeats = false;
            };
            using EngineEffectVoices = std::array<EngineEffectVoice, 8>;
            using EngineStates = std::array<std::array<uint8_t, 0xdc>, 8>;
            enum class EngineReject : uint8_t {
                None, PlayerType, AlternateProgram, BankSlot, RpmRange, Distance, RpmBeforeInit
            };
            struct EngineRejection {
                EngineReject reason = EngineReject::None;
                unsigned index = 0;
                uint64_t command = 0;
                std::array<uint8_t, 64> record{};
                std::array<uint8_t, 0xdc> state{};
                std::array<uint8_t, 52> listener{};
            };
            struct EngineSurface { uint16_t loop, transient; bool skid; };
            static EngineSurface engineSurface(uint8_t surface)
            {
                // Retail 0x10260, consumed by E940/E948 and B114. -1 means
                // no surface; other out-of-table values fall back to alias 12.
                constexpr std::array<EngineSurface, 20> table{{
                    {128,0,true},{128,0,true},{128,0,true},{129,0,false},{129,0,false},
                    {132,0,false},{136,0,false},{136,0,false},{129,133,false},{134,0,false},
                    {134,0,false},{130,0,false},{130,0,false},{131,0,true},{128,0,true},
                    {12,0,false},{146,0,true},{0,161,false},{0,0,false},{136,0,false}}};
                return surface == 255 ? EngineSurface{0,0,false} :
                    surface < table.size() ? table[surface] : EngineSurface{12,0,false};
            }

            bool prepareEngineState(unsigned index, const uint8_t *record, EngineStates &engines,
                bool &aliasesReady, uint64_t &updates, const Listeners &listeners, ShotRandom &random)
            {
                // Original 0xA244 ignores entries outside the initialized count.
                if (index >= m_retailLevelRecord[3]) return true;
                if (!aliasesReady)
                {
                    // 0xC48C caches common sound aliases before accepting engine
                    // updates. They are looked up in registered definitions, not
                    // confused with resource IDs or loaded bank-slot numbers.
                    const auto present = [&](uint16_t alias) { return hasSoundAlias(alias); };
                    constexpr std::array<uint16_t, 10> required{2, 1, 3, 19, 18, 11, 23, 20, 25, 26};
                    aliasesReady = std::all_of(required.begin(), required.end(), present);
                    const unsigned environment = unsigned(m_retailLevelRecord[1]) * 2 + m_retailLevelRecord[2];
                    if (environment != 15) aliasesReady = aliasesReady && present(0x122) && present(0x15);
                    if (!aliasesReady) return true; // Original leaves this engine untouched.
                }
                auto &state = engines[index];
                const auto reject = [&](EngineReject reason) {
                    m_engineRejection.reason = reason;
                    m_engineRejection.index = index;
                    m_engineRejection.command = m_commands;
                    std::copy_n(record, 64, m_engineRejection.record.begin());
                    m_engineRejection.state = state;
                    m_engineRejection.listener = listeners[0];
                    return false;
                };
                uint32_t flags = readWord(state.data() + 0x94);
                // Single-player type 0 and negative opponent types share the
                // ordinary loop. 0xC788 applies the opponent attenuation below.
                if (static_cast<int8_t>(state[0]) > 0) return reject(EngineReject::PlayerType);
                if (record[0x3c])
                {
                    if (state[2] != record[0x3c] && readWord(state.data() + 0x38)) flags |= 0x10;
                    state[2] = record[0x3c];
                }
                if (record[0x22] || (flags & 0x200))
                {
                    // B730 and BBFC support their original player/opponent effects.
                    // AEEC 0x20000000, BBFC 0x2000 and C07C 0x80000 are handled.
                    // Retain other flags without inventing secondary key-ons.
                    // +3D selects C07C's alias; +1 only clears flag 0x20.
                    // C2C0's engine pitch table is indexed by bank slot, not
                    // environment. C48C's separate alias requirements above
                    // still apply to every non-frontend environment.
                    if (!state[2] || state[2] > 6) return reject(EngineReject::BankSlot);
                    if (record[0x22])
                    {
                        // Retail table 0x10188: slots 1..6 have identical
                        // reference/max/min and zero pitch randomization range.
                        const int64_t range = int64_t(int32_t(readWord(record + 0x30))) -
                            int32_t(readWord(record + 0x34));
                        if (range <= 0 || range > 0x7fffff) return reject(EngineReject::RpmRange);
                        writeWord(state.data() + 4, readWord(record + 0x2c));
                        writeWord(state.data() + 8, 91);
                        writeWord(state.data() + 0xc, 29866);
                        writeWord(state.data() + 0x10, 4096);
                        writeWord(state.data() + 0x1c, 0);
                        writeWord(state.data() + 0x84,
                            uint32_t((uint64_t((29866 - 4096) * 256) * (0x80000000ull / (range * 128))) >> 16));
                        const auto distance = engineDistance(record + 4, listeners[0].data());
                        if (distance < 0) return reject(EngineReject::Distance);
                        writeWord(state.data() + 0xc8, uint32_t(distance));
                        // C2C0 consumes the shared 4C88 sequence twice, even
                        // with a zero first pitch range. Engine initialization
                        // precedes positional-shot commands in the same batch.
                        random.next();
                        writeWord(state.data() + 0x88,
                            uint32_t((uint64_t(random.next()) * 0x4000) >> 32) + 0xe000);
                        flags = (flags & ~0x80u) | 0x200 | (record[0x23] ? 0x80u : 0u);
                    }
                }
                else if (readWord(record + 0x14) != 0) return reject(EngineReject::RpmBeforeInit);
                // Retail 0xA6E4 uses the IOP system clock at 300 Hz (0x1C98),
                // with 15-tick ramp steps and a 60-tick elapsed-time cap.
                // The clock is native monotonic time; all state below remains
                // speculative until the complete command/audio batch commits.
                const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                const auto ticks = uint32_t((uint64_t(milliseconds) * 3) / 10);
                const int64_t previous = int32_t(readWord(state.data() + 0x1c));
                int64_t requested = int32_t(readWord(record + 0x14));
                uint8_t acceleration = record[3];
                const auto gear = static_cast<int8_t>(record[2]);
                if (gear != static_cast<int8_t>(state[3]))
                {
                    if (gear != -1)
                    {
                        const bool up = static_cast<int8_t>(state[3]) < gear;
                        const auto ramp = previous + (up ? 0x855 : -0x855);
                        writeWord(state.data() + 0x14, uint32_t(ramp));
                        if (up ? requested + 1000 < ramp : ramp < requested - 1000)
                        {
                            const auto step = up ? -((ramp - requested) >> 2) : (requested - ramp) >> 2;
                            writeWord(state.data() + 0x18, uint32_t(step));
                            flags |= up ? 2 : 4;
                        }
                        writeWord(state.data() + 0x24, ticks);
                    }
                    state[3] = record[2];
                }
                if (flags & 6)
                {
                    auto elapsed = std::min<int32_t>(int32_t(ticks - readWord(state.data() + 0x24)), 60);
                    int64_t ramp = int32_t(readWord(state.data() + 0x14));
                    const int64_t step = int32_t(readWord(state.data() + 0x18));
                    while (elapsed > 15) { elapsed -= 15; ramp += step; }
                    writeWord(state.data() + 0x24, ticks - uint32_t(elapsed));
                    if (flags & 2)
                    {
                        if (ramp < requested || step > 0) { flags &= ~2u; ramp = requested; }
                        else acceleration = 0;
                    }
                    else if (ramp <= requested && step >= 0) acceleration = 1;
                    else { flags &= ~4u; ramp = requested; }
                    writeWord(state.data() + 0x14, uint32_t(ramp));
                    requested = ramp;
                }
                else requested = std::clamp<int64_t>(requested, previous - 0x855, previous + 0x855);
                const int64_t minimum = readWord(state.data() + 0x10);
                const int64_t mapped = requested > minimum ? minimum +
                    (((requested - minimum) >> 8) * readWord(state.data() + 0x84) >> 8) : requested;
                writeWord(state.data() + 0x1c, uint32_t(requested));
                writeWord(state.data() + 0x20, uint32_t(std::clamp<int64_t>(mapped,
                    minimum, readWord(state.data() + 0xc))));
                // 0xA93C tracks acceleration and requests a new program.
                if (acceleration)
                {
                    if (!(flags & 8)) flags |= 0x10;
                    flags |= 8;
                }
                else
                {
                    if (flags & 8) flags |= 0x10;
                    flags &= ~8u;
                }
                if (!record[1]) flags &= ~0x20u;
                writeWord(state.data() + 0x94, flags);
                std::copy_n(record + 4, 12, state.begin() + 0x28);
                std::copy_n(record + 0x10, 2, state.begin() + 0x34);
                std::copy_n(record + 0x12, 2, state.begin() + 0x76);
                std::copy_n(record + 0x18, 8, state.begin() + 0x68);
                std::copy_n(record + 0x24, 4, state.begin() + 0x80);
                std::copy_n(record + 0x38, 4, state.begin() + 0x90);
                state[0x8d] = record[0x20]; state[0x8c] = record[0x21];
                state[0x8e] = record[0x2a]; state[0x8f] = record[0x2b];
                state[0x7a] = record[0x3d];
                ++updates;
                return true;
            }

            bool hasSoundAlias(uint16_t alias) const
            {
                for (const auto &definition : m_soundDefinitions)
                    for (unsigned slot = 0; slot < 4; ++slot)
                        if (readHalf(definition.parameters.data() + 8 + slot * 2) == alias) return true;
                return false;
            }

            static int64_t engineDistance(const uint8_t *position, const uint8_t *listener)
            {
                // Original 0x525C / 0x4E20 integer approximation. Bound this
                // frontend path before signed arithmetic or reciprocal overflow.
                const auto axis = [&](unsigned at) -> int64_t {
                    return int64_t(int32_t(readWord(position + at))) - int32_t(readWord(listener + at));
                };
                auto hypot = [](int64_t x, int64_t y) {
                    int64_t a = x < 0 ? -x : x, b = y < 0 ? -y : y;
                    if (a < b) std::swap(a, b);
                    if ((a >> 1) < b) { const auto old = b; b = a - b; a = (a * 75 + old * 106) >> 7; }
                    return a + (b >> 2) - (b >> 6);
                };
                const auto distance = hypot(hypot(axis(0), axis(4)), axis(8));
                return distance <= 0x1000000 ? distance : -1;
            }

            static unsigned freeVoice(uint64_t occupied, bool sharedCores)
            {
                // Retail 0xD6E0 initializes48 general voice records. Native cue
                // playback directly cycles core0 before level initialization;
                // keep that reservation until opcode16 disables those cues.
                // Native slot numbers are private handles, not IOP voice IDs.
                for (unsigned index = 0; index < (sharedCores ? kVoices : kVoices - 24u); ++index)
                {
                    const unsigned slot = (index + 24) % kVoices;
                    if (!(occupied & (uint64_t(1) << slot))) return slot;
                }
                // Priority/quiet-voice replacement (0xD7E8) is still gated;
                // never overwrite a retained owner to fake a successful request.
                return kVoices;
            }

            bool prepareEnginePlayback(EngineStates &engines, const std::array<uint8_t, 16> &status,
                const std::array<uint8_t, 64> &level, bool enabled, uint64_t &occupied,
                std::array<PcmLoopVoiceUpdate, kVoices> &voices, bool &work,
                SkidPitches &skidPitches, SkidPitches &roadPitches, SkidPitches &effect20Pitches, SkidPitches &selectorPitches,
                std::array<bool, 8> &selectorRepeats, EngineEffectVoices &effect32Voices, EngineEffectVoices &playerEffect32Voices, EngineEffectVoices &effect4Voices, EngineEffectVoices &effect8Voices, EngineEffectVoices &alternateEngineVoices,
                std::vector<uint8_t> &variants, ShotRandom &random,
                const Listeners &listeners, bool sharedCores) const
            {
                // 0xC788 sorts by decreasing audibility before allocating voices.
                const auto attenuationFor = [&](const auto &state) -> int64_t {
                    const auto distance = engineDistance(state.data() + 0x28, listeners[0].data());
                    if (distance < 0) return INT64_MIN;
                    int64_t gain = distance <= 0x1000 ? 0x10000 : distance <= 0xf000 ?
                        0x10000 - (((distance - 0x1000) * 0xdb6d) >> 16) :
                        0x4000 - (((distance - 0xf000) * 0x1d41) >> 16);
                    if (static_cast<int8_t>(state[0]) < 0) gain = (gain * 0xc000) >> 16;
                    return gain;
                };
                std::array<unsigned, 8> order{0,1,2,3,4,5,6,7};
                std::stable_sort(order.begin(), order.end(), [&](unsigned a, unsigned b) {
                    return attenuationFor(engines[a]) > attenuationFor(engines[b]);
                });
                for (const unsigned index : order)
                {
                    auto &state = engines[index];
                    auto flags = readWord(state.data() + 0x94);
                    // Native handle is voice index + 1, replacing the original
                    // private IOP voice pointer at +0x38; never exposed to EE.
                    const auto handle = readWord(state.data() + 0x38);
                    const auto stop = [&](unsigned offset) {
                        const auto owned = readWord(state.data() + offset);
                        if (owned)
                        {
                            voices[owned - 1].action = PcmLoopVoiceUpdate::Action::Stop;
                            occupied &= ~(uint64_t(1) << (owned - 1));
                            writeWord(state.data() + offset, 0);
                            work = true;
                        }
                    };
                    // Original 0xC258 releases secondary voices on bank changes.
                    if (!enabled || m_engines[index][2] != state[2])
                    {
                        stop(0x3c);
                        stop(0x40);
                        effect32Voices[index] = {};
                        playerEffect32Voices[index] = {};
                        stop(0x44);
                        roadPitches[index] = 0;
                        stop(0x48);
                        skidPitches[index] = 0;
                        stop(0x4c);
                        effect20Pitches[index] = 0;
                        stop(0x50);
                        effect4Voices[index] = {};
                        stop(0x54);
                        effect8Voices[index] = {};
                        stop(0x58);
                        stop(0x5c);
                        stop(0x60);
                        alternateEngineVoices[index] = {};
                        selectorPitches[index] = 0;
                    }
                    if (!enabled) { stop(0x38); continue; }
                    if (!(flags & 0x200)) continue;
                    // A41C/C788 select playback by engine/listener state;
                    // the level environment selects reverb, not this loop.
                    if (status[2] < 1 || status[2] > 2 || static_cast<int8_t>(state[0]) > 0) return false;
                    const auto &listener = listeners[0];
                    const auto distance = engineDistance(state.data() + 0x28, listener.data());
                    if (distance < 0) return false;
                    const auto attenuation = attenuationFor(state);
                    // 0xC788 excludes inaudible engines from the update list;
                    // voices survive the -0x200 hysteresis band, then 0xC258
                    // releases all owned engine effects. Track-menu entry moves
                    // the car far away instead of sending a separate stop opcode.
                    if (attenuation <= 0)
                    {
                        if (attenuation < -0x200 && (flags & 1))
                        {
                            stop(0x38);
                            stop(0x3c);
                            stop(0x40);
                            effect32Voices[index] = {};
                            playerEffect32Voices[index] = {};
                            stop(0x44);
                            roadPitches[index] = 0;
                            stop(0x48);
                            skidPitches[index] = 0;
                            stop(0x4c);
                            effect20Pitches[index] = 0;
                            stop(0x50);
                            effect4Voices[index] = {};
                            stop(0x54);
                            effect8Voices[index] = {};
                            stop(0x58);
                            stop(0x5c);
                            stop(0x60);
                            alternateEngineVoices[index] = {};
                            selectorPitches[index] = 0;
                        }
                        continue;
                    }
                    // A244 retains surface/effect flags outside hearing range.
                    // C788 filters those engines before A41C calls B114/AEEC/
                    // B730/BBFC. Only audible work needs these playback paths.
                    // 0x56B4 shifts each Q16 product before summing columns;
                    // 0x5ED4 derives pan from rotated X and unrotated distance.
                    std::array<int64_t, 3> rotated{};
                    for (unsigned column = 0; column < 3; ++column)
                        for (unsigned row = 0; row < 3; ++row)
                        {
                            const auto relative = int64_t(int32_t(readWord(state.data() + 0x28 + row * 4))) -
                                int32_t(readWord(listener.data() + row * 4));
                            const auto coefficient = int32_t(readWord(listener.data() + 12 + row * 12 + column * 4));
                            if (relative < -0x1000000 || relative > 0x1000000 ||
                                coefficient < -0x20000 || coefficient > 0x20000) return false;
                            rotated[column] += (relative * coefficient) >> 16;
                        }
                    const auto magnitude = rotated[0] < 0 ? -rotated[0] : rotated[0];
                    const auto panMagnitude = distance < 2 ? 0 : (magnitude * (0x80000000ull / (distance >> 1))) >> 16;
                    const int64_t pan = rotated[0] < 0 ? int64_t(panMagnitude) : -int64_t(panMagnitude);
                    const auto setGain = [&](PcmLoopVoiceUpdate &voice, int16_t gain) {
                        const auto attenuated = (int64_t(gain) * attenuation) >> 16;
                        auto left = (attenuated * (0x10000 - pan)) >> 16;
                        auto right = (attenuated * (0x10000 + pan)) >> 16;
                        if (rotated[2] < -0x1000 && status[1] == 2)
                        {
                            if (left < right) left = -left;
                            else right = -right;
                        }
                        voice.left = int16_t(left / 2);
                        voice.right = int16_t(right / 2);
                    };
                    const auto delta = std::min<int64_t>((int64_t(readWord(state.data() + 0xc8)) - distance) * 32, 0x10000);
                    const auto denominator = (0x46e58 - delta) >> 1;
                    if (denominator <= 0) return false;
                    const auto doppler = ((0x80000000ull / denominator) * 0x46e58) >> 16;
                    const bool alternateEngine = (flags & 0x80) != 0;
                    // Retail AC64 (Thor/XXS-TOMCAT) uses a fixed program1
                    // engine with Doppler only; A9D0 also scales ordinary RPM.
                    const auto ratio = alternateEngine ? doppler : ((uint64_t(readWord(state.data() + 0x20)) *
                        (0x80000000ull / (uint64_t(readWord(state.data() + 8)) * 128))) >> 16) * doppler >> 16;
                    writeWord(state.data() + 0xc8, uint32_t(distance));
                    writeWord(state.data() + 0xcc, uint32_t(doppler));
                    const auto &bank = m_soundBanks[state[2]];
                    const unsigned program = alternateEngine ? 1 : ((flags >> 3) ^ 1) & 1;
                    if (bank.header.empty() || program >= bank.header[4]) return false;
                    const auto offset = readWord(bank.header.data() + 16 + program * 4);
                    if (!offset || !bank.header[offset]) return false;
                    const auto *tone = bank.header.data() + offset + 4;
                    const auto pitch = (uint64_t(readHalf(tone + 14)) * ratio) >> 16;
                    if (!pitch || pitch > 0x3fff) return false;
                    const unsigned voice = handle ? handle - 1 : freeVoice(occupied, sharedCores);
                    if (voice == kVoices) return false;
                    auto &update = voices[voice];
                    update.pitch = uint16_t(pitch);
                    setGain(update, int16_t(status[11] * 128));
                    // AC64 writes the left gain to both primary channels.
                    if (alternateEngine) update.right = update.left;
                    const bool changedEngine = m_engines[index][2] != state[2] ||
                        ((readWord(m_engines[index].data() + 0x94) ^ flags) & 0x80);
                    if (!handle || changedEngine || (!alternateEngine && (flags & 0x10)))
                    {
                        if (!prepareEngineLoop(bank, tone, update)) return false;
                        update.action = PcmLoopVoiceUpdate::Action::Start;
                    }
                    else update.action = PcmLoopVoiceUpdate::Action::Update;
                    occupied |= uint64_t(1) << voice;
                    writeWord(state.data() + 0x38, voice + 1);
                    writeWord(state.data() + 0x94, alternateEngine ? flags : flags & ~0x10u);
                    work = true;

                    // AC64 owns alias18 at +60 only while accelerating. Its
                    // selected sample survives updates; retirement is staged
                    // with every other engine voice before transaction commit.
                    auto &alternate = alternateEngineVoices[index];
                    const auto alternateHandle = readWord(state.data() + 0x60);
                    if (!alternateEngine || !(flags & 8))
                    {
                        stop(0x60);
                        alternate = {};
                    }
                    else
                    {
                        const unsigned slot = alternateHandle ? alternateHandle - 1 : freeVoice(occupied, sharedCores);
                        if (slot == kVoices) return false; // Priority stealing remains guarded.
                        auto &thrust = voices[slot];
                        if (!alternateHandle)
                        {
                            const auto definition = soundDefinitionForAlias(18);
                            if (definition == m_soundDefinitions.size()) return false;
                            const auto &choices = m_soundDefinitions[definition].variants;
                            if (choices.empty()) return false;
                            const unsigned selected = (variants[definition] + 1) % choices.size();
                            const auto &choice = choices[selected];
                            const auto &thrustBank = m_soundBanks[choice.bank];
                            const auto at = readWord(thrustBank.header.data() + 16 + choice.program * 4);
                            variants[definition] = uint8_t(selected);
                            alternate = {};
                            if (at)
                            {
                                const auto *thrustTone = thrustBank.header.data() + at + 4;
                                if (!readHalf(thrustTone + 14) || !prepareEngineLoop(thrustBank, thrustTone, thrust, false)) return false;
                                alternate = {readHalf(thrustTone + 14), 18, 0, thrust.repeats};
                                thrust.action = PcmLoopVoiceUpdate::Action::Start;
                            }
                        }
                        else thrust.action = PcmLoopVoiceUpdate::Action::Update;
                        if (alternate.pitch)
                        {
                            const auto thrustPitch = (uint64_t(alternate.pitch) * doppler) >> 16;
                            if (!thrustPitch || thrustPitch > 0x3fff) return false;
                            thrust.pitch = uint16_t(thrustPitch);
                            thrust.repeats = alternate.repeats;
                            setGain(thrust, int16_t(status[11] * 128));
                            occupied |= uint64_t(1) << slot;
                            writeWord(state.data() + 0x60, slot + 1);
                            work = true;
                        }
                    }

                    // AEEC owns program 2, tone 0 from this car's engine bank.
                    // Both key-on and updates use its C2C0 pitch variation and
                    // current Doppler. An absent program fails key-on normally.
                    const auto program2Handle = readWord(state.data() + 0x58);
                    const auto program2Offset = bank.header[4] > 2 ? readWord(bank.header.data() + 24) : 0;
                    if (!(readWord(state.data() + 0x90) & 0x20000000) || !program2Offset)
                        stop(0x58);
                    else
                    {
                        const auto *effectTone = bank.header.data() + program2Offset + 4;
                        const auto effectRatio = uint32_t((doppler * readWord(state.data() + 0x88)) >> 16);
                        const auto effectPitch = (uint64_t(readHalf(effectTone + 14)) * effectRatio) >> 16;
                        if (!effectPitch || effectPitch > 0x3fff) return false;
                        const unsigned effectVoice = program2Handle ? program2Handle - 1 : freeVoice(occupied, sharedCores);
                        if (effectVoice == kVoices) return false; // Priority stealing remains unimplemented.
                        auto &effectUpdate = voices[effectVoice];
                        if (!program2Handle)
                        {
                            if (!prepareEngineLoop(bank, effectTone, effectUpdate, false)) return false;
                            effectUpdate.action = PcmLoopVoiceUpdate::Action::Start;
                        }
                        else
                        {
                            const auto start = readWord(effectTone + 16);
                            const auto sample = std::find_if(bank.samples.begin(), bank.samples.end(),
                                [start](const BankSample &s) { return s.offset == start; });
                            if (sample == bank.samples.end()) return false;
                            effectUpdate.repeats = sample->repeats;
                            effectUpdate.action = PcmLoopVoiceUpdate::Action::Update;
                        }
                        effectUpdate.pitch = uint16_t(effectPitch);
                        setGain(effectUpdate, int16_t(status[4] * 128));
                        occupied |= uint64_t(1) << effectVoice;
                        writeWord(state.data() + 0x58, effectVoice + 1);
                        work = true;
                    }

                    // 0xB114 / surface table 0x10260. Preserve the original
                    // signed-short truncation before the 0xBF15 gain factor.
                    const auto surface = engineSurface(state[0x8c]);
                    const bool surfaceChanged = readHalf(state.data() + 0x78) != surface.loop;
                    if (surface.transient && surfaceChanged)
                        writeWord(state.data() + 0x7c, readWord(state.data() + 0x80));
                    if (surfaceChanged) stop(0x44);
                    state[0x78] = uint8_t(surface.loop); state[0x79] = uint8_t(surface.loop >> 8);
                    // Retail B114: surface 8/17 emit a detached sound on entry
                    // and after a speed-dependent travelled-distance interval.
                    // Missing aliases do not consume RNG. All changes remain
                    // staged until the complete control batch/sink commits.
                    const int32_t surfaceSpeed = std::min<int32_t>(int16_t(readHalf(state.data() + 0x34)), 128);
                    const int32_t minimumGap = surface.transient == 161 ? 0xc00 : 0x300;
                    const int32_t maximumGap = surface.transient == 161 ? 0x1400 : 0xa00;
                    const int32_t gap = minimumGap + ((surfaceSpeed * (maximumGap - minimumGap)) >> 7);
                    const int32_t travelled = std::bit_cast<int32_t>(readWord(state.data() + 0x80) - readWord(state.data() + 0x7c));
                    const auto transientDefinition = soundDefinitionForAlias(surface.transient);
                    if (surface.transient && (surfaceChanged || travelled > gap) &&
                        transientDefinition != m_soundDefinitions.size())
                    {
                        const uint32_t jitter = uint32_t((uint64_t(random.next()) * 0x4000) >> 32);
                        const int64_t baseGain = (int64_t((surfaceSpeed * 0x6000) >> 7) + 0x8000 - jitter) * 0xbf15;
                        const auto gain = int16_t((((baseGain >> 16) * status[4]) * 128) >> 16);
                        const unsigned slot = freeVoice(occupied, sharedCores);
                        if (slot == kVoices) return false; // Priority stealing is still guarded.
                        writeWord(state.data() + 0x7c, readWord(state.data() + 0x80));
                        const auto &choices = m_soundDefinitions[transientDefinition].variants;
                        if (choices.empty()) return false;
                        const auto selected = (variants[transientDefinition] + 1) % choices.size();
                        const auto &choice = choices[selected];
                        const auto &effectBank = m_soundBanks[choice.bank];
                        const auto at = readWord(effectBank.header.data() + 16 + choice.program * 4);
                        variants[transientDefinition] = uint8_t(selected);
                        // A018 advances the variant even when its program is
                        // absent; B114 then releases the unused allocation.
                        if (at)
                        {
                            auto &update = voices[slot];
                            const auto *tone = effectBank.header.data() + at + 4;
                            if (!prepareEngineLoop(effectBank, tone, update, false)) return false;
                            const auto pitch = (uint64_t(readHalf(tone + 14)) * (0x10000 - (jitter >> 1))) >> 16;
                            if (pitch > 0x3fff) return false;
                            update.pitch = uint16_t(pitch);
                            setGain(update, gain);
                            update.action = PcmLoopVoiceUpdate::Action::Start;
                            occupied |= uint64_t(1) << slot;
                            work = true;
                        }
                    }
                    const auto roadDefinition = soundDefinitionForAlias(surface.loop);
                    int16_t roadGain = int16_t((int64_t(int16_t(readHalf(state.data() + 0x34))) *
                        64 * status[4] * 0x200) >> 16);
                    roadGain = int16_t((int64_t(roadGain) * 0xbf15) >> 16);
                    if (status[4] && surface.loop != 12) roadGain = int16_t(roadGain + unsigned(state[0x8f]) * 16);
                    const auto roadHandle = readWord(state.data() + 0x44);
                    if (!surface.loop || roadDefinition == m_soundDefinitions.size())
                    {
                        stop(0x44);
                        roadPitches[index] = 0;
                    }
                    else
                    {
                        const unsigned roadVoice = roadHandle ? roadHandle - 1 : freeVoice(occupied, sharedCores);
                        if (roadVoice == kVoices) return false;
                        auto &roadUpdate = voices[roadVoice];
                        if (!roadHandle)
                        {
                            const auto &choices = m_soundDefinitions[roadDefinition].variants;
                            if (choices.empty()) return false;
                            const unsigned selected = (variants[roadDefinition] + 1) % choices.size();
                            const auto &choice = choices[selected];
                            const auto &roadBank = m_soundBanks[choice.bank];
                            const auto at = readWord(roadBank.header.data() + 16 + choice.program * 4);
                            if (!at) return false;
                            const auto *roadTone = roadBank.header.data() + at + 4;
                            if (!prepareEngineLoop(roadBank, roadTone, roadUpdate)) return false;
                            roadPitches[index] = readHalf(roadTone + 14);
                            variants[roadDefinition] = uint8_t(selected);
                            roadUpdate.action = PcmLoopVoiceUpdate::Action::Start;
                        }
                        else roadUpdate.action = PcmLoopVoiceUpdate::Action::Update;
                        const auto roadPitch = (uint64_t(roadPitches[index]) * doppler) >> 16;
                        if (!roadPitch || roadPitch > 0x3fff) return false;
                        roadUpdate.pitch = uint16_t(roadPitch);
                        setGain(roadUpdate, roadGain);
                        occupied |= uint64_t(1) << roadVoice;
                        writeWord(state.data() + 0x44, roadVoice + 1);
                        work = true;
                    }

                    // Retail 0xB54C: surface 0 permits alias-23 tire skid.
                    // Start above 4, retain through 1..4, release at zero or
                    // a disabled surface. No dialogue stream is admitted yet,
                    // so original 0xDB08 dialogue ducking is inactive here.
                    const auto skidHandle = readWord(state.data() + 0x48);
                    const unsigned skid = unsigned(state[0x8d]) + state[0x8e];
                    if (!surface.skid || skid <= (skidHandle ? 0u : 4u))
                    {
                        stop(0x48);
                        skidPitches[index] = 0;
                    }
                    else
                    {
                        const unsigned skidVoice = skidHandle ? skidHandle - 1 : freeVoice(occupied, sharedCores);
                        if (skidVoice == kVoices) return false;
                        auto &skidUpdate = voices[skidVoice];
                        if (!skidHandle)
                        {
                            const auto definition = soundDefinitionForAlias(23);
                            if (definition == m_soundDefinitions.size()) return false;
                            const auto &choices = m_soundDefinitions[definition].variants;
                            if (choices.empty()) return false;
                            const unsigned selected = (variants[definition] + 1) % choices.size();
                            const auto &choice = choices[selected];
                            const auto &skidBank = m_soundBanks[choice.bank];
                            const auto at = readWord(skidBank.header.data() + 16 + choice.program * 4);
                            if (!at) return false;
                            const auto *skidTone = skidBank.header.data() + at + 4;
                            if (!prepareEngineLoop(skidBank, skidTone, skidUpdate)) return false;
                            skidPitches[index] = readHalf(skidTone + 14);
                            variants[definition] = uint8_t(selected);
                            skidUpdate.action = PcmLoopVoiceUpdate::Action::Start;
                        }
                        else skidUpdate.action = PcmLoopVoiceUpdate::Action::Update;
                        const unsigned excess = skid > 4 ? skid - 4 : 0;
                        const auto skidPitch = (uint64_t(skidPitches[index]) * (0x10000 + 0x34 * excess)) >> 16;
                        if (!skidPitch || skidPitch > 0x3fff) return false;
                        skidUpdate.pitch = uint16_t(skidPitch);
                        // First key-on inherits B114's zero road-velocity gain.
                        // Subsequent updates use the original fixed-point order,
                        // signed-short conversion, attenuation and reset-listener pan.
                        const auto strength = (uint64_t(0xe154) * (excess << 8)) >> 16;
                        const auto gain = int16_t((strength * status[4] * 128) >> 16);
                        setGain(skidUpdate, skidHandle ? gain : roadGain);
                        occupied |= uint64_t(1) << skidVoice;
                        writeWord(state.data() + 0x48, skidVoice + 1);
                    }

                    // Retail B730 opponent branch: initial alias19, then alias18
                    // at byte offset3A00 after interruption/completion. Retain the
                    // actual chosen tone while held; activation history describes
                    // the NEXT key-on, not the currently playing variant.
                    const auto effect32Handle = readWord(state.data() + 0x3c);
                    auto &effect32 = effect32Voices[index];
                    if (!(readWord(state.data() + 0x90) & 0x20))
                    {
                        if (effect32Handle || readWord(state.data() + 0x40))
                            writeWord(state.data() + 0x94, readWord(state.data() + 0x94) & ~0x100u);
                        stop(0x3c);
                        stop(0x40);
                        effect32 = {};
                        playerEffect32Voices[index] = {};
                    }
                    else if (static_cast<int8_t>(state[0]) < 0)
                    {
                        const unsigned slot = effect32Handle ? effect32Handle - 1 : freeVoice(occupied, sharedCores);
                        if (slot == kVoices) return false; // Priority stealing remains unimplemented.
                        auto &effectUpdate = voices[slot];
                        bool keyed = true;
                        if (!effect32Handle)
                        {
                            const auto activation = readWord(state.data() + 0x94);
                            const uint16_t alias = (activation & 0x100) ? 18 : 19;
                            const uint32_t startOffset = (activation & 0x100) ? 0x3a00 : 0;
                            writeWord(state.data() + 0x94, activation | 0x100);
                            const auto definition = soundDefinitionForAlias(alias);
                            if (definition == m_soundDefinitions.size()) return false;
                            const auto &choices = m_soundDefinitions[definition].variants;
                            if (choices.empty()) return false;
                            const unsigned selected = (variants[definition] + 1) % choices.size();
                            const auto &choice = choices[selected];
                            const auto &effectBank = m_soundBanks[choice.bank];
                            const auto at = readWord(effectBank.header.data() + 16 + choice.program * 4);
                            variants[definition] = uint8_t(selected);
                            keyed = at != 0;
                            if (keyed)
                            {
                                const auto *effectTone = effectBank.header.data() + at + 4;
                                if (!prepareEngineLoop(effectBank, effectTone, effectUpdate, false, startOffset)) return false;
                                effect32 = {readHalf(effectTone + 14), alias, startOffset, effectUpdate.repeats};
                                effectUpdate.action = PcmLoopVoiceUpdate::Action::Start;
                            }
                            else effect32 = {}; // Failed key-on retains activation history.
                        }
                        else effectUpdate.action = PcmLoopVoiceUpdate::Action::Update;
                        if (keyed)
                        {
                            const auto effectPitch = (uint64_t(effect32.pitch) * doppler) >> 16;
                            if (!effectPitch || effectPitch > 0x3fff) return false;
                            effectUpdate.pitch = uint16_t(effectPitch);
                            effectUpdate.repeats = effect32.repeats;
                            setGain(effectUpdate, int16_t(status[4] * 128));
                            occupied |= uint64_t(1) << slot;
                            writeWord(state.data() + 0x3c, slot + 1);
                            work = true;
                        }
                    }

                    else
                    {
                        // B730 player branch: a trigger retriggers alias19 twice,
                        // with the primary starting one ADPCM block later. The
                        // original countdown/ramp crossfades their stereo gains.
                        const auto trigger = readHalf(state.data() + 0x76);
                        auto &secondary = playerEffect32Voices[index];
                        if (trigger)
                        {
                            stop(0x3c); stop(0x40);
                            effect32 = {}; secondary = {};
                        }
                        const auto maxGain = int16_t(unsigned(status[4]) * 64);
                        const auto setRamp = [&](uint16_t value) {
                            state[0x74] = uint8_t(value);
                            state[0x75] = uint8_t(value >> 8);
                        };
                        const auto playerVoice = [&](unsigned offset, EngineEffectVoice &cache,
                            uint32_t startOffset, int16_t left, int16_t right, uint64_t pitchRatio) {
                            const auto owned = readWord(state.data() + offset);
                            const unsigned slot = owned ? owned - 1 : freeVoice(occupied, sharedCores);
                            if (slot == kVoices) return false; // Priority stealing remains guarded.
                            auto &v = voices[slot];
                            if (!owned)
                            {
                                const auto definition = soundDefinitionForAlias(19);
                                if (definition == m_soundDefinitions.size()) return false;
                                const auto &choices = m_soundDefinitions[definition].variants;
                                if (choices.empty()) return false;
                                const auto selected = (variants[definition] + 1) % choices.size();
                                const auto &choice = choices[selected];
                                const auto &effectBank = m_soundBanks[choice.bank];
                                const auto at = readWord(effectBank.header.data() + 16 + choice.program * 4);
                                variants[definition] = uint8_t(selected);
                                if (!at) { cache = {}; return true; } // Original failed key-on.
                                const auto *tone = effectBank.header.data() + at + 4;
                                if (!prepareEngineLoop(effectBank, tone, v, false, startOffset)) return false;
                                cache = {readHalf(tone + 14), 19, startOffset, v.repeats};
                                v.action = PcmLoopVoiceUpdate::Action::Start;
                            }
                            else v.action = PcmLoopVoiceUpdate::Action::Update;
                            const auto pitch = (uint64_t(cache.pitch) * pitchRatio) >> 16;
                            if (!pitch || pitch > 0x3fff) return false;
                            v.pitch = uint16_t(pitch); v.left = left; v.right = right;
                            v.repeats = cache.repeats;
                            occupied |= uint64_t(1) << slot;
                            writeWord(state.data() + offset, slot + 1);
                            work = true;
                            return true;
                        };
                        PcmLoopVoiceUpdate spatial{};
                        setGain(spatial, int16_t(status[4] * 128));
                        auto left = spatial.left, right = spatial.right;
                        uint64_t pitchRatio = 0xfff9;
                        const bool primaryHeld = readWord(state.data() + 0x3c) != 0;
                        if (!primaryHeld)
                        {
                            if (!trigger) pitchRatio = doppler;
                            else
                            {
                                writeWord(state.data() + 0x70, std::clamp<unsigned>(trigger >> 4, 60, 180));
                                setRamp(0);
                                left = maxGain; right = 0;
                            }
                        }
                        else if (int32_t(readWord(state.data() + 0x70)) > 0)
                        {
                            writeWord(state.data() + 0x70, readWord(state.data() + 0x70) - 1);
                            const auto ramp = uint16_t(int16_t(readHalf(state.data() + 0x74)) + 128);
                            setRamp(int16_t(ramp) > maxGain ? uint16_t(maxGain) : ramp);
                            left = maxGain; right = int16_t(readHalf(state.data() + 0x74));
                        }
                        if (!playerVoice(0x3c, effect32, trigger ? 16 : 0, left, right, pitchRatio)) return false;
                        const bool secondaryHeld = readWord(state.data() + 0x40) != 0;
                        if ((!secondaryHeld && trigger) ||
                            (secondaryHeld && int32_t(readWord(state.data() + 0x70)) > 0))
                        {
                            if (!playerVoice(0x40, secondary, 0,
                                int16_t(readHalf(state.data() + 0x74)), maxGain, 0x10000)) return false;
                        }
                        else if (secondaryHeld) { stop(0x40); secondary = {}; }
                    }

                    // Retail BBFC: flag0x2000 owns alias20 at +0x4C.
                    // Initial pitch is unity; later updates use listener Doppler.
                    // Its gain is 0x10000 * SFX volume * 128 >>16, independent
                    // of road velocity. Keep ownership until flag/enable/range exit.
                    const auto effectHandle = readWord(state.data() + 0x4c);
                    if (!(readWord(state.data() + 0x90) & 0x2000))
                    {
                        stop(0x4c);
                        effect20Pitches[index] = 0;
                    }
                    else
                    {
                        const unsigned effectVoice = effectHandle ? effectHandle - 1 : freeVoice(occupied, sharedCores);
                        if (effectVoice == kVoices) return false;
                        auto &effectUpdate = voices[effectVoice];
                        if (!effectHandle)
                        {
                            const auto definition = soundDefinitionForAlias(20);
                            if (definition == m_soundDefinitions.size()) return false;
                            const auto &choices = m_soundDefinitions[definition].variants;
                            if (choices.empty()) return false;
                            const unsigned selected = (variants[definition] + 1) % choices.size();
                            const auto &choice = choices[selected];
                            const auto &effectBank = m_soundBanks[choice.bank];
                            const auto at = readWord(effectBank.header.data() + 16 + choice.program * 4);
                            if (!at) return false;
                            const auto *effectTone = effectBank.header.data() + at + 4;
                            if (!prepareEngineLoop(effectBank, effectTone, effectUpdate)) return false;
                            effect20Pitches[index] = readHalf(effectTone + 14);
                            variants[definition] = uint8_t(selected);
                            effectUpdate.action = PcmLoopVoiceUpdate::Action::Start;
                        }
                        else effectUpdate.action = PcmLoopVoiceUpdate::Action::Update;
                        const auto effectPitch = (uint64_t(effect20Pitches[index]) * (effectHandle ? doppler : 0x10000)) >> 16;
                        if (!effectPitch || effectPitch > 0x3fff) return false;
                        effectUpdate.pitch = uint16_t(effectPitch);
                        setGain(effectUpdate, int16_t(status[4] * 128));
                        occupied |= uint64_t(1) << effectVoice;
                        writeWord(state.data() + 0x4c, effectVoice + 1);
                        work = true;
                    }
                    // BBFC has two identical activation/owned-voice lifecycles:
                    // flag4 uses aliases25/26 at+50, flag8 uses290/21 at+54.
                    // Their independent history bits400/800 survive completion,
                    // pause, range and bank retirement; audible off with an
                    // existing owner clears only that effect's activation bit.
                    for (unsigned effectIndex = 0; effectIndex < 2; ++effectIndex)
                    {
                        const unsigned handleOffset = 0x50 + effectIndex * 4;
                        const uint32_t effectFlag = 4u << effectIndex;
                        const uint32_t activationFlag = 0x400u << effectIndex;
                        const uint16_t activationAlias = effectIndex ? 290 : 25;
                        const uint16_t ownedAlias = effectIndex ? 21 : 26;
                        const auto ownedHandle = readWord(state.data() + handleOffset);
                        auto &ownedEffect = (effectIndex ? effect8Voices : effect4Voices)[index];
                        if (!(readWord(state.data() + 0x90) & effectFlag))
                        {
                            if (ownedHandle)
                                writeWord(state.data() + 0x94, readWord(state.data() + 0x94) & ~activationFlag);
                            stop(handleOffset);
                            ownedEffect = {};
                        }
                        else
                        {
                            const auto startEffect = [&](uint16_t alias, unsigned slot, auto &selectedTone) {
                                const auto definition = soundDefinitionForAlias(alias);
                                if (definition == m_soundDefinitions.size()) return false;
                                const auto &choices = m_soundDefinitions[definition].variants;
                                if (choices.empty()) return false;
                                const unsigned selected = (variants[definition] + 1) % choices.size();
                                const auto &choice = choices[selected];
                                const auto &effectBank = m_soundBanks[choice.bank];
                                const auto at = readWord(effectBank.header.data() + 16 + choice.program * 4);
                                variants[definition] = uint8_t(selected);
                                selectedTone = {};
                                if (!at) return true; // Failed key-on releases the reservation.
                                const auto *tone = effectBank.header.data() + at + 4;
                                if (!readHalf(tone + 14)) return false;
                                auto &update = voices[slot];
                                if (!prepareEngineLoop(effectBank, tone, update, false)) return false;
                                selectedTone = {readHalf(tone + 14), alias, 0, update.repeats};
                                update.action = PcmLoopVoiceUpdate::Action::Start;
                                return true;
                            };
                            const auto publishEffect = [&](unsigned slot, const auto &selectedTone) {
                                const auto pitch = (uint64_t(selectedTone.pitch) * doppler) >> 16;
                                if (!pitch || pitch > 0x3fff) return false;
                                auto &update = voices[slot];
                                update.pitch = uint16_t(pitch);
                                update.repeats = selectedTone.repeats;
                                setGain(update, int16_t(status[4] * 128));
                                occupied |= uint64_t(1) << slot;
                                work = true;
                                return true;
                            };
                            if (!(readWord(state.data() + 0x94) & activationFlag))
                            {
                                const unsigned slot = freeVoice(occupied, sharedCores);
                                if (slot == kVoices) return false; // Priority stealing remains gated.
                                EngineEffectVoice activation{};
                                if (!startEffect(activationAlias, slot, activation) ||
                                    (activation.pitch && !publishEffect(slot, activation))) return false;
                                writeWord(state.data() + 0x94, readWord(state.data() + 0x94) | activationFlag);
                            }
                            const unsigned slot = ownedHandle ? ownedHandle - 1 : freeVoice(occupied, sharedCores);
                            if (slot == kVoices) return false;
                            if (!ownedHandle)
                            {
                                if (!startEffect(ownedAlias, slot, ownedEffect)) return false;
                            }
                            else voices[slot].action = PcmLoopVoiceUpdate::Action::Update;
                            if (ownedEffect.pitch)
                            {
                                if (!publishEffect(slot, ownedEffect)) return false;
                                writeWord(state.data() + handleOffset, slot + 1);
                            }
                        }
                    }
                    // Retail C07C owns a second effect at +5C. E98C selects
                    // the second halfword of its surface/effect alias table.
                    const auto selectorHandle = readWord(state.data() + 0x5c);
                    if (!(readWord(state.data() + 0x90) & 0x80000))
                    {
                        stop(0x5c);
                        selectorPitches[index] = 0;
                    }
                    else
                    {
                        const int selector = static_cast<int8_t>(state[0x7a]);
                        if (!selectorHandle && selector < 0) continue;
                        constexpr std::array<uint16_t, 19> aliases{
                            145,146,147,148,0,148,148,144,150,150,0,0,0,149,148,150,0,0,148};
                        const auto definition = soundDefinitionForAlias(aliases[selector < 0 || selector > 18 ? 0 : selector]);
                        if (!selectorHandle && definition == m_soundDefinitions.size()) continue;
                        const unsigned voice = selectorHandle ? selectorHandle - 1 : freeVoice(occupied, sharedCores);
                        if (voice == kVoices) return false; // Priority-based stealing remains unimplemented.
                        auto &update = voices[voice];
                        if (!selectorHandle)
                        {
                            const auto &choices = m_soundDefinitions[definition].variants;
                            if (choices.empty()) return false;
                            const unsigned selected = (variants[definition] + 1) % choices.size();
                            const auto &choice = choices[selected];
                            const auto &bank = m_soundBanks[choice.bank];
                            const auto at = readWord(bank.header.data() + 16 + choice.program * 4);
                            variants[definition] = uint8_t(selected);
                            if (!at) continue; // Original failed key-on releases the reservation.
                            const auto *tone = bank.header.data() + at + 4;
                            if (!prepareEngineLoop(bank, tone, update, false)) return false;
                            selectorPitches[index] = readHalf(tone + 14);
                            selectorRepeats[index] = update.repeats;
                            update.action = PcmLoopVoiceUpdate::Action::Start;
                        }
                        else update.action = PcmLoopVoiceUpdate::Action::Update;
                        const auto pitch = (uint64_t(selectorPitches[index]) * (selectorHandle ? doppler : 0x10000)) >> 16;
                        if (!pitch || pitch > 0x3fff) return false;
                        update.pitch = uint16_t(pitch);
                        update.repeats = selectorRepeats[index];
                        // 10128=unity; the two signed-short conversions belong
                        // to the original gain calculation before spatialization.
                        const int16_t baseGain = int16_t(status[4] * 128);
                        const int16_t strength = int16_t(readHalf(state.data() + 0x34));
                        const int16_t gain = int16_t((int64_t(baseGain) * strength * 256) >> 16);
                        setGain(update, gain);
                        occupied |= uint64_t(1) << voice;
                        writeWord(state.data() + 0x5c, voice + 1);
                        work = true;
                    }
                }
                return true;
            }

            size_t soundDefinitionForAlias(uint16_t alias) const
            {
                // Retail 0x9864 accepts only aliases1..383. Zero slots in a
                // descriptor are padding, not a playable alias for that sound.
                if (!alias || alias >= 0x180) return m_soundDefinitions.size();
                // Later definitions overwrite alias collisions (retail 0x9D80).
                for (size_t i = m_soundDefinitions.size(); i-- > 0;)
                    for (unsigned slot = 0; slot < 4; ++slot)
                        if (readHalf(m_soundDefinitions[i].parameters.data() + 8 + slot * 2) == alias)
                        {
                            // local: a bank that never arrived makes its sounds absent, not a bad read.
                            for (const auto &choice : m_soundDefinitions[i].variants)
                                if (m_soundBanks[choice.bank].header.size() < 20u + choice.program * 4u) return m_soundDefinitions.size();
                            return i;
                        }
                return m_soundDefinitions.size();
            }

            struct SoundTable
            {
                std::vector<uint8_t> payload;
                uint32_t descriptors = 0;
            };

            struct SoundVariant { uint8_t bank, program; };
            struct SoundDefinition
            {
                uint8_t identity = 0;
                uint8_t lastVariant = 0;
                std::array<uint8_t, 36> parameters{};
                std::vector<SoundVariant> variants;
            };
            struct BankSample
            {
                uint32_t offset = 0, bytes = 0, loopOffset = 0;
                bool repeats = false;
            };
            struct SoundBank
            {
                uint32_t identity = 0;
                std::vector<uint8_t> header, body;
                std::vector<BankSample> samples;
            };

            bool prepareEngineLoop(const SoundBank &bank, const uint8_t *tone, PcmLoopVoiceUpdate &voice,
                bool requireLoop = true, uint32_t startOffset = 0) const
            {
                const auto start = readWord(tone + 16);
                const auto sample = std::find_if(bank.samples.begin(), bank.samples.end(),
                    [start](const BankSample &s) { return s.offset == start; });
                if (sample == bank.samples.end() || (requireLoop && !sample->repeats)) return false;
                if ((startOffset & 15) || startOffset >= sample->bytes) return false;
                const auto end = start + sample->bytes;
                // 2A98 initializes LSA to the original base even when SSA is
                // offset. A skipped loop marker is not active until traversed.
                uint32_t nextLoop = start;
                const size_t frames = size_t(sample->bytes + (sample->repeats ? end - sample->loopOffset : 0)) / 16 * 28;
                if (!frames || frames > 262144) return false;
                // local: the same sounds start over and over; decode each one once.
                uint64_t key = contentHash(bank.body.data() + start, sample->bytes);
                for (uint64_t part : {uint64_t(start), uint64_t(startOffset), uint64_t(sample->bytes), uint64_t(sample->repeats), uint64_t(sample->loopOffset)})
                    key = (key ^ part) * 0x9E3779B97F4A7C15ull;
                if (const auto known = m_decodedLoops.find(key); known != m_decodedLoops.end())
                {
                    voice.samples = known->second.samples;
                    voice.loopStart = known->second.loopStart;
                    voice.repeats = sample->repeats;
                    voice.adsr1 = readHalf(tone + 10);
                    voice.adsr2 = readHalf(tone + 12);
                    return true;
                }
                voice.samples.clear();
                voice.samples.reserve(frames);
                constexpr int coefficients[5][2] = {{0,0},{60,0},{115,-52},{98,-55},{122,-60}};
                int64_t previous = 0, older = 0;
                const auto decode = [&](uint32_t begin) {
                    for (auto at = begin; at < end; at += 16)
                    {
                        const auto *block = bank.body.data() + at;
                        if (block[1] & 4) nextLoop = at;
                        const auto &c = coefficients[block[0] >> 4];
                        for (unsigned n = 0; n < 28; ++n)
                        {
                            int nibble = (block[2 + n / 2] >> (4 * (n & 1))) & 15;
                            if (nibble & 8) nibble -= 16;
                            const int64_t value = ((nibble * 4096) >> (block[0] & 15)) +
                                (previous * c[0] + older * c[1]) / 64;
                            older = previous; previous = value;
                            voice.samples.push_back(int16_t(std::clamp<int64_t>(value, -32768, 32767)));
                        }
                    }
                };
                decode(start + startOffset);
                voice.repeats = sample->repeats;
                if (sample->repeats)
                {
                    // Predictor history need not repeat after the first pass.
                    // Preserve the transient prefix and find an exact recurring
                    // boundary state; retail engine bank 1 needs one warm-up.
                    // Bounded storage; nonrecurring streams remain unsupported.
                    std::array<std::array<int64_t, 3>, 32> histories{};
                    std::array<uint32_t, 32> starts{};
                    bool found = false;
                    for (unsigned pass = 0; pass <= histories.size(); ++pass)
                    {
                        const std::array<int64_t, 3> history{previous, older, nextLoop};
                        for (unsigned prior = 0; prior < pass; ++prior)
                            if (histories[prior] == history)
                            {
                                voice.loopStart = starts[prior];
                                found = true;
                                break;
                            }
                        if (found) break;
                        if (pass == histories.size() ||
                            voice.samples.size() + size_t(end - nextLoop) / 16 * 28 > 262144)
                            return false;
                        histories[pass] = history;
                        starts[pass] = uint32_t(voice.samples.size());
                        decode(nextLoop);
                    }
                    if (!found) return false;
                }
                voice.adsr1 = readHalf(tone + 10);
                voice.adsr2 = readHalf(tone + 12);
                if (m_decodedLoopSamples + voice.samples.size() > 6000000) { m_decodedLoops.clear(); m_decodedLoopSamples = 0; } // 12 MB
                m_decodedLoopSamples += voice.samples.size();
                m_decodedLoops[key] = {voice.samples, voice.loopStart};
                return true;
            }
            static uint64_t contentHash(const uint8_t *bytes, size_t size)
            {
                uint64_t h = 1469598103934665603ull ^ size;
                for (size_t at = 0; at < size; at += 8)
                {
                    uint64_t v = 0;
                    std::memcpy(&v, bytes + at, std::min<size_t>(8, size - at));
                    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
                    h ^= h >> 29;
                }
                return h;
            }
            struct DecodedLoop { std::vector<int16_t> samples; uint32_t loopStart = 0; };
            mutable std::unordered_map<uint64_t, DecodedLoop> m_decodedLoops;
            mutable size_t m_decodedLoopSamples = 0;

            bool prepareTornado(const uint8_t *record, std::array<Emitter, 4> &layers,
                const std::array<uint8_t, 16> &status, const Listeners &listeners,
                uint64_t &occupied, std::array<PcmLoopVoiceUpdate, kVoices> &voices,
                bool &work, std::vector<uint8_t> &variants, bool sharedCores) const
            {
                // Retail 83DC opcode27 -> D028. D40C starts a dry stereo
                // alias12 pair; D544/5ED4/6050 position an alias10 pair.
                // Constants verified in AUDIO.IRX .data at 10200..10218.
                const auto stop = [&](unsigned layer) {
                    auto &owner = layers[layer];
                    if (!owner.handle) return true;
                    auto &update = voices[owner.handle - 1];
                    if (update.action == PcmLoopVoiceUpdate::Action::Start) return false;
                    update = {};
                    update.action = PcmLoopVoiceUpdate::Action::Stop;
                    occupied &= ~(uint64_t(1) << (owner.handle - 1));
                    owner = {};
                    work = true;
                    return true;
                };
                if (!record[1])
                {
                    for (unsigned layer = 0; layer < layers.size(); ++layer)
                        if (!stop(layer)) return false;
                    return true;
                }
                const auto background = soundDefinitionForAlias(12), spatial = soundDefinitionForAlias(10);
                // D35C does nothing until both aliases have been registered.
                if (background == m_soundDefinitions.size() || spatial == m_soundDefinitions.size()) return true;
                if (status[2] < 1 || status[2] > 2) return false; // Split screen: player 1's listener (see the engine types).
                const auto fixedVolume = [](int64_t value) -> int16_t {
                    const uint32_t bits = uint32_t(value) & 0x7fff;
                    return int16_t(int32_t(bits) - ((bits & 0x4000) ? 0x8000 : 0));
                };
                const auto play = [&](unsigned layer, size_t definition, int64_t left, int64_t right, uint32_t scale) {
                    auto &owner = layers[layer];
                    const unsigned slot = owner.handle ? owner.handle - 1 : freeVoice(occupied, sharedCores);
                    if (slot == kVoices) return false; // General voice stealing remains gated.
                    auto &update = voices[slot];
                    if (!owner.handle)
                    {
                        if (update.action != PcmLoopVoiceUpdate::Action::Keep) return false;
                        const auto &choices = m_soundDefinitions[definition].variants;
                        if (choices.empty()) return false;
                        const unsigned selected = (variants[definition] + 1) % choices.size();
                        const auto &choice = choices[selected];
                        const auto &bank = m_soundBanks[choice.bank];
                        const auto at = readWord(bank.header.data() + 16 + choice.program * 4);
                        variants[definition] = uint8_t(selected);
                        if (!at) return true; // A018/DBF0 failed key-on releases its reservation.
                        const auto *tone = bank.header.data() + at + 4;
                        if (!prepareEngineLoop(bank, tone, update, false)) return false;
                        owner.basePitch = readHalf(tone + 14);
                        owner.repeats = update.repeats;
                        update.action = PcmLoopVoiceUpdate::Action::Start;
                        owner.handle = uint8_t(slot + 1);
                    }
                    else if (update.action != PcmLoopVoiceUpdate::Action::Start)
                        update.action = PcmLoopVoiceUpdate::Action::Update;
                    const auto pitch = (uint64_t(owner.basePitch) * scale) >> 16;
                    if (pitch > 0x3fff) return false;
                    update.pitch = uint16_t(pitch);
                    update.repeats = owner.repeats;
                    update.left = fixedVolume(left); update.right = fixedVolume(right);
                    occupied |= uint64_t(1) << slot;
                    work = true;
                    return true;
                };
                if (!layers[0].handle)
                {
                    // D40C initializes both background channels together; a
                    // half-completed pair requires explicit replacement ordering.
                    if (layers[1].handle) return false;
                    const int gain = status[4] * 64;
                    if (!play(0, background, gain, 0, 0x10000) ||
                        !play(1, background, 0, gain, 0xff00)) return false;
                }
                const auto distance = engineDistance(record + 4, listeners[0].data());
                if (distance < 0) return false;
                int64_t attenuation = 0;
                if (distance <= 0x3c000)
                    attenuation = distance <= 0x8000 ? 0x10000 :
                        0x10000 - (((distance - 0x8000) * 0x4ec4) >> 16);
                if (!attenuation) return stop(2) && stop(3);
                std::array<int64_t, 3> rotated{};
                for (unsigned column = 0; column < 3; ++column)
                    for (unsigned row = 0; row < 3; ++row)
                    {
                        const auto relative = int64_t(int32_t(readWord(record + 4 + row * 4))) -
                            int32_t(readWord(listeners[0].data() + row * 4));
                        const auto coefficient = int32_t(readWord(listeners[0].data() + 12 + row * 12 + column * 4));
                        if (relative < -0x1000000 || relative > 0x1000000 || coefficient < -0x20000 || coefficient > 0x20000) return false;
                        rotated[column] += (relative * coefficient) >> 16;
                    }
                const auto magnitude = rotated[0] < 0 ? -rotated[0] : rotated[0];
                const auto panMagnitude = distance < 2 ? 0 : (magnitude * (0x80000000ull / (distance >> 1))) >> 16;
                const int64_t pan = rotated[0] < 0 ? int64_t(panMagnitude) : -int64_t(panMagnitude);
                const int64_t baseGain = (0xdc18 * uint32_t(status[4]) * 128u) >> 16;
                const auto gain = (baseGain * attenuation) >> 16;
                auto left = (gain * (0x10000 - pan)) >> 16;
                auto right = (gain * (0x10000 + pan)) >> 16;
                if (rotated[2] < -0x1000 && status[1] == 2) { if (left < right) left = -left; else right = -right; }
                if (left < INT32_MIN || left > INT32_MAX || right < INT32_MIN || right > INT32_MAX) return false;
                return play(2, spatial, left / 2, right / 2, 0x10000) &&
                    play(3, spatial, left / 2, right / 2, 0xf558);
            }

            bool prepareEmitterCommand(const uint8_t *record, Emitters &emitters) const
            {
                // Retail 0x6380 -> 0x66C8/0x67EC/0x6878. All state here is
                // speculative until the whole batch and native sink commit.
                auto &emitter = emitters[record[4]];
                if (record[1] == 2) { emitter.active = false; return true; }
                if (record[1] == 0)
                {
                    // Re-registering a linked slot needs the original list's
                    // replacement semantics; do not leak an existing voice.
                    if (emitter.active || emitter.handle) return false;
                    emitter = {};
                    emitter.alias = readHalf(record + 2);
                    if (!emitter.alias || emitter.alias >= 0x180) return false;
                    const auto definition = soundDefinitionForAlias(emitter.alias);
                    if (definition != m_soundDefinitions.size() &&
                        readWord(m_soundDefinitions[definition].parameters.data() + 32)) return false; // Pitch randomization.
                    emitter.active = true;
                }
                std::copy_n(record + 8, 12, emitter.position.begin());
                // 0x67EC changes gain/pitch only while a voice exists.
                if (!record[1] || emitter.handle)
                {
                    emitter.gain = readWord(record + 20);
                    emitter.pitch = readWord(record + 24);
                    if (emitter.gain > 0x10000 || emitter.pitch > 0x40000) return false;
                }
                return true;
            }

            // local: a sound this module cannot play is left out and noted. Refusing the whole
            // batch leaves the game waiting for its acknowledgement for ever.
            mutable uint32_t m_rejectLine = 0, m_skippedSounds = 0;
            void noteSkipped(const char *what, unsigned number) const
            {
                if (m_skippedSounds++ < 24)
                    m_host.log(LogLevel::Warning, std::string("Rumble AUDIO: left out ") + what + " " +
                        std::to_string(number) + " (line " + std::to_string(m_rejectLine) + ")");
            }

            bool prepareEmitterPlayback(std::span<Emitter> emitters, const std::array<uint8_t, 16> &status,
                const Listeners &listeners, bool enabled, bool close, uint64_t &occupied,
                std::array<PcmLoopVoiceUpdate, kVoices> &voices, bool &work, std::vector<uint8_t> &variants,
                bool sharedCores, bool finiteOnly = false) const
            {
                for (auto &emitter : emitters)
                {
                    const unsigned slot = emitter.handle ? emitter.handle - 1u : freeVoice(occupied, sharedCores);
                    const auto before = emitter;
                    const auto occupiedBefore = occupied;
                    const bool workBefore = work;
                    PcmLoopVoiceUpdate voiceBefore{};
                    if (slot < kVoices) voiceBefore = voices[slot];
                    if (tryEmitterPlayback(std::span<Emitter>(&emitter, 1), status, listeners, enabled, close,
                        occupied, voices, work, variants, sharedCores, finiteOnly)) continue;
                    emitter = before;
                    occupied = occupiedBefore;
                    work = workBefore;
                    if (slot < kVoices) voices[slot] = std::move(voiceBefore);
                    if (emitter.handle)
                    {
                        voices[slot] = {};
                        voices[slot].action = PcmLoopVoiceUpdate::Action::Stop;
                        occupied &= ~(uint64_t(1) << slot);
                        emitter.handle = 0;
                        work = true;
                    }
                    if (finiteOnly) emitter.active = false;
                    noteSkipped("sound", emitter.alias);
                }
                return true;
            }

            bool tryEmitterPlayback(std::span<Emitter> emitters, const std::array<uint8_t, 16> &status,
                const Listeners &listeners, bool enabled, bool close, uint64_t &occupied,
                std::array<PcmLoopVoiceUpdate, kVoices> &voices, bool &work, std::vector<uint8_t> &variants,
                bool sharedCores, bool finiteOnly = false) const
            {
                for (auto &emitter : emitters)
                {
                    const auto stop = [&] {
                        if (!emitter.handle) return;
                        const auto voice = emitter.handle - 1;
                        voices[voice] = {};
                        voices[voice].action = PcmLoopVoiceUpdate::Action::Stop;
                        occupied &= ~(uint64_t(1) << voice);
                        emitter.handle = 0;
                        work = true;
                    };
                    if (close) emitter.active = false;
                    if (!emitter.active || !enabled) { stop(); continue; }
                    if (status[2] < 1 || status[2] > 2) return (m_rejectLine = __LINE__, false); // Split screen: player 1's listener.
                    const auto definition = soundDefinitionForAlias(emitter.alias);
                    if (definition == m_soundDefinitions.size()) { stop(); continue; } // Original alias lookup = 0xFF.
                    const auto &sound = m_soundDefinitions[definition];
                    const auto &parameters = sound.parameters;
                    // Doppler/random pitch require their own retained state.
                    if ((readWord(parameters.data() + 28) & 1) || readWord(parameters.data() + 32)) return (m_rejectLine = __LINE__, false);
                    const auto distance = engineDistance(emitter.position.data(), listeners[0].data());
                    if (distance < 0) return (m_rejectLine = __LINE__, false);
                    const auto near = readWord(parameters.data() + 16), far = readWord(parameters.data() + 20);
                    if (near > far) return (m_rejectLine = __LINE__, false);
                    int64_t attenuation = 0;
                    if (distance <= far)
                    {
                        attenuation = 0x10000;
                        if (distance > near)
                        {
                            attenuation -= ((distance - near) * int32_t(readWord(parameters.data() + 24))) >> 16;
                            // 5D14 multiplies by the caller's Q16 gain without
                            // clamping to unity. 9CB0 collision requests can be
                            // louder than unity (captured opcode26 gain76/64).
                            // Original 5E64 uses signed MULT. Opcode26's raw
                            // parameter<<10 can be negative (live -75/-76);
                            // that reverses sample phase, not a rejected sound.
                            if (attenuation < 0 || attenuation > 0x10000) return (m_rejectLine = __LINE__, false);
                            attenuation = (attenuation * std::bit_cast<int32_t>(emitter.gain)) >> 16;
                        }
                    }
                    if (attenuation < INT32_MIN || attenuation > INT32_MAX) return (m_rejectLine = __LINE__, false);
                    if (!attenuation) { stop(); continue; } // Retain the emitter for later audibility.
                    // 9ACC overrides alias43 one-shot pitch after audibility:
                    // max(listener attenuation[0], attenuation[1]) * 3/4,
                    // floored at1/4. With the supported single listener, the
                    // second attenuation is zero. Persistent emitters use the
                    // normal explicit pitch; missing/inaudible shots skip this.
                    if (finiteOnly && emitter.alias == 43)
                        emitter.pitch = uint32_t(std::max<int64_t>(0x4000,
                            (std::max<int64_t>(attenuation, 0) * 0xc000) >> 16));
                    std::array<int64_t, 3> rotated{};
                    for (unsigned column = 0; column < 3; ++column)
                        for (unsigned row = 0; row < 3; ++row)
                        {
                            const auto relative = int64_t(int32_t(readWord(emitter.position.data() + row * 4))) -
                                int32_t(readWord(listeners[0].data() + row * 4));
                            const auto coefficient = int32_t(readWord(listeners[0].data() + 12 + row * 12 + column * 4));
                            if (relative < -0x1000000 || relative > 0x1000000 || coefficient < -0x20000 || coefficient > 0x20000) return (m_rejectLine = __LINE__, false);
                            rotated[column] += (relative * coefficient) >> 16;
                        }
                    const auto magnitude = rotated[0] < 0 ? -rotated[0] : rotated[0];
                    const auto panMagnitude = distance < 2 ? 0 : (magnitude * (0x80000000ull / (distance >> 1))) >> 16;
                    const int64_t pan = rotated[0] < 0 ? int64_t(panMagnitude) : -int64_t(panMagnitude);
                    const auto gain = (int64_t(status[4] * 128) * attenuation) >> 16;
                    auto left = (gain * (0x10000 - pan)) >> 16;
                    auto right = (gain * (0x10000 + pan)) >> 16;
                    if (rotated[2] < -0x1000 && status[1] == 2) { if (left < right) left = -left; else right = -right; }
                    // local: like retail's priorities, incidental sounds may not use up the last voices.
                    const auto inUse = unsigned(std::popcount(sharedCores ? occupied : occupied >> 24));
                    const bool crowded = inUse + (finiteOnly ? 6u : 3u) > (sharedCores ? kVoices : kVoices - 24u);
                    const unsigned voice = emitter.handle ? emitter.handle - 1 : crowded ? kVoices : freeVoice(occupied, sharedCores);
                    if (voice == kVoices) return (m_rejectLine = __LINE__, false);
                    auto &update = voices[voice];
                    if (!emitter.handle)
                    {
                        if (sound.variants.empty()) return (m_rejectLine = __LINE__, false);
                        const unsigned selected = (variants[definition] + 1) % sound.variants.size();
                        const auto &choice = sound.variants[selected];
                        const auto &bank = m_soundBanks[choice.bank];
                        const auto offset = readWord(bank.header.data() + 16 + choice.program * 4);
                        if (!offset && finiteOnly)
                        {
                            // Retail A018 advances the variant before DBF0/3198
                            // discovers a null program via 2688. 9ACC releases
                            // the unused voice and returns normally. No sink work
                            // or ownership was committed here, so leave the slot
                            // free and retain only the staged variant advance.
                            variants[definition] = uint8_t(selected);
                            emitter.active = false;
                            continue;
                        }
                        if (!offset || !prepareEngineLoop(bank, bank.header.data() + offset + 4, update, false)) return (m_rejectLine = __LINE__, false);
                        emitter.basePitch = readHalf(bank.header.data() + offset + 18);
                        emitter.repeats = update.repeats;
                        if (finiteOnly && update.repeats) return (m_rejectLine = __LINE__, false);
                        update.action = PcmLoopVoiceUpdate::Action::Start;
                        variants[definition] = uint8_t(selected);
                    }
                    else update.action = PcmLoopVoiceUpdate::Action::Update;
                    const auto pitch = (uint64_t(emitter.basePitch) * emitter.pitch) >> 16;
                    if (pitch > 0x3fff || left < INT32_MIN || left > INT32_MAX ||
                        right < INT32_MIN || right > INT32_MAX) return (m_rejectLine = __LINE__, false);
                    // 6050 truncates /2 into a short; 2A98 masks that short
                    // with 7FFF before writing fixed SPU volume. Bit14 is the
                    // sign bit, not extra positive gain. Loud collisions can
                    // cross it (observed alias15 gain198); preserve the actual
                    // register interpretation rather than clamp or reject.
                    const auto fixedVolume = [](int64_t value) -> int16_t {
                        const uint32_t bits = uint32_t(value / 2) & 0x7fff;
                        return int16_t(int32_t(bits) - ((bits & 0x4000) ? 0x8000 : 0));
                    };
                    update.repeats = emitter.repeats;
                    update.pitch = uint16_t(pitch);
                    update.left = fixedVolume(left); update.right = fixedVolume(right);
                    emitter.handle = uint8_t(voice + 1);
                    occupied |= uint64_t(1) << voice;
                    work = true;
                }
                return true;
            }

            bool prepareBankOneShot(uint16_t alias, std::vector<uint8_t> &variants, std::vector<int16_t> &pcm)
            {
                if (!alias || alias >= 0x180) return false;
                size_t definition = m_soundDefinitions.size();
                // 0x9D80 writes aliases only on a definition's first registration;
                // later definitions overwrite collisions in the 0x180-byte map.
                for (size_t i = m_soundDefinitions.size(); i-- > 0;)
                {
                    const auto &parameters = m_soundDefinitions[i].parameters;
                    for (unsigned slot = 0; slot < 4; ++slot)
                        if (readHalf(parameters.data() + 8 + slot * 2) == alias) definition = i;
                    if (definition != m_soundDefinitions.size()) break;
                }
                if (definition == m_soundDefinitions.size()) return false;
                const auto &choices = m_soundDefinitions[definition].variants;
                if (choices.empty()) return false;
                for (const auto &choice : choices)
                    if (m_soundBanks[choice.bank].header.size() < 20u + choice.program * 4u) return false;
                // 0xA018 increments before selection; a single variant uses zero.
                const unsigned selected = (variants[definition] + 1) % choices.size();
                const auto &choice = choices[selected];
                const auto &bank = m_soundBanks[choice.bank];
                const auto program = readWord(bank.header.data() + 16 + choice.program * 4);
                // Registration can retain empty program slots. Until the
                // failed-key-on lifecycle is modeled, refuse their playback.
                if (!program) return false;
                const auto *tone = bank.header.data() + program + 4; // 0xDBF0 always tone zero.
                const auto start = readWord(tone + 16);
                const auto sample = std::find_if(bank.samples.begin(), bank.samples.end(),
                    [start](const BankSample &s) { return s.offset == start; });
                if (sample == bank.samples.end() || sample->repeats) return false;
                const unsigned pitch = readHalf(tone + 14);
                const unsigned adsr1 = readHalf(tone + 10), adsr2 = readHalf(tone + 12);
                if (!pitch || pitch > 0x3fff) return false;
                const size_t sourceFrames = size_t(sample->bytes / 16) * 28;
                const uint64_t frames = (uint64_t(sourceFrames) * 4096 + pitch - 1) / pitch;
                if (!frames || frames > 262144) return false;
                constexpr int coefficients[5][2] = {{0,0},{60,0},{115,-52},{98,-55},{122,-60}};
                std::vector<int16_t> source;
                source.reserve(sourceFrames);
                int64_t previous = 0, older = 0;
                for (unsigned offset = start; offset < start + sample->bytes; offset += 16)
                {
                    const auto *block = bank.body.data() + offset;
                    const auto &coefficient = coefficients[block[0] >> 4];
                    for (unsigned n = 0; n < 28; ++n)
                    {
                        int nibble = (block[2 + n / 2] >> (4 * (n & 1))) & 15;
                        if (nibble & 8) nibble -= 16;
                        const int64_t value = ((nibble * 4096) >> (block[0] & 15)) +
                            (previous * coefficient[0] + older * coefficient[1]) / 64;
                        older = previous; previous = value;
                        source.push_back(int16_t(std::clamp<int64_t>(value, -32768, 32767)));
                    }
                }
                // Python checked the decoder independently against FFmpeg.
                // Pitch/envelope rendering uses the original tone registers at
                // the 48-kHz SPU2 clock. Linear interpolation is provisional;
                // Gaussian interpolation, reverb and hardware timing are unverified.
                pcm.resize(size_t(frames) * 2);
                int level = 0, phase = 0, counter = 0;
                for (size_t frame = 0; frame < frames; ++frame)
                {
                    const int shift = phase == 0 ? (adsr1 >> 10) & 31 :
                        phase == 1 ? (adsr1 >> 4) & 15 : (adsr2 >> 8) & 31;
                    const int step = phase == 0 ? (adsr1 >> 8) & 3 : phase == 1 ? 0 : (adsr2 >> 6) & 3;
                    const bool decreasing = phase == 1 || (phase == 2 && (adsr2 & 0x4000));
                    const bool exponential = phase == 1 || ((phase == 0 ? adsr1 : adsr2) & 0x8000);
                    int delta = (decreasing ? -8 + step : 7 - step) * (1 << std::max(0, 11 - shift));
                    int increment = 0x8000 >> std::max(0, shift - 11);
                    if (exponential && !decreasing && level > 0x6000)
                    {
                        delta /= shift < 10 ? 4 : shift == 10 ? 2 : 1;
                        increment /= shift >= 11 ? 4 : shift == 10 ? 2 : 1;
                    }
                    else if (exponential && decreasing) delta = (delta * level) >> 15;
                    if (phase == 1 || shift * 4 + step != 127) increment = std::max(increment, 1);
                    counter += increment;
                    if (counter >= 0x8000)
                    {
                        counter -= 0x8000;
                        level = std::clamp(level + delta, 0, 32767);
                    }
                    if ((phase == 0 && level == 32767) ||
                        (phase == 1 && level <= int(((adsr1 & 15) + 1) * 0x800)))
                    { ++phase; counter = 0; }
                    const size_t index = frame * pitch / 4096;
                    const int fraction = int(frame * pitch % 4096);
                    const int a = source[index], b = index + 1 < source.size() ? source[index + 1] : 0;
                    const int value = (a * (4096 - fraction) + b * fraction) / 4096;
                    const int16_t scaled = int16_t((((int64_t(value) * level) >> 15) * 0x3ffe) >> 15);
                    pcm[frame * 2] = pcm[frame * 2 + 1] = scaled;
                }
                variants[definition] = uint8_t(selected);
                return true;
            }

            bool readSoundResource(const SifCommand &command, const std::array<uint8_t, 64> &packet,
                                   uint32_t tag, uint32_t &identity, std::vector<uint8_t> &payload)
            {
                const uint32_t size = readWord(packet.data() + 0x14);
                const uint32_t address = command.extraDestination;
                const uint32_t begin = (m_iopBuffer + 63u) & ~63u;
                if (size < 40 || size > kBufferSize || command.extra.size != ((size + 15u) & ~15u) ||
                    address != readWord(packet.data() + 0x20) || (address & 63u) != 0 ||
                    // Retail's large Cvkb transfer reuses the allocation base,
                    // also used by copied control batches. Pending replies and
                    // retained resources already own their data separately.
                    uint64_t(address) < uint64_t(begin) ||
                    uint64_t(address) + command.extra.size > uint64_t(m_iopBuffer) + kBufferSize)
                    return false;
                std::array<uint8_t, 40> header{};
                if (!m_host.readGuest(address, header.data(), header.size()) ||
                    readWord(header.data() + 0x1c) != tag) return false;
                const uint32_t source = readWord(packet.data() + 0x10);
                const uint32_t pointer = readWord(header.data());
                const uint32_t bytes = readWord(header.data() + 0x24);
                if (pointer < source) return false;
                const uint32_t offset = pointer - source;
                if (offset < header.size() || bytes == 0 || uint64_t(offset) + bytes > size) return false;
                payload.resize(bytes);
                identity = readWord(header.data() + 0x20);
                return m_host.readGuest(address + offset, payload.data(), bytes);
            }

            static bool validBankHeader(const std::vector<uint8_t> &header)
            {
                if (header.size() < 16 || readWord(header.data()) != 2) return false;
                const unsigned directoryEnd = 16 + unsigned(header[4]) * 4;
                if (directoryEnd > header.size()) return false;
                const uint32_t bytes = readWord(header.data() + 12);
                if (!bytes || bytes > kBufferSize || bytes % 16) return false;
                unsigned tones = 0;
                for (unsigned i = 0; i < header[4]; ++i)
                {
                    const auto offset = readWord(header.data() + 16 + i * 4);
                    if (!offset) continue;
                    if (offset < directoryEnd || uint64_t(offset) + 4 > header.size()) return false;
                    const unsigned count = header[offset];
                    tones += count;
                    if (!count || tones > 255 || uint64_t(offset) + 4 + count * 20 > header.size()) return false;
                    for (unsigned tone = 0; tone < count; ++tone)
                    {
                        const auto start = readWord(header.data() + offset + 20 + tone * 20);
                        if (start >= bytes || start % 16) return false;
                    }
                }
                return tones != 0;
            }

            bool retainSoundBank(const SifCommand &command, const std::array<uint8_t, 64> &packet)
            {
                // Retail 0x6E7C retains Cvkh, then pairs Cvkb by resource ID.
                // 0x6CFC/0x2DC8 copy the sample body to owned sound RAM before
                // the incoming slot is ACKed; the transfer callback is IOP-only.
                // Native storage keeps offsets relative instead of embedding
                // guest/host pointers. Verified independent one-shots consume
                // this storage, as do supported engine and skid loops.
                SoundBank bank;
                if (packet[0x1d] == 0)
                {
                    if (!m_pendingBank.header.empty() ||
                        !readSoundResource(command, packet, 0x43766b68, bank.identity, bank.header) ||
                        !validBankHeader(bank.header) || bank.identity > 127) return false;
                    for (const auto &loaded : m_soundBanks)
                        if (!loaded.header.empty() && loaded.identity == bank.identity) return false;
                    m_pendingBank = std::move(bank);
                    return true;
                }
                if (m_pendingBank.header.empty() ||
                    !readSoundResource(command, packet, 0x43766b62, bank.identity, bank.body) ||
                    bank.identity != m_pendingBank.identity ||
                    bank.body.size() != readWord(m_pendingBank.header.data() + 12)) return false;
                auto slot = std::find_if(m_soundBanks.begin(), m_soundBanks.end(),
                    [](const SoundBank &b) { return b.header.empty(); });
                if (slot == m_soundBanks.end()) return false;
                // 0x6900 reserves sound memory from 0x1C4080 upward; allocator
                // 0xC40 starts banks at 0x5500. Only full level release is
                // admitted, so aligned aggregate usage equals contiguous usage.
                const uint32_t allocation = (uint32_t(bank.body.size()) + 63u) & ~63u;
                if (allocation > 0x1c4080u - 0x5500u - m_bankAllocatedBytes) return false;
                bank.header = m_pendingBank.header;
                for (unsigned program = 0; program < bank.header[4]; ++program)
                {
                    const auto offset = readWord(bank.header.data() + 16 + program * 4);
                    if (!offset) continue;
                    for (unsigned tone = 0; tone < bank.header[offset]; ++tone)
                    {
                        const auto start = readWord(bank.header.data() + offset + 20 + tone * 20);
                        if (std::any_of(bank.samples.begin(), bank.samples.end(),
                            [start](const BankSample &sample) { return sample.offset == start; })) continue;
                        BankSample sample;
                        sample.offset = start;
                        bool ended = false, hasLoop = false;
                        for (uint32_t at = start; at < bank.body.size(); at += 16)
                        {
                            const uint8_t control = bank.body[at], flags = bank.body[at + 1];
                            if ((control >> 4) > 4 || (control & 15) > 12 || flags > 6 || flags == 5) return false;
                            if (flags & 4) { hasLoop = true; sample.loopOffset = at; }
                            if (flags & 1)
                            {
                                ended = true;
                                sample.bytes = at + 16 - start;
                                sample.repeats = (flags & 2) != 0;
                                break;
                            }
                        }
                        if (!ended || (sample.repeats && !hasLoop)) return false;
                        bank.samples.push_back(sample);
                    }
                }
                // 0x6B2C selects the first retained table containing the bank.
                const uint8_t *descriptors = nullptr;
                unsigned descriptorCount = 0;
                for (const auto &table : m_soundTables)
                {
                    if (table.payload.empty()) continue;
                    for (unsigned i = 0; i < readHalf(table.payload.data() + 2); ++i)
                    {
                        const auto *entry = table.payload.data() + 4 + i * 8;
                        if (readHalf(entry) != bank.identity) continue;
                        descriptorCount = readHalf(entry + 2);
                        descriptors = table.payload.data() + readWord(entry + 4);
                        break;
                    }
                    if (descriptors) break;
                }
                if (!descriptors) return false;
                auto definitions = m_soundDefinitions;
                unsigned variantCount = 0;
                for (const auto &definition : definitions) variantCount += unsigned(definition.variants.size());
                const uint8_t bankSlot = uint8_t(slot - m_soundBanks.begin());
                for (unsigned i = 0; i < descriptorCount; ++i)
                {
                    const auto *descriptor = descriptors + i * 36;
                    const uint8_t program = descriptor[2], identity = descriptor[0];
                    // 0x6BDC/0x7B8C register descriptors without looking up
                    // program data. Retail SE1.TRK bank 51 references empty
                    // slots 50/56/57; those variants must retain their order.
                    // Lookup 0x2688 handles absence later at playback time.
                    if (program >= bank.header[4] || !descriptor[5]) return false;
                    auto definition = std::find_if(definitions.begin(), definitions.end(),
                        [identity](const SoundDefinition &d) { return d.identity == identity; });
                    if (definition == definitions.end())
                    {
                        if (definitions.size() == 130) return false;
                        SoundDefinition fresh;
                        fresh.identity = identity;
                        std::copy_n(descriptor, 36, fresh.parameters.begin());
                        fresh.parameters[0] = uint8_t(definitions.size());
                        fresh.parameters[1] = 0;
                        fresh.parameters[4] = std::clamp<uint8_t>(descriptor[4], 1, 10);
                        fresh.parameters[5] = std::min<uint8_t>(descriptor[5], 8);
                        definitions.push_back(std::move(fresh));
                        definition = definitions.end() - 1;
                    }
                    // 0x9D80 retains the first definition for a sound ID;
                    // 0x7B8C adds up to eight variants from a 150-entry pool.
                    if (definition->variants.size() == 8 || variantCount == 150) return false;
                    definition->variants.push_back({bankSlot, program});
                    ++variantCount;
                }
                // Commit all ownership and registration before releasing the
                // sender. Invalid pairs preserve pending header and old banks.
                *slot = std::move(bank);
                m_soundDefinitions = std::move(definitions);
                m_bankAllocatedBytes += allocation;
                m_pendingBank = {};
                return true;
            }

            bool decodeVoiceover(PcmLoopVoiceUpdate &voice) const
            {
                // Python matched all 20,608 samples of the captured retail
                // VAGB against FFmpeg. Retain predictor history until END.
                constexpr int coefficients[5][2] = {{0,0},{60,0},{115,-52},{98,-55},{122,-60}};
                int64_t previous = 0, older = 0;
                for (size_t at = 0; at + 16 <= m_voiceover.size(); at += 16)
                {
                    const auto *block = m_voiceover.data() + at;
                    if ((block[0] >> 4) > 4 || (block[1] != 0 && block[1] != 1 && block[1] != 4)) return false;
                    const auto &coefficient = coefficients[block[0] >> 4];
                    for (unsigned n = 0; n < 28; ++n)
                    {
                        int nibble = (block[2 + n / 2] >> (4 * (n & 1))) & 15;
                        if (nibble & 8) nibble -= 16;
                        const int64_t value = ((nibble * 4096) >> (block[0] & 15)) +
                            (previous * coefficient[0] + older * coefficient[1]) / 64;
                        older = previous; previous = value;
                        voice.samples.push_back(int16_t(std::clamp<int64_t>(value, -32768, 32767)));
                    }
                    if (block[1] == 1)
                    {
                        // 0x77AC / 0x32E8: pitch and voice envelope.
                        voice.action = PcmLoopVoiceUpdate::Action::Start;
                        voice.repeats = false;
                        voice.pitch = 0x759;
                        voice.adsr1 = 0x80ff; voice.adsr2 = 0x5fce;
                        return true;
                    }
                }
                return false;
            }

            bool retainVoiceover(const SifCommand &command, const std::array<uint8_t, 64> &packet)
            {
                // Retail 0x6E7C kind4 -> 0x73AC copies payload to SPU storage,
                // resetting the destination on chunk1, then queues event8 to
                // release the transfer buffer. Playback is a separate command.
                // 0x6900 reserves [0x1C4080,0x1DC080) before the music buffers.
                constexpr uint32_t capacity = 0x18000;
                const uint32_t size = readWord(packet.data() + 0x14);
                const uint32_t address = command.extraDestination;
                const uint32_t begin = (m_iopBuffer + 63u) & ~63u;
                if (size <= 0x40 || size > capacity + 0x40 || m_voiceoverReleases >= 10 ||
                    command.extra.size != ((size + 15u) & ~15u) ||
                    address != readWord(packet.data() + 0x20) || (address & 63u) != 0 ||
                    uint64_t(address) < uint64_t(begin) + 0xcc0 ||
                    uint64_t(address) + command.extra.size > uint64_t(m_iopBuffer) + kBufferSize)
                    return false;
                std::array<uint8_t, 64> header{};
                if (!m_host.readGuest(address, header.data(), header.size()) || readWord(header.data() + 4) != size)
                    return false;
                const uint32_t bytes = (size - 0x40u + 63u) & ~63u;
                const bool first = readHalf(header.data() + 0x16) == 1;
                const size_t offset = first ? 0 : m_voiceover.size();
                if ((!first && offset == 0) || offset + bytes > capacity || bytes + 0x40 > command.extra.size)
                    return false;
                auto retained = first ? std::vector<uint8_t>{} : m_voiceover;
                retained.resize(offset + bytes);
                if (!m_host.readGuest(address + 0x40, retained.data() + offset, bytes)) return false;
                uint64_t hash = 14695981039346656037ull;
                for (uint8_t value : retained) hash = (hash ^ value) * 1099511628211ull;
                m_voiceover = std::move(retained);
                m_voiceoverHash = hash;
                ++m_voiceoverUploads;
                ++m_voiceoverReleases;
                return true;
            }

            bool retainSoundTable(const SifCommand &command, const std::array<uint8_t, 64> &packet)
            {
                // Retail 0x6E7C relocates Cshd's pointer by subtracting the EE
                // source, retains version 7 in two slots at 0x12110, then ACKs.
                // 0x6B2C searches those tables; 0x6BDC uses payload-relative
                // bank offsets and 36-byte descriptors after sample-bank load.
                // Own the payload before releasing the EE source. Opcode 17
                // releases the retained tables with the rest of the level.
                auto slot = std::find_if(m_soundTables.begin(), m_soundTables.end(),
                    [](const SoundTable &table) { return table.payload.empty(); });
                if (slot == m_soundTables.end()) return false;
                const uint32_t size = readWord(packet.data() + 0x14);
                const uint32_t address = command.extraDestination;
                const uint32_t begin = (m_iopBuffer + 63u) & ~63u;
                if (size < 40 || size > kBufferSize || command.extra.size != ((size + 15u) & ~15u) ||
                    address != readWord(packet.data() + 0x20) || (address & 63u) != 0 ||
                    uint64_t(address) < uint64_t(begin) + 0xcc0 ||
                    uint64_t(address) + command.extra.size > uint64_t(m_iopBuffer) + kBufferSize)
                    return false;
                std::array<uint8_t, 40> header{};
                if (!m_host.readGuest(address, header.data(), header.size()) ||
                    readWord(header.data() + 0x1c) != 0x43736864) return false;
                const uint32_t source = readWord(packet.data() + 0x10);
                const uint32_t pointer = readWord(header.data());
                const uint32_t bytes = readWord(header.data() + 0x24);
                if (pointer < source) return false;
                const uint32_t offset = pointer - source;
                if (offset < header.size() || bytes < 4 || uint64_t(offset) + bytes > size) return false;
                SoundTable table;
                table.payload.resize(bytes);
                if (!m_host.readGuest(address + offset, table.payload.data(), bytes)) return false;
                const auto *data = table.payload.data();
                const uint32_t count = readHalf(data + 2);
                const uint32_t directoryEnd = 4 + 8 * count;
                if (readHalf(data) != 7 || directoryEnd > bytes) return false;
                for (uint32_t i = 0; i < count; ++i)
                {
                    const auto *bank = data + 4 + 8 * i;
                    const uint32_t entries = readHalf(bank + 2);
                    const uint32_t start = readWord(bank + 4);
                    if (start < directoryEnd || uint64_t(start) + uint64_t(entries) * 36 > bytes) return false;
                    table.descriptors += entries;
                }
                *slot = std::move(table);
                return true;
            }

            bool loadRetailReverbTables()
            {
                if (m_reverbTablesReady) return true;
                const auto readModule = [&](const char *path, size_t expectedSize, uint32_t expectedCrc,
                                            std::vector<uint8_t> &bytes) {
                    const auto file = m_host.openHostFile(m_host.translateGuestPath(path));
                    if (!file) return false;
                    uint64_t size = 0; size_t got = 0;
                    bytes.resize(expectedSize);
                    const bool ok = m_host.hostFileSize(file, size) && size == expectedSize &&
                        m_host.readHostFile(file, 0, bytes.data(), bytes.size(), got) && got == bytes.size();
                    m_host.closeHostFile(file);
                    if (!ok) return false;
                    uint32_t crc = 0xffffffffu;
                    for (uint8_t byte : bytes)
                    {
                        crc ^= byte;
                        for (unsigned i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
                    }
                    return (crc ^ 0xffffffffu) == expectedCrc;
                };
                std::vector<uint8_t> audio, libsd;
                if (!readModule("cdrom0:\\MODULES\\AUDIO.IRX;1", 91704, 0x6eaeed1f, audio) ||
                    !readModule("cdrom0:\\MODULES\\LIBSD.IRX;1", 25317, 0xcb27b3ce, libsd)) return false;
                RumbleReverbTables tables;
                for (unsigned i = 0; i < tables.environments.size(); ++i)
                {
                    const auto *record = audio.data() + 0xf4a0 + i * 16;
                    tables.environments[i] = {int32_t(readWord(record)), int32_t(readWord(record + 4)),
                        int32_t(readWord(record + 8)), int32_t(readWord(record + 12))};
                }
                for (unsigned mode = 0; mode < tables.registers.size(); ++mode)
                {
                    // Verified LIBSD size table uses eight-byte units. Work
                    // RAM is addressed in 16-bit words; preset stride is68.
                    tables.workWords[mode] = readWord(libsd.data() + 0x3fb8 + mode * 4) * 4;
                    for (unsigned field = 0; field < 32; ++field)
                        tables.registers[mode][field] = readHalf(libsd.data() + 0x3fe4 + mode * 68 + field * 2);
                }
                if (!tables.valid()) return false;
                m_reverbTables = tables;
                m_reverbTablesReady = true;
                return true;
            }

            bool loadRetailCue()
            {
                if (m_cueAttempted) return !m_cuePcm.empty();
                m_cueAttempted = true;
                // Retail/March module identity guards these file offsets and
                // the original voice setup at 0x1A0. Never embed game audio.
                const auto path = m_host.translateGuestPath("cdrom0:\\MODULES\\AUDIO.IRX;1");
                const auto file = m_host.openHostFile(path);
                if (!file) return false;
                uint64_t size = 0;
                size_t got = 0;
                std::vector<uint8_t> module(91704);
                const bool read = m_host.hostFileSize(file, size) && size == module.size() &&
                    m_host.readHostFile(file, 0, module.data(), module.size(), got) && got == module.size();
                m_host.closeHostFile(file);
                if (!read) return false;
                uint32_t crc = 0xffffffffu;
                for (const auto byte : module)
                {
                    crc ^= byte;
                    for (unsigned bit = 0; bit < 8; ++bit)
                        crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
                }
                if ((crc ^ 0xffffffffu) != 0x6eaeed1fu)
                {
                    m_host.log(LogLevel::Warning, "Rumble retail cue: AUDIO.IRX identity mismatch");
                    return false;
                }
                // One-shot at module 0xF0D0, file 0xF160. Decode through the
                // end flag, excluding the non-audio marker that follows it.
                constexpr int coefficients[5][2] = {{0,0},{60,0},{115,-52},{98,-55},{122,-60}};
                std::vector<int16_t> source;
                int64_t previous = 0, older = 0;
                for (unsigned offset = 0; offset < 0x2c0; offset += 16)
                {
                    const auto *block = module.data() + 0xf160 + offset;
                    if ((block[0] >> 4) > 4 || (block[0] & 15) > 12) return false;
                    const auto &coefficient = coefficients[block[0] >> 4];
                    for (unsigned sample = 0; sample < 28; ++sample)
                    {
                        int nibble = (block[2 + sample / 2] >> (4 * (sample & 1))) & 15;
                        if (nibble & 8) nibble -= 16;
                        const int64_t value = ((nibble * 4096) >> (block[0] & 15)) +
                            (previous * coefficient[0] + older * coefficient[1]) / 64;
                        older = previous; previous = value;
                        source.push_back(int16_t(std::clamp<int64_t>(value, -32768, 32767)));
                    }
                    if (block[1] & 1) break;
                }
                if (source.size() != 1204) return false;
                // Original pitch 0x400 = 1/4 of the 48-kHz SPU2 clock.
                // ADSR1 0x9EEE: exponential attack shift 7/step 2, decay
                // shift 14, sustain level 0x7800. ADSR2 0xCD21: exponential
                // decreasing sustain shift 13/step 0. End flag stops the cue.
                // Linear interpolation is provisional, not Gaussian SPU2 fidelity.
                int level = 0, phase = 0, counter = 0;
                m_cuePcm.reserve(source.size() * 8);
                for (size_t frame = 0; frame < source.size() * 4; ++frame)
                {
                    int step = phase == 0 ? 80 : ((-8 * level) >> 15);
                    int increment = phase == 0 ? 0x8000 : (phase == 1 ? 0x1000 : 0x2000);
                    if (phase == 0 && level > 0x6000) step /= 4;
                    counter += increment;
                    if (counter >= 0x8000)
                    {
                        counter -= 0x8000;
                        level = std::clamp(level + step, 0, 32767);
                        if ((phase == 0 && level == 32767) || (phase == 1 && level <= 0x7800))
                        { ++phase; counter = 0; }
                    }
                    const size_t index = frame / 4;
                    const int a = source[index], b = index + 1 < source.size() ? source[index + 1] : 0;
                    const int value = (a * (4 - int(frame % 4)) + b * int(frame % 4)) / 4;
                    const int16_t scaled = int16_t(((int64_t(value) * level) >> 15) * 0x3ffe >> 15);
                    m_cuePcm.push_back(scaled); m_cuePcm.push_back(scaled);
                }
                return true;
            }
            std::array<uint8_t, 16> initialStatus() const
            {
                // Retail 0x9264 initializes through the individual setters;
                // February's default volumes are different.
                if (m_retail) return {0, 1, 0, 75, 59, 0, 0, 64, 75, 75, 64, 64, 0, 0, 0, 0};
                return {0, 1, 0, 64, 51, 64, 51, 64, 75, 75, 75, 37, 0, 0, 0, 0};
            }
            uint8_t musicLevel(uint8_t value) const
            {
                // Retail 0x96A4 uses 3/4; February uses 0x3333 / 0x4000.
                return m_retail ? (uint32_t(value) * 3) >> 2 : (uint32_t(value) * 0x3333) >> 14;
            }
            uint8_t engineLevel(uint8_t value) const
            {
                // Retail 0x97E0 copies the volume; February halves it.
                return m_retail ? value : value >> 1;
            }
            struct MovieBuffer
            {
                uint32_t address = 0;
                std::vector<uint8_t> bytes;
            };
            using MovieHistory = std::array<std::array<int64_t, 2>, 2>;
            struct StreamState
            {
                bool open = false, playing = false, closePending = false, releasePending = false;
                uint8_t closeSlot = 0;
                unsigned count = 0;
                uint64_t bytes = 0, stagedFrames = 0, released = 0, closes = 0, closeAcks = 0;
                MovieHistory history{};
                // Retail music retains ten inputs, movies only three. The
                // incoming command path enforces the selected queue's limit.
                std::array<MovieBuffer, 10> buffers{};
            };
            // local: a chunk the host queue has no room for yet is offered again every tick.
            static bool decodeStereoChunk(const MovieBuffer &buffer, MovieHistory &history, std::vector<int16_t> &pcm)
            {
                struct Last { uint64_t key = 0; MovieHistory before{}, after{}; std::vector<int16_t> pcm; };
                static thread_local Last last;
                const uint64_t key = contentHash(buffer.bytes.data(), buffer.bytes.size()) | 1;
                if (last.key == key && last.before == history)
                {
                    history = last.after;
                    pcm = last.pcm;
                    return true;
                }
                const MovieHistory before = history;
                if (!decodeStereoChunkNow(buffer, history, pcm)) return false;
                last.key = key; last.before = before; last.after = history; last.pcm = pcm;
                return true;
            }
            static bool decodeStereoChunkNow(const MovieBuffer &buffer, MovieHistory &history, std::vector<int16_t> &pcm)
            {
                // Verified February/retail movies and retail music: planar PSX
                // ADPCM channels. History survives chunk boundaries. Predictor
                // arithmetic matches the independently checked FFmpeg experiment.
                constexpr unsigned bytes = 0x2fc0, frames = bytes / 16 * 28;
                if (buffer.bytes.size() != 0x40 + bytes * 2) return false;
                for (unsigned offset = 0x40; offset < buffer.bytes.size(); offset += 16)
                    if ((buffer.bytes[offset] >> 4) > 4 || buffer.bytes[offset + 1] != 2) return false;
                constexpr int coefficients[5][2] = {{0,0},{60,0},{115,-52},{98,-55},{122,-60}};
                pcm.resize(frames * 2);
                for (unsigned channel = 0; channel < 2; ++channel)
                {
                    unsigned frame = 0;
                    auto &h = history[channel];
                    for (unsigned offset = 0; offset < bytes; offset += 16)
                    {
                        const auto *block = buffer.bytes.data() + 0x40 + channel * bytes + offset;
                        const auto &coefficient = coefficients[block[0] >> 4];
                        const unsigned shift = block[0] & 15;
                        for (unsigned sample = 0; sample < 28; ++sample)
                        {
                            const int nibble = (block[2 + sample / 2] >> (4 * (sample & 1))) & 15;
                            const int signedNibble = nibble < 8 ? nibble : nibble - 16;
                            const int64_t value = ((signedNibble * 4096) >> shift) +
                                (h[0] * coefficient[0] + h[1] * coefficient[1]) / 64;
                            h[1] = h[0]; h[0] = value;
                            pcm[(frame++) * 2 + channel] = static_cast<int16_t>(std::clamp<int64_t>(value, -32768, 32767));
                        }
                    }
                }
                return true;
            }
            static SifCommandReply makeAck(const std::array<uint8_t, 64> &packet)
            {
                SifCommandReply ack{0, {packet.begin(), packet.end()}};
                writeWord(ack.packet.data(), 64);
                writeWord(ack.packet.data() + 4, 0);
                writeWord(ack.packet.data() + 8, 0);
                ack.packet[0x1c] = 3;
                return ack;
            }
            static constexpr uint32_t kBufferSize = 0x100000;
            static uint16_t readHalf(const uint8_t *p)
            {
                return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
            }
            static uint32_t readWord(const uint8_t *p)
            {
                return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
            }
            static void writeWord(uint8_t *p, uint32_t value)
            {
                for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
            }
            IopHost &m_host;
            const bool m_retail;
            bool m_diagnosticSilent = false;
            uint64_t m_silentCommands = 0;
            std::vector<int16_t> m_cuePcm;
            bool m_cueAttempted = false;
            bool m_cueEnabled = true;
            uint32_t m_cueVoice = 0, m_cueCommands = 0;
            std::array<uint8_t, 64> m_retailLevelRecord{};
            EngineStates m_engines{};
            SkidPitches m_skidPitches{};
            SkidPitches m_roadPitches{};
            SkidPitches m_effect20Pitches{};
            SkidPitches m_selectorPitches{};
            std::array<bool, 8> m_selectorRepeats{};
            EngineEffectVoices m_effect32Voices{};
            EngineEffectVoices m_playerEffect32Voices{};
            EngineEffectVoices m_effect4Voices{};
            EngineEffectVoices m_effect8Voices{};
            EngineEffectVoices m_alternateEngineVoices{};
            Listeners m_listeners{};
            Emitters m_emitters{};
            std::array<Emitter, 4> m_tornado{};
            uint64_t m_tornadoCommands = 0;
            ShotRandom m_shotRandom{};
            uint64_t m_shotRequests = 0, m_shotStarts = 0;
            uint32_t m_lastShotPitch = 0;
            bool m_engineAliasesReady = false;
            uint64_t m_engineUpdates = 0;
            EngineRejection m_engineRejection{};
            std::array<SoundTable, 2> m_soundTables{};
            SoundBank m_pendingBank;
            std::array<SoundBank, 16> m_soundBanks{};
            std::vector<SoundDefinition> m_soundDefinitions;
            uint32_t m_bankAllocatedBytes = 0;
            uint64_t m_bankVoiceCommands = 0, m_lastBankSound = 0, m_lastBankVoiceFrames = 0, m_lastBankVoiceHash = 0;
            bool m_environmentEnabled = false;
            RumbleReverbTables m_reverbTables{};
            RumbleReverbState m_reverb{};
            uint64_t m_reverbMask = 0;
            bool m_reverbTablesReady = false;
            mutable std::mutex m_mutex;
            uint32_t m_iopBuffer = 0, m_eeBuffer = 0, m_eeSize = 0;
            uint64_t m_commands = 0, m_unsupported = 0;
            uint32_t m_lastKind = 0, m_loggedKinds = 0;
            bool m_ready = false;
            std::array<uint8_t, 16> m_status{0, 1, 0, 64, 51, 64, 51, 64, 75, 75, 75, 37, 0, 0, 0, 0};
            bool m_statusPending = false;
            uint8_t m_statusSlot = 0;
            SifCommandReply m_deferredStatus{};
            uint64_t m_batches = 0, m_statusAcks = 0;
            uint32_t m_lastBatchCount = 0, m_lastOpcode = 0, m_controlStage = 0;
            uint32_t m_lastEngineUpdateMask = 0, m_lastEngineInitMask = 0, m_lastPlayerUpdateMask = 0;
            bool m_streamStopRequested = false;
            bool m_soundEnabled = false;
            StreamState m_movie{}, m_music{};
            std::vector<uint8_t> m_voiceover;
            unsigned m_voiceoverReleases = 0;
            uint64_t m_voiceoverUploads = 0, m_voiceoverHash = 0;
            struct SpeechState { unsigned handle = 0; uint32_t id = 0xffffffffu; bool playing = false, paused = false; };
            SpeechState m_speech{};
            bool m_audioPaused = false;
            uint64_t m_speechStarts = 0, m_speechCompletions = 0;
            uint64_t m_speechFrames = 0, m_speechHash = 0;
            uint64_t m_immediateCommands = 0;
            uint64_t m_levelResets = 0;
            uint32_t m_ambientStream = 0xffffffffu, m_ambientObject = 0;
            std::array<uint32_t, 3> m_ambientPosition{};
            uint32_t m_engineStream = 0xffffffffu, m_enginePlayer = 0xffffffffu;
        };
    }

    std::unique_ptr<IopService> createRumbleAudioService(IopHost &host)
    {
        return std::make_unique<RumbleAudio>(host);
    }

    std::unique_ptr<IopService> createRumbleRetailAudioService(IopHost &host)
    {
        return std::make_unique<RumbleAudio>(host, true);
    }
}
