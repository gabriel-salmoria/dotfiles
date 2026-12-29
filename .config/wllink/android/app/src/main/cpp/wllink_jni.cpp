#include <android/log.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <oboe/Oboe.h>
#include <opus/opus.h>
#include <poll.h>
#include <sodium.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

extern "C" {
#include "noise.h"
#include "proto.h"
}

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "wllink-jni", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "wllink-jni", __VA_ARGS__)

static constexpr int AUDIO_RATE = 48000;
static constexpr int FRAME_SAMPLES = 480;       /* 10 ms at 48 kHz */
static constexpr int RELAY_RING_FRAMES = 4800;  /* 100 ms stereo ring */

struct SessionCtx;

/* ---------- Low-Latency Oboe Mic Capture (Phone -> PC, 48kHz mono 10ms Opus) ---------- */
class MicCallback : public oboe::AudioStreamDataCallback {
public:
    explicit MicCallback(SessionCtx *ctx);
    ~MicCallback() override;
    bool init();
    oboe::DataCallbackResult onAudioReady(oboe::AudioStream *stream, void *audioData, int32_t numFrames) override;

private:
    SessionCtx *ctx_;
    OpusEncoder *enc_ = nullptr;
    int16_t acc_[FRAME_SAMPLES * 2]{};
    int acc_len_ = 0;
    uint32_t seq_ = 0;
    uint32_t ts_ = 0;
};

/* ---------- Low-Latency Oboe AudioRelay Playback (PC -> Phone, 48kHz stereo 10ms Opus) ---------- */
class RelayCallback : public oboe::AudioStreamDataCallback {
public:
    RelayCallback();
    ~RelayCallback() override;
    bool init();
    void pushPacket(const uint8_t *pkt, size_t len);
    oboe::DataCallbackResult onAudioReady(oboe::AudioStream *stream, void *audioData, int32_t numFrames) override;

private:
    OpusDecoder *dec_ = nullptr;
    std::mutex mu_;
    int16_t ring_[RELAY_RING_FRAMES * 2]{};
    size_t rpos_ = 0;
    size_t wpos_ = 0;
    bool primed_ = false;
};

struct SessionCtx {
    NoiseHandshake hs{};
    NoiseSession sess{};

    std::mutex tcp_tx_mu;
    std::mutex udp_tx_mu;
    std::mutex rx_mu;

    int tcp_fd = -1;
    int udp_fd = -1;
    int stop_evfd = -1;
    std::atomic<bool> is_usb{false};
    std::atomic<bool> has_udp{false};
    struct sockaddr_in peer_udp{};

    std::atomic<uint32_t> video_frame_id{1};

    std::mutex audio_mu;
    std::shared_ptr<oboe::AudioStream> mic_stream;
    std::unique_ptr<MicCallback> mic_cb;

    std::shared_ptr<oboe::AudioStream> relay_stream;
    std::unique_ptr<RelayCallback> relay_cb;

