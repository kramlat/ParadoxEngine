// Voice chat: see Backend/Voice.h
#include "../Voice.h"

#include <QAudioFormat>
#include <QAudioSink>
#include <QAudioSource>
#include <QElapsedTimer>
#include <QIODevice>
#include <QMediaDevices>

#include <opus/opus.h>

#include <cstdint>
#include <vector>

namespace {

constexpr int kRate = 16000;
constexpr int kFrameSamples = 320; // 20 ms
constexpr int kFrameBytes = kFrameSamples * 2;
constexpr int kMaxHeardBacklogBytes = kRate * 2 / 5; // (0.2 s waiting to play: a burst past it is dropped, the call stays near live)

VoiceMode g_mode = VOICE_OFF;
int g_volume = 100;
NetPlay *g_net = nullptr;

QAudioSource *g_source = nullptr;
QIODevice *g_in = nullptr;
QAudioSink *g_sink = nullptr;
QIODevice *g_out = nullptr;
OpusEncoder *g_enc = nullptr;
OpusDecoder *g_dec = nullptr;
QByteArray g_mic;      // captured bytes waiting to make a frame
bool g_talking = false;
QElapsedTimer g_heard;
bool g_has_heard = false;

QAudioFormat Format() {
    QAudioFormat f;
    f.setSampleRate(kRate);
    f.setChannelCount(1);
    f.setSampleFormat(QAudioFormat::Int16);
    return f;
}

void StopMic() {
    if (g_source != nullptr) {
        g_source->stop();
        delete g_source;
        g_source = nullptr;
    }
    g_in = nullptr;
    g_mic.clear();
    g_talking = false;
}

void StartMic() {
    if (g_source != nullptr)
        return;
    const QAudioDevice device = QMediaDevices::defaultAudioInput();
    if (device.isNull())
        return;
    g_source = new QAudioSource(device, Format());
    g_in = g_source->start();
    if (g_in == nullptr)
        StopMic();
}

void StopSpeaker() {
    if (g_sink != nullptr) {
        g_sink->stop();
        delete g_sink;
        g_sink = nullptr;
    }
    g_out = nullptr;
}

void StartSpeaker() {
    if (g_sink != nullptr)
        return;
    const QAudioDevice device = QMediaDevices::defaultAudioOutput();
    if (device.isNull())
        return;
    g_sink = new QAudioSink(device, Format());
    g_sink->setVolume(g_volume / 100.0);
    g_out = g_sink->start();
    if (g_out == nullptr)
        StopSpeaker();
}

void StopAll() {
    StopMic();
    StopSpeaker();
    if (g_enc != nullptr) {
        opus_encoder_destroy(g_enc);
        g_enc = nullptr;
    }
    if (g_dec != nullptr) {
        opus_decoder_destroy(g_dec);
        g_dec = nullptr;
    }
    g_has_heard = false;
}

void EnsureCodec() {
    int err = 0;
    if (g_enc == nullptr) {
        g_enc = opus_encoder_create(kRate, 1, OPUS_APPLICATION_VOIP, &err);
        if (g_enc != nullptr) {
            opus_encoder_ctl(g_enc, OPUS_SET_BITRATE(24000));
            opus_encoder_ctl(g_enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
        }
    }
    if (g_dec == nullptr)
        g_dec = opus_decoder_create(kRate, 1, &err);
}

} // namespace

extern "C" {

void Voice_SetMode(VoiceMode mode) {
    if ((int)mode < 0 || mode >= VOICE_MODE_COUNT)
        mode = VOICE_OFF;
    g_mode = mode;
    if (mode == VOICE_OFF)
        StopAll();
}

VoiceMode Voice_GetMode(void) {
    return g_mode;
}

void Voice_SetVolume(int percent) {
    g_volume = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    if (g_sink != nullptr)
        g_sink->setVolume(g_volume / 100.0);
}

void Voice_Attach(NetPlay *n) {
    if (g_net != n)
        StopAll();
    g_net = n;
}

void Voice_Detach(void) {
    g_net = nullptr;
    StopAll();
}

bool Voice_Talking(void) {
    return g_talking;
}

bool Voice_Hearing(void) {
    return g_has_heard && g_heard.elapsed() < 500;
}

// Serviced from NetPlay_Poll
void Voice_Pump(NetPlay *n) {
    if (n == nullptr || n != g_net || g_mode == VOICE_OFF)
        return;
    EnsureCodec();
    if (g_enc == nullptr || g_dec == nullptr)
        return;

    // the other side: decode what has come and queue it for the speakers
    uint8_t packet[1200];
    size_t size;
    while ((size = NetPlay_RecvVoice(n, packet, sizeof(packet))) > 0) {
        StartSpeaker();
        if (g_out == nullptr)
            continue;
        int16_t pcm[kFrameSamples * 3]; // (up to 60 ms in a packet)
        const int samples = opus_decode(g_dec, packet, (opus_int32)size, pcm, kFrameSamples * 3, 0);
        if (samples <= 0)
            continue;
        g_heard.start();
        g_has_heard = true;
        const int queued = g_sink->bufferSize() - (int)g_sink->bytesFree();
        if (queued > kMaxHeardBacklogBytes)
            continue; // (too far behind: this one is dropped to catch up)
        g_out->write(reinterpret_cast<const char *>(pcm), samples * 2);
    }

    // this side: the microphone is open as the mode says, and its frames go
    const bool open = g_mode == VOICE_OPEN || (g_mode == VOICE_PUSH && Input_TalkHeld());
    if (!open) {
        StopMic(); // (push to talk: the microphone is closed, not just ignored)
        return;
    }
    StartMic();
    if (g_in == nullptr)
        return;
    g_mic.append(g_in->readAll());
    g_talking = true;
    while (g_mic.size() >= kFrameBytes) {
        uint8_t out[400];
        const opus_int32 bytes = opus_encode(g_enc, reinterpret_cast<const opus_int16 *>(g_mic.constData()), kFrameSamples, out, sizeof(out));
        g_mic.remove(0, kFrameBytes);
        if (bytes > 0)
            NetPlay_SendVoice(n, out, (size_t)bytes);
    }
}

} // extern "C"
