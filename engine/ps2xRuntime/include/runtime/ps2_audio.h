#ifndef PS2_AUDIO_H
#define PS2_AUDIO_H

#include <cstdint>
#include <array>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>
#include "ps2x/iop/iop_types.h"

class PS2AudioBackend
{
public:
    PS2AudioBackend();
    ~PS2AudioBackend();

    void onVagTransfer(const uint8_t *rdram, uint32_t srcAddr, uint32_t sizeBytes);
    void onVagTransferFromBuffer(const uint8_t *data, uint32_t sizeBytes, uint32_t keyAddr);
    void onSoundCommand(uint32_t sid, uint32_t rpcNum,
                        const uint8_t *sendBuf, uint32_t sendSize,
                        uint8_t *recvBuf, uint32_t recvSize);

    void play(uint32_t sampleAddr, float pitch = 1.0f, float volume = 1.0f,
              uint32_t voiceIndex = 0xFFFFFFFFu);
    void stop(uint32_t voiceId);
    void stopAll();
    void setAudioReady(bool ready);
    bool beginStereoStream(uint32_t sampleRate);
    bool queueStereoStream(const int16_t *samples, uint32_t frames);
    void mixStereoStream(uint8_t volume, bool mono);
    void stopStereoStream();
    // Pull interleaved PCM for a host sink, padding an underrun with silence.
    // Returns the number of frames actually consumed from the owned queue.
    uint32_t readStereoStream(int16_t *samples, uint32_t frames);
    // Called on the desktop thread; all raylib stream lifecycle stays there.
    void updateStereoStream();
    uint64_t stereoFramesSubmitted();
    uint32_t stereoBlocksQueued();
    bool queuePcmVoices(const int16_t *samples, uint32_t frames, uint64_t mask);
    void stopPcmVoices();
    uint32_t readPcmVoices(int16_t *samples, uint32_t frames);
    uint64_t pcmVoiceFramesSubmitted();
    bool queuePcmVoiceBatch(const std::array<std::vector<int16_t>, 64> &voices,
        const std::array<ps2x::iop::PcmLoopVoiceUpdate, 64> &loops = {},
        const std::array<ps2x::iop::PcmReverbUpdate, 2> &effects = {});
    uint64_t activePcmVoiceMask();

private:
    struct DecodedSample
    {
        std::vector<int16_t> pcm;
        uint32_t sampleRate = 44100;
    };

    struct Impl;
    std::unique_ptr<Impl> m_impl;
    bool m_audioReady = false;
    uint32_t m_mostRecentSampleKey = 0;
    std::vector<DecodedSample> m_loadOrderSamples;
    std::vector<uint32_t> m_loadOrderSampleKeys;
    std::unordered_map<uint32_t, DecodedSample> m_sampleBank;
    std::mutex m_mutex;

    void playDecodedSample(uint32_t sampleKey, DecodedSample &sample, float pitch, float volume,
                          bool isBgm = false);
    void pruneFinishedSounds();
};

#endif