    bool sendTcpLocked(uint8_t ch, uint8_t flags, const uint8_t *plain, size_t len, bool nonblock_drop) {
        if (tcp_fd < 0 || !sess.established || len > WLLINK_MAX_PAYLOAD) return false;
        size_t need = 4U + 10U + len + NOISE_TAG_LEN;
        uint8_t stack_buf[2048];
        std::vector<uint8_t> heap_buf;
        uint8_t *frame = stack_buf;
        if (need > sizeof(stack_buf)) {
            heap_buf.resize(need);
            frame = heap_buf.data();
        }
        size_t flen = noise_tcp_encrypt(&sess, ch, flags, plain, len, frame, need);
        if (flen == 0) return false;

        size_t off = 0;
        while (off < flen) {
            int sflags = MSG_NOSIGNAL | ((nonblock_drop && off == 0) ? MSG_DONTWAIT : 0);
            ssize_t w = send(tcp_fd, frame + off, flen - off, sflags);
            if (w > 0) {
                off += (size_t)w;
            } else if (w < 0 && errno == EINTR) {
                continue;
            } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (nonblock_drop && off == 0) return false;
                usleep(500);
            } else {
                return false;
            }
        }
        return true;
    }

    bool sendReliable(uint8_t ch, uint8_t flags, const uint8_t *plain, size_t len) {
        std::lock_guard<std::mutex> lk(tcp_tx_mu);
        return sendTcpLocked(ch, flags, plain, len, false);
    }

    bool sendRealtime(uint8_t ch, uint8_t flags, const uint8_t *plain, size_t len) {
        if (!is_usb.load() && has_udp.load() && len + 30U <= WLLINK_MAX_UDP_DATAGRAM) {
            std::lock_guard<std::mutex> lk(udp_tx_mu);
            if (!sess.established || udp_fd < 0 || !has_udp.load()) return false;
            uint8_t dgram[WLLINK_MAX_UDP_DATAGRAM];
            size_t dlen = noise_udp_encrypt(&sess, ch, flags, plain, len, dgram, sizeof(dgram));
            if (dlen == 0) return false;
            ssize_t w = sendto(udp_fd, dgram, dlen, MSG_DONTWAIT,
                               reinterpret_cast<const struct sockaddr *>(&peer_udp), sizeof(peer_udp));
            return w == (ssize_t)dlen;
        }
        std::lock_guard<std::mutex> lk(tcp_tx_mu);
        return sendTcpLocked(ch, flags, plain, len, true);
    }

    void stopMic() {
        std::lock_guard<std::mutex> lk(audio_mu);
        if (mic_stream) {
            mic_stream->requestStop();
            mic_stream->close();
            mic_stream.reset();
        }
        mic_cb.reset();
    }

    void stopRelay() {
        std::lock_guard<std::mutex> lk(audio_mu);
        if (relay_stream) {
            relay_stream->requestStop();
            relay_stream->close();
            relay_stream.reset();
        }
        relay_cb.reset();
    }

    ~SessionCtx() {
        stopMic();
        stopRelay();
        {
            std::lock_guard<std::mutex> lk1(tcp_tx_mu);
            std::lock_guard<std::mutex> lk2(udp_tx_mu);
            if (tcp_fd >= 0) { close(tcp_fd); tcp_fd = -1; }
            if (udp_fd >= 0) { close(udp_fd); udp_fd = -1; }
            if (stop_evfd >= 0) { close(stop_evfd); stop_evfd = -1; }
            has_udp.store(false);
            noise_session_clear(&sess);
            noise_handshake_clear(&hs);
        }
    }
};

/* ---------- MicCallback Implementation ---------- */

MicCallback::MicCallback(SessionCtx *ctx) : ctx_(ctx) {}
MicCallback::~MicCallback() {
    if (enc_) opus_encoder_destroy(enc_);
}

