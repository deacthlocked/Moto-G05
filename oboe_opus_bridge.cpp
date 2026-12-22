#include <oboe/Oboe.h>
#include <opus.h>
#include <cstdint>
#include <memory>

extern "C" {
struct VoiceTransport;
ssize_t vt_send_opus(VoiceTransport *vt, const uint8_t *opus, uint16_t opus_len, uint32_t ts_ms);
uint16_t jb_pop(void *jb, uint8_t out_opus[400]);
}

constexpr int32_t kSampleRate = 48000;
constexpr int32_t kFrameSamples = 960; /* 20 ms a 48 kHz */

class VoiceEngine {
public:
    bool start(VoiceTransport *vt, void *jb_ptr) {
        vt_ = vt;
        jb_ = jb_ptr;
        int err = 0;
        enc_ = opus_encoder_create(kSampleRate, 1, OPUS_APPLICATION_VOIP, &err);
        dec_ = opus_decoder_create(kSampleRate, 1, &err);
        if (!enc_ || !dec_) return false;

        opus_encoder_ctl(enc_, OPUS_SET_BITRATE(24000));
        opus_encoder_ctl(enc_, OPUS_SET_INBAND_FEC(1));
        opus_encoder_ctl(enc_, OPUS_SET_PACKET_LOSS_PERC(10));

        oboe::AudioStreamBuilder inBuilder;
        inBuilder.setDirection(oboe::Direction::Input)
                 ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
                 ->setSharingMode(oboe::SharingMode::Exclusive)
                 ->setUsage(oboe::Usage::VoiceCommunication)
                 ->setInputPreset(oboe::InputPreset::VoiceCommunication)
                 ->setFormat(oboe::AudioFormat::I16)
                 ->setChannelCount(oboe::ChannelCount::Mono)
                 ->setSampleRate(kSampleRate);
        if (inBuilder.openStream(inStream_) != oboe::Result::OK) return false;

        oboe::AudioStreamBuilder outBuilder;
        outBuilder.setDirection(oboe::Direction::Output)
                  ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
                  ->setSharingMode(oboe::SharingMode::Exclusive)
                  ->setUsage(oboe::Usage::VoiceCommunication)
                  ->setFormat(oboe::AudioFormat::I16)
                  ->setChannelCount(oboe::ChannelCount::Mono)
                  ->setSampleRate(kSampleRate);
        if (outBuilder.openStream(outStream_) != oboe::Result::OK) return false;

        return inStream_->requestStart() == oboe::Result::OK &&
               outStream_->requestStart() == oboe::Result::OK;
    }

    /* Ejecutar en un hilo dedicado de captura (fuera del callback RT) */
    void pumpCaptureOnce() {
        int16_t pcm[kFrameSamples];
        auto res = inStream_->read(pcm, kFrameSamples, 100'000'000LL);
        if (!res || res.value() != kFrameSamples) return;

        uint8_t pkt[400];
        opus_int32 n = opus_encode(enc_, pcm, kFrameSamples, pkt, sizeof(pkt));
        if (n > 0) {
            txMs_ += 20;
            vt_send_opus(vt_, pkt, static_cast<uint16_t>(n), txMs_);
        }
    }

    /* Ejecutar en un hilo dedicado de reproducción mientras otro hilo llama vt_recv_once() */
    void pumpPlaybackOnce() {
        uint8_t pkt[400];
        int16_t pcm[kFrameSamples];
        uint16_t len = jb_pop(jb_, pkt);
        int samples = (len > 0)
            ? opus_decode(dec_, pkt, len, pcm, kFrameSamples, 0)
            : opus_decode(dec_, nullptr, 0, pcm, kFrameSamples, 0); /* PLC */
        if (samples > 0) {
            outStream_->write(pcm, samples, 100'000'000LL);
        }
    }

    void stop() {
        if (inStream_) inStream_->close();
        if (outStream_) outStream_->close();
        if (enc_) { opus_encoder_destroy(enc_); enc_ = nullptr; }
        if (dec_) { opus_decoder_destroy(dec_); dec_ = nullptr; }
    }

private:
    VoiceTransport *vt_ = nullptr;
    void *jb_ = nullptr;
    OpusEncoder *enc_ = nullptr;
    OpusDecoder *dec_ = nullptr;
    std::shared_ptr<oboe::AudioStream> inStream_;
    std::shared_ptr<oboe::AudioStream> outStream_;
    uint32_t txMs_ = 0;
};
