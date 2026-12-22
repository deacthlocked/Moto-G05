#include <jni.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <thread>

extern "C" {
struct VoiceTransport;
int vt_init(VoiceTransport *vt, uint16_t local_port,
            const char *peer_ip, uint16_t peer_port,
            const uint8_t key[32]);
int vt_recv_once(VoiceTransport *vt);
void vt_close(VoiceTransport *vt);
/* Devuelve el puntero a vt->jb para pasarlo a VoiceEngine::start */
void *vt_jitter_buffer(VoiceTransport *vt);
size_t vt_struct_size(void);
}

/* Declara o incluye tu clase VoiceEngine de oboe_opus_bridge.cpp */
class VoiceEngine {
public:
    bool start(VoiceTransport *vt, void *jb_ptr);
    void pumpCaptureOnce();
    void pumpPlaybackOnce();
    void stop();
};

namespace {

struct VoiceSession {
    std::unique_ptr<uint8_t[]> vtStorage;
    VoiceTransport *vt = nullptr;
    VoiceEngine engine;
    std::atomic<bool> running{false};
    std::thread captureThread;
    std::thread playbackThread;
    std::thread rxThread;

    void stopAll() {
        bool expected = true;
        if (!running.compare_exchange_strong(expected, false)) {
            return;
        }
        /* Desbloquea recv() en rxThread antes de hacer join */
        if (vt) {
            vt_close(vt);
        }
        if (rxThread.joinable()) rxThread.join();
        if (captureThread.joinable()) captureThread.join();
        if (playbackThread.joinable()) playbackThread.join();
        engine.stop();
        vt = nullptr;
    }

    ~VoiceSession() {
        stopAll();
    }
};

}  // namespace

extern "C" JNIEXPORT jlong JNICALL
Java_com_example_wifivoice_NativeVoiceEngine_nativeStart(
        JNIEnv *env,
        jobject /* thiz */,
        jint localPort,
        jstring peerIp,
        jint peerPort,
        jbyteArray keyBytes) {
    if (!peerIp || !keyBytes) {
        return 0L;
    }
    if (localPort <= 0 || localPort > 65535 || peerPort <= 0 || peerPort > 65535) {
        return 0L;
    }
    if (env->GetArrayLength(keyBytes) != 32) {
        return 0L;
    }

    const char *ipChars = env->GetStringUTFChars(peerIp, nullptr);
    if (!ipChars) {
        return 0L;
    }

    uint8_t key[32];
    env->GetByteArrayRegion(keyBytes, 0, 32, reinterpret_cast<jbyte *>(key));

    auto session = std::make_unique<VoiceSession>();
    session->vtStorage = std::make_unique<uint8_t[]>(vt_struct_size());
    std::memset(session->vtStorage.get(), 0, vt_struct_size());
    session->vt = reinterpret_cast<VoiceTransport *>(session->vtStorage.get());

    int rc = vt_init(session->vt,
                     static_cast<uint16_t>(localPort),
                     ipChars,
                     static_cast<uint16_t>(peerPort),
                     key);
    env->ReleaseStringUTFChars(peerIp, ipChars);
    std::memset(key, 0, sizeof(key));

    if (rc != 0) {
        return 0L;
    }

    if (!session->engine.start(session->vt, vt_jitter_buffer(session->vt))) {
        vt_close(session->vt);
        return 0L;
    }

    session->running.store(true);

    VoiceSession *raw = session.release();
    raw->rxThread = std::thread([raw]() {
        while (raw->running.load()) {
            vt_recv_once(raw->vt);
        }
    });
    raw->captureThread = std::thread([raw]() {
        while (raw->running.load()) {
            raw->engine.pumpCaptureOnce();
        }
    });
    raw->playbackThread = std::thread([raw]() {
        while (raw->running.load()) {
            raw->engine.pumpPlaybackOnce();
        }
    });

    return reinterpret_cast<jlong>(raw);
}

extern "C" JNIEXPORT void JNICALL
Java_com_example_wifivoice_NativeVoiceEngine_nativeStop(
        JNIEnv * /* env */,
        jobject /* thiz */,
        jlong handle) {
    if (handle == 0L) {
        return;
    }
    auto *session = reinterpret_cast<VoiceSession *>(handle);
    session->stopAll();
    delete session;
}
void *vt_jitter_buffer(VoiceTransport *vt) { return &vt->jb; }
size_t vt_struct_size(void) { return sizeof(VoiceTransport); }