bool MicCallback::init() {
    int err = 0;
    enc_ = opus_encoder_create(AUDIO_RATE, 1, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &err);
    if (!enc_ || err != OPUS_OK) return false;
    opus_encoder_ctl(enc_, OPUS_SET_BITRATE(48000));
    opus_encoder_ctl(enc_, OPUS_SET_COMPLEXITY(5));
    opus_encoder_ctl(enc_, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    opus_encoder_ctl(enc_, OPUS_SET_INBAND_FEC(1));
    return true;
}

oboe::DataCallbackResult MicCallback::onAudioReady(oboe::AudioStream *stream,
                                                   void *audioData, int32_t numFrames) {
    (void)stream;
    const auto *src = static_cast<const int16_t *>(audioData);
    int32_t pos = 0;
    while (pos < numFrames) {
        int take = std::min(numFrames - pos, FRAME_SAMPLES - acc_len_);
        memcpy(acc_ + acc_len_, src + pos, (size_t)take * sizeof(int16_t));
        acc_len_ += take;
        pos += take;

        if (acc_len_ == FRAME_SAMPLES) {
            uint8_t pkt[AUDIO_HDR_SIZE + 512];
            int n = opus_encode(enc_, acc_, FRAME_SAMPLES, pkt + AUDIO_HDR_SIZE, 512);
            acc_len_ = 0;
            if (n > 0) {
                wl_put_u32(pkt + 0, seq_++);
                wl_put_u32(pkt + 4, ts_);
                pkt[8] = 0; /* mono */
                ts_ += FRAME_SAMPLES;
                ctx_->sendRealtime(CH_AUDIO_UP, 0, pkt, AUDIO_HDR_SIZE + (size_t)n);
            }
        }
    }
    return oboe::DataCallbackResult::Continue;
}

/* ---------- RelayCallback Implementation ---------- */

RelayCallback::RelayCallback() = default;
RelayCallback::~RelayCallback() {
    if (dec_) opus_decoder_destroy(dec_);
}

bool RelayCallback::init() {
    int err = 0;
    dec_ = opus_decoder_create(AUDIO_RATE, 2, &err);
    return dec_ && err == OPUS_OK;
}

void RelayCallback::pushPacket(const uint8_t *pkt, size_t len) {
    if (!dec_ || len <= AUDIO_HDR_SIZE) return;
    int16_t pcm[FRAME_SAMPLES * 2];
    int decoded = opus_decode(dec_, pkt + AUDIO_HDR_SIZE, (opus_int32)(len - AUDIO_HDR_SIZE),
                              pcm, FRAME_SAMPLES, 0);
    if (decoded <= 0) return;

    std::lock_guard<std::mutex> lk(mu_);
    size_t queued = (wpos_ >= rpos_) ? (wpos_ - rpos_) : (RELAY_RING_FRAMES - rpos_ + wpos_);
    /* Cap jitter buffer at ~35 ms (1680 frames) to prevent latency drift */
    if (queued > 1680) {
        size_t drop = queued - 960;
        rpos_ = (rpos_ + drop) % RELAY_RING_FRAMES;
    }
    for (int i = 0; i < decoded; i++) {
        size_t next = (wpos_ + 1) % RELAY_RING_FRAMES;
        if (next == rpos_) break;
        ring_[wpos_ * 2 + 0] = pcm[i * 2 + 0];
        ring_[wpos_ * 2 + 1] = pcm[i * 2 + 1];
        wpos_ = next;
    }
    queued = (wpos_ >= rpos_) ? (wpos_ - rpos_) : (RELAY_RING_FRAMES - rpos_ + wpos_);
    if (!primed_ && queued >= FRAME_SAMPLES * 2) primed_ = true;
}

oboe::DataCallbackResult RelayCallback::onAudioReady(oboe::AudioStream *stream,
                                                     void *audioData, int32_t numFrames) {
    (void)stream;
    auto *dst = static_cast<int16_t *>(audioData);
    std::lock_guard<std::mutex> lk(mu_);
    if (!primed_) {
        memset(dst, 0, (size_t)numFrames * 2 * sizeof(int16_t));
        return oboe::DataCallbackResult::Continue;
    }
    for (int32_t i = 0; i < numFrames; i++) {
        if (rpos_ != wpos_) {
            dst[i * 2 + 0] = ring_[rpos_ * 2 + 0];
            dst[i * 2 + 1] = ring_[rpos_ * 2 + 1];
            rpos_ = (rpos_ + 1) % RELAY_RING_FRAMES;
        } else {
            dst[i * 2 + 0] = 0;
            dst[i * 2 + 1] = 0;
            primed_ = false;
        }
    }
    return oboe::DataCallbackResult::Continue;
}

/* ---------- JNI Exports ---------- */

static SessionCtx *fromHandle(jlong h) {
    return reinterpret_cast<SessionCtx *>(h);
}

extern "C" {

JNIEXPORT jboolean JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeInit(JNIEnv *, jobject) {
    return noise_global_init() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jbyteArray JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeGenerateKeypair(JNIEnv *env, jobject) {
    NoiseKeypair kp{};
    noise_keygen(&kp);
    jbyteArray arr = env->NewByteArray(64);
    if (!arr) return nullptr;
    env->SetByteArrayRegion(arr, 0, 32, reinterpret_cast<const jbyte *>(kp.priv));
    env->SetByteArrayRegion(arr, 32, 32, reinterpret_cast<const jbyte *>(kp.pub));
    sodium_memzero(&kp, sizeof(kp));
    return arr;
}

JNIEXPORT jobjectArray JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeParseQrUri(JNIEnv *env, jobject, jstring juri) {
    const char *uri = env->GetStringUTFChars(juri, nullptr);
    if (!uri) return nullptr;

    char host[128]{};
    uint16_t port = 0;
    uint8_t pub[NOISE_KEY_LEN]{};
    char pin[NOISE_PIN_LEN + 1]{};
    bool ok = noise_parse_qr_uri(uri, host, sizeof(host), &port, pub, pin);
    env->ReleaseStringUTFChars(juri, uri);
    if (!ok) return nullptr;

    char b64[64]{};
    noise_b64url_encode(pub, NOISE_KEY_LEN, b64, sizeof(b64));
    char portStr[16]{};
    snprintf(portStr, sizeof(portStr), "%u", (unsigned)port);

    jclass strCls = env->FindClass("java/lang/String");
    jobjectArray out = env->NewObjectArray(4, strCls, nullptr);
    env->SetObjectArrayElement(out, 0, env->NewStringUTF(host));
    env->SetObjectArrayElement(out, 1, env->NewStringUTF(portStr));
    env->SetObjectArrayElement(out, 2, env->NewStringUTF(b64));
    env->SetObjectArrayElement(out, 3, env->NewStringUTF(pin));
    return out;
}

JNIEXPORT jbyteArray JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeB64DecodePub(JNIEnv *env, jobject, jstring jb64) {
    const char *s = env->GetStringUTFChars(jb64, nullptr);
    if (!s) return nullptr;
    uint8_t pub[NOISE_KEY_LEN]{};
    bool ok = noise_b64url_decode(s, pub, NOISE_KEY_LEN);
    env->ReleaseStringUTFChars(jb64, s);
    if (!ok) return nullptr;
    jbyteArray arr = env->NewByteArray(NOISE_KEY_LEN);
    env->SetByteArrayRegion(arr, 0, NOISE_KEY_LEN, reinterpret_cast<const jbyte *>(pub));
    return arr;
}

JNIEXPORT jlong JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeCreateSession(JNIEnv *, jobject) {
    auto *ctx = new SessionCtx();
    return reinterpret_cast<jlong>(ctx);
}

JNIEXPORT jbyteArray JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeHandshakeMsg1(JNIEnv *env, jobject, jlong handle,
                                                          jbyteArray jlocalKp, jbyteArray jserverPub,
                                                          jstring jpin, jstring jdevName) {
    auto *ctx = fromHandle(handle);
    if (!ctx) return nullptr;

    NoiseKeypair local{};
    uint8_t srvPub[NOISE_KEY_LEN]{};
    if (env->GetArrayLength(jlocalKp) != 64 || env->GetArrayLength(jserverPub) != 32) return nullptr;
    env->GetByteArrayRegion(jlocalKp, 0, 32, reinterpret_cast<jbyte *>(local.priv));
    env->GetByteArrayRegion(jlocalKp, 32, 32, reinterpret_cast<jbyte *>(local.pub));
    env->GetByteArrayRegion(jserverPub, 0, 32, reinterpret_cast<jbyte *>(srvPub));

    const char *pin = env->GetStringUTFChars(jpin, nullptr);
    const char *name = env->GetStringUTFChars(jdevName, nullptr);
    uint8_t payload[128]{};
    size_t pinLen = pin ? strlen(pin) : 0;
    memcpy(payload, (pinLen == 6) ? pin : "000000", 6);
    size_t nameLen = name ? std::min<size_t>(strlen(name), 60) : 0;
    if (nameLen > 0) memcpy(payload + 6, name, nameLen);
    if (pin) env->ReleaseStringUTFChars(jpin, pin);
    if (name) env->ReleaseStringUTFChars(jdevName, name);

    noise_ik_init_initiator(&ctx->hs, &local, srvPub);
    sodium_memzero(&local, sizeof(local));

    uint8_t msg1[512];
    size_t mlen = noise_ik_write_msg1(&ctx->hs, payload, 6 + nameLen, msg1, sizeof(msg1));
    if (mlen == 0) return nullptr;

    jbyteArray out = env->NewByteArray((jsize)mlen);
    env->SetByteArrayRegion(out, 0, (jsize)mlen, reinterpret_cast<const jbyte *>(msg1));
    return out;
}

JNIEXPORT jstring JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeHandshakeMsg2(JNIEnv *env, jobject, jlong handle,
                                                          jbyteArray jmsg2) {
    auto *ctx = fromHandle(handle);
    if (!ctx || !jmsg2) return nullptr;
    jsize len = env->GetArrayLength(jmsg2);
    if (len <= 0 || len > 512) return nullptr;
    uint8_t msg2[512];
    env->GetByteArrayRegion(jmsg2, 0, len, reinterpret_cast<jbyte *>(msg2));

    uint8_t respPl[128]{};
    size_t respLen = 0;
    bool ok = noise_ik_read_msg2(&ctx->hs, msg2, (size_t)len,
                                 respPl, sizeof(respPl) - 1, &respLen, &ctx->sess);
    noise_handshake_clear(&ctx->hs);
    if (!ok) return nullptr;
    respPl[respLen] = '\0';
    return env->NewStringUTF(reinterpret_cast<const char *>(respPl));
}

JNIEXPORT jint JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeAttachTransport(JNIEnv *env, jobject, jlong handle,
                                                            jint rawTcpFd, jboolean isUsb,
                                                            jstring jpeerIp, jint peerPort) {
    auto *ctx = fromHandle(handle);
    if (!ctx || rawTcpFd < 0) return -1;

    std::lock_guard<std::mutex> lk1(ctx->tcp_tx_mu);
    std::lock_guard<std::mutex> lk2(ctx->udp_tx_mu);
    if (ctx->tcp_fd >= 0) close(ctx->tcp_fd);
    if (ctx->udp_fd >= 0) { close(ctx->udp_fd); ctx->udp_fd = -1; }
    if (ctx->stop_evfd >= 0) { close(ctx->stop_evfd); ctx->stop_evfd = -1; }
    ctx->stop_evfd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);

    ctx->tcp_fd = dup(rawTcpFd);
    if (ctx->tcp_fd < 0) return -1;
    int one = 1, keepidle = 10, keepintvl = 3, keepcnt = 3, uto = 15000, tos = 0xB8;
    setsockopt(ctx->tcp_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(ctx->tcp_fd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
    setsockopt(ctx->tcp_fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
    setsockopt(ctx->tcp_fd, IPPROTO_TCP, TCP_KEEPIDLE, &keepidle, sizeof(keepidle));
    setsockopt(ctx->tcp_fd, IPPROTO_TCP, TCP_KEEPINTVL, &keepintvl, sizeof(keepintvl));
    setsockopt(ctx->tcp_fd, IPPROTO_TCP, TCP_KEEPCNT, &keepcnt, sizeof(keepcnt));
    setsockopt(ctx->tcp_fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &uto, sizeof(uto));
    ctx->is_usb.store(isUsb == JNI_TRUE);
    ctx->has_udp.store(false);

    int localUdpPort = 0;
    if (!ctx->is_usb.load() && jpeerIp) {
        const char *ip = env->GetStringUTFChars(jpeerIp, nullptr);
        int ufd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (ufd >= 0) {
            struct sockaddr_in loc{};
            loc.sin_family = AF_INET;
            loc.sin_addr.s_addr = htonl(INADDR_ANY);
            loc.sin_port = 0;
            if (bind(ufd, reinterpret_cast<struct sockaddr *>(&loc), sizeof(loc)) == 0) {
                socklen_t sl = sizeof(loc);
                if (getsockname(ufd, reinterpret_cast<struct sockaddr *>(&loc), &sl) == 0) {
                    localUdpPort = ntohs(loc.sin_port);
                }
                int bufSz = 1024 * 1024;
                setsockopt(ufd, SOL_SOCKET, SO_SNDBUF, &bufSz, sizeof(bufSz));
                setsockopt(ufd, SOL_SOCKET, SO_RCVBUF, &bufSz, sizeof(bufSz));
                int tos = 0xB8; /* DSCP EF -> Wi-Fi WMM Voice priority (AC_VO) */
                setsockopt(ufd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
                int ufl = fcntl(ufd, F_GETFL, 0);
                if (ufl >= 0) fcntl(ufd, F_SETFL, ufl | O_NONBLOCK);

                memset(&ctx->peer_udp, 0, sizeof(ctx->peer_udp));
                ctx->peer_udp.sin_family = AF_INET;
                ctx->peer_udp.sin_port = htons((uint16_t)peerPort);
                if (inet_pton(AF_INET, ip, &ctx->peer_udp.sin_addr) == 1) {
                    ctx->udp_fd = ufd;
                    ctx->has_udp.store(true);
                } else {
                    close(ufd);
                }
            } else {
                close(ufd);
            }
        }
        env->ReleaseStringUTFChars(jpeerIp, ip);
    }
    return localUdpPort;
}

JNIEXPORT jboolean JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeSendReliable(JNIEnv *env, jobject, jlong handle,
                                                         jint ch, jint flags, jbyteArray jplain) {
    auto *ctx = fromHandle(handle);
    if (!ctx) return JNI_FALSE;
    jsize len = jplain ? env->GetArrayLength(jplain) : 0;
    std::vector<uint8_t> buf((size_t)len);
    if (len > 0) env->GetByteArrayRegion(jplain, 0, len, reinterpret_cast<jbyte *>(buf.data()));
    return ctx->sendReliable((uint8_t)ch, (uint8_t)flags, buf.data(), (size_t)len) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeSendRealtime(JNIEnv *env, jobject, jlong handle,
                                                         jint ch, jint flags, jbyteArray jplain) {
    auto *ctx = fromHandle(handle);
    if (!ctx) return JNI_FALSE;
    jsize len = jplain ? env->GetArrayLength(jplain) : 0;
    uint8_t buf[WLLINK_MAX_UDP_DATAGRAM];
    if (len < 0 || (size_t)len > sizeof(buf)) return JNI_FALSE;
    if (len > 0) env->GetByteArrayRegion(jplain, 0, len, reinterpret_cast<jbyte *>(buf));
    return ctx->sendRealtime((uint8_t)ch, (uint8_t)flags, buf, (size_t)len) ? JNI_TRUE : JNI_FALSE;
}

/* Decrypts a TCP frame body; returns [ch, flags, plain...] or null on auth failure */
JNIEXPORT jbyteArray JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeTcpDecrypt(JNIEnv *env, jobject, jlong handle,
                                                       jbyteArray jbody) {
    auto *ctx = fromHandle(handle);
    if (!ctx || !jbody) return nullptr;
    jsize blen = env->GetArrayLength(jbody);
    if (blen < 26) return nullptr;
    std::vector<uint8_t> body((size_t)blen);
    env->GetByteArrayRegion(jbody, 0, blen, reinterpret_cast<jbyte *>(body.data()));

    std::vector<uint8_t> out(2U + (size_t)blen);
    uint8_t ch = 0, flags = 0;
    size_t plen = 0;
    bool ok = false;
    {
        std::lock_guard<std::mutex> lk(ctx->rx_mu);
        ok = noise_tcp_decrypt(&ctx->sess, body.data(), (size_t)blen,
                               &ch, &flags, out.data() + 2, (size_t)blen, &plen);
    }
    if (!ok) return nullptr;

    /* Fast path: feed USB AudioRelay directly into Oboe right here in C++! */
    if (ch == CH_AUDIO_DOWN) {
        std::lock_guard<std::mutex> lk(ctx->audio_mu);
        if (ctx->relay_cb) ctx->relay_cb->pushPacket(out.data() + 2, plen);
        jbyteArray empty = env->NewByteArray(2);
        out[0] = ch; out[1] = flags;
        env->SetByteArrayRegion(empty, 0, 2, reinterpret_cast<const jbyte *>(out.data()));
        return empty;
    }

    out[0] = ch;
    out[1] = flags;
    jbyteArray res = env->NewByteArray((jsize)(2 + plen));
    env->SetByteArrayRegion(res, 0, (jsize)(2 + plen), reinterpret_cast<const jbyte *>(out.data()));
    return res;
}

/* Zero-wakeup blocking poll on {udp_fd, stop_evfd}: 0 wakeups/sec when idle, <10us clean shutdown!
 * Returns: 1 = audio packet processed, 0 = ignored, -1 = stopped/closed */
JNIEXPORT jint JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeUdpPumpOnce(JNIEnv *, jobject, jlong handle) {
    auto *ctx = fromHandle(handle);
    if (!ctx || ctx->udp_fd < 0 || ctx->stop_evfd < 0) return -1;

    struct pollfd pf[2];
    pf[0].fd = ctx->udp_fd;
    pf[0].events = POLLIN;
    pf[0].revents = 0;
    pf[1].fd = ctx->stop_evfd;
    pf[1].events = POLLIN;
    pf[1].revents = 0;

    int pr = poll(pf, 2, -1);
    if (pr < 0) {
        if (errno == EINTR) return 0;
        return -1;
    }
    if (pf[1].revents & (POLLIN | POLLERR | POLLHUP)) return -1;
    if (!(pf[0].revents & POLLIN)) return 0;

    uint8_t raw[WLLINK_MAX_UDP_DATAGRAM + 64];
    ssize_t n = recv(ctx->udp_fd, raw, sizeof(raw), MSG_DONTWAIT);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
        return -1;
    }
    if (n == 0) return -1;

    uint8_t ch = 0, flags = 0;
    uint8_t plain[WLLINK_MAX_UDP_DATAGRAM];
    size_t plen = 0;
    bool ok = false;
    {
        std::lock_guard<std::mutex> lk(ctx->rx_mu);
        ok = noise_udp_decrypt(&ctx->sess, raw, (size_t)n, &ch, &flags, plain, sizeof(plain), &plen);
    }
    if (!ok) return 0;
    if (ch == CH_AUDIO_DOWN) {
        std::lock_guard<std::mutex> lk(ctx->audio_mu);
        if (ctx->relay_cb) ctx->relay_cb->pushPacket(plain, plen);
        return 1;
    }
    return 0;
}

JNIEXPORT void JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeWakeUdp(JNIEnv *, jobject, jlong handle) {
    auto *ctx = fromHandle(handle);
    if (!ctx || ctx->stop_evfd < 0) return;
    uint64_t one = 1;
    ssize_t w = write(ctx->stop_evfd, &one, sizeof(one));
    (void)w;
}

JNIEXPORT jboolean JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeVideoSendFrame(JNIEnv *env, jobject, jlong handle,
                                                           jobject directBuf, jint offset,
                                                           jint length, jint ptsUs, jboolean isKey,
                                                           jint rotIdx) {
    auto *ctx = fromHandle(handle);
    if (!ctx || !directBuf || length <= 0 || length > (jint)WLLINK_MAX_VIDEO_FRAME) return JNI_FALSE;
    auto *base = static_cast<const uint8_t *>(env->GetDirectBufferAddress(directBuf));
    if (!base) return JNI_FALSE;
    const uint8_t *data = base + offset;

    uint32_t fid = ctx->video_frame_id.fetch_add(1);
    uint8_t vflags = ((isKey == JNI_TRUE) ? VIDEO_FLAG_KEYFRAME : 0U) |
                     ((uint8_t)((rotIdx & 3) << VIDEO_FLAG_ROT_SHIFT));

    /* Over USB TCP we can ship larger chunks (~32 KiB) for minimal syscall overhead;
     * over Wi-Fi UDP we strictly respect WLLINK_VIDEO_FRAG_MAX (1180 B) and micro-pace bursts
     * every 4 packets (150 us) to prevent Wi-Fi driver/router tail drops on IDR keyframes! */
    const bool usb = ctx->is_usb.load();
    const size_t maxChunk = usb ? 32768U : WLLINK_VIDEO_FRAG_MAX;
    uint16_t fragTotal = (uint16_t)(((size_t)length + maxChunk - 1U) / maxChunk);
    if (fragTotal == 0 || fragTotal > WLLINK_MAX_VIDEO_FRAGS) return JNI_FALSE;

    std::vector<uint8_t> pkt(VIDEO_HDR_SIZE + maxChunk);
    size_t pos = 0;
    for (uint16_t fi = 0; fi < fragTotal; fi++) {
        size_t chunk = std::min(maxChunk, (size_t)length - pos);
        wl_put_u32(pkt.data() + 0, fid);
        wl_put_u32(pkt.data() + 4, (uint32_t)ptsUs);
        wl_put_u16(pkt.data() + 8, fi);
        wl_put_u16(pkt.data() + 10, fragTotal);
        pkt[12] = vflags;
        memcpy(pkt.data() + VIDEO_HDR_SIZE, data + pos, chunk);
        pos += chunk;

        bool sent = usb
                  ? ctx->sendReliable(CH_VIDEO_UP, 0, pkt.data(), VIDEO_HDR_SIZE + chunk)
                  : ctx->sendRealtime(CH_VIDEO_UP, 0, pkt.data(), VIDEO_HDR_SIZE + chunk);
        if (!sent) return JNI_FALSE;
        if (!usb && (fi & 3U) == 3U && (uint32_t)fi + 1U < fragTotal) {
            usleep(150);
        }
    }
    return JNI_TRUE;
}

JNIEXPORT jboolean JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeMicStart(JNIEnv *, jobject, jlong handle) {
    auto *ctx = fromHandle(handle);
    if (!ctx) return JNI_FALSE;
    ctx->stopMic();

    std::lock_guard<std::mutex> lk(ctx->audio_mu);
    auto cb = std::make_unique<MicCallback>(ctx);
    if (!cb->init()) return JNI_FALSE;

    oboe::AudioStreamBuilder b;
    b.setDirection(oboe::Direction::Input)
     ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
     ->setSharingMode(oboe::SharingMode::Exclusive)
     ->setFormat(oboe::AudioFormat::I16)
     ->setChannelCount(oboe::ChannelCount::Mono)
     ->setSampleRate(AUDIO_RATE)
     ->setInputPreset(oboe::InputPreset::VoiceCommunication)
     ->setDataCallback(cb.get());

    std::shared_ptr<oboe::AudioStream> stream;
    oboe::Result r = b.openStream(stream);
    if (r != oboe::Result::OK) {
        LOGE("Oboe mic openStream failed: %s", oboe::convertToText(r));
        return JNI_FALSE;
    }
    r = stream->requestStart();
    if (r != oboe::Result::OK) {
        stream->close();
        return JNI_FALSE;
    }
    ctx->mic_cb = std::move(cb);
    ctx->mic_stream = std::move(stream);
    LOGI("Oboe Phone Mic started (API=%d, sharing=%d)", (int)ctx->mic_stream->getAudioApi(),
         (int)ctx->mic_stream->getSharingMode());
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeMicStop(JNIEnv *, jobject, jlong handle) {
    auto *ctx = fromHandle(handle);
    if (ctx) ctx->stopMic();
}

JNIEXPORT jboolean JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeRelayStart(JNIEnv *, jobject, jlong handle) {
    auto *ctx = fromHandle(handle);
    if (!ctx) return JNI_FALSE;
    ctx->stopRelay();

    std::lock_guard<std::mutex> lk(ctx->audio_mu);
    auto cb = std::make_unique<RelayCallback>();
    if (!cb->init()) return JNI_FALSE;

    oboe::AudioStreamBuilder b;
    b.setDirection(oboe::Direction::Output)
     ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
     ->setSharingMode(oboe::SharingMode::Exclusive)
     ->setFormat(oboe::AudioFormat::I16)
     ->setChannelCount(oboe::ChannelCount::Stereo)
     ->setSampleRate(AUDIO_RATE)
     ->setUsage(oboe::Usage::Media)
     ->setDataCallback(cb.get());

    std::shared_ptr<oboe::AudioStream> stream;
    oboe::Result r = b.openStream(stream);
    if (r != oboe::Result::OK) {
        LOGE("Oboe relay openStream failed: %s", oboe::convertToText(r));
        return JNI_FALSE;
    }
    stream->setBufferSizeInFrames(stream->getFramesPerBurst() * 2);
    r = stream->requestStart();
    if (r != oboe::Result::OK) {
        stream->close();
        return JNI_FALSE;
    }
    ctx->relay_cb = std::move(cb);
    ctx->relay_stream = std::move(stream);
    LOGI("Oboe AudioRelay started (burst=%d)", ctx->relay_stream->getFramesPerBurst());
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeRelayStop(JNIEnv *, jobject, jlong handle) {
    auto *ctx = fromHandle(handle);
    if (ctx) ctx->stopRelay();
}

JNIEXPORT void JNICALL
Java_com_voidrose_wllink_NativeBridge_nativeDestroySession(JNIEnv *, jobject, jlong handle) {
    auto *ctx = fromHandle(handle);
    delete ctx;
}

} /* extern "C" */
