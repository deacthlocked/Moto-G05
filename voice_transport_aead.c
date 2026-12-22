#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <sodium.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define PKT_AUDIO      2
#define JB_SLOTS       16   /* 16 * 20 ms = 320 ms de ventana máxima */
#define JB_TARGET_PKTS 3    /* 60 ms de colchón inicial contra jitter Wi-Fi */
#define MAX_OPUS_BYTES 400
#define NONCE_LEN      crypto_aead_xchacha20poly1305_ietf_NPUBBYTES
#define TAG_LEN        crypto_aead_xchacha20poly1305_ietf_ABYTES
#define KEY_LEN        crypto_aead_xchacha20poly1305_ietf_KEYBYTES

#pragma pack(push, 1)
typedef struct {
    uint8_t  type;
    uint32_t seq;
    uint32_t ts_ms;
    uint16_t ct_len; /* ciphertext + tag de 16 bytes */
} FrameHdr;
#pragma pack(pop)

typedef struct {
    bool     occupied;
    uint32_t seq;
    uint16_t len;
    uint8_t  opus[MAX_OPUS_BYTES];
} JbSlot;

typedef struct {
    JbSlot   slots[JB_SLOTS];
    bool     primed;
    uint32_t next_seq;
    size_t   queued;
} JitterBuffer;

typedef struct {
    int                fd;
    struct sockaddr_in peer;
    uint8_t            key[KEY_LEN];
    uint32_t           tx_seq;
    uint32_t           highest_rx_seq;
    bool               has_rx;
    JitterBuffer       jb;
} VoiceTransport;

void jb_init(JitterBuffer *jb) {
    memset(jb, 0, sizeof(*jb));
}

void jb_push(JitterBuffer *jb, uint32_t seq, const uint8_t *opus, uint16_t len) {
    if (len == 0 || len > MAX_OPUS_BYTES) {
        return;
    }
    if (jb->primed && (int32_t)(seq - jb->next_seq) < 0) {
        return; /* Paquete demasiado tardío */
    }
    JbSlot *s = &jb->slots[seq % JB_SLOTS];
    if (!s->occupied) {
        jb->queued++;
    }
    s->occupied = true;
    s->seq = seq;
    s->len = len;
    memcpy(s->opus, opus, len);

    if (!jb->primed) {
        if (jb->queued == 1 || (int32_t)(seq - jb->next_seq) < 0) {
            jb->next_seq = seq;
        }
        if (jb->queued >= JB_TARGET_PKTS) {
            jb->primed = true;
        }
    }
}

/* Devuelve bytes Opus o 0 si falta la trama (para activar Opus PLC) */
uint16_t jb_pop(JitterBuffer *jb, uint8_t out_opus[MAX_OPUS_BYTES]) {
    if (!jb->primed) {
        return 0;
    }
    JbSlot *s = &jb->slots[jb->next_seq % JB_SLOTS];
    uint16_t len = 0;
    if (s->occupied && s->seq == jb->next_seq) {
        len = s->len;
        memcpy(out_opus, s->opus, len);
        s->occupied = false;
        if (jb->queued > 0) {
            jb->queued--;
        }
    }
    jb->next_seq++;
    return len;
}

int vt_init(VoiceTransport *vt, uint16_t local_port,
            const char *peer_ip, uint16_t peer_port,
            const uint8_t key[KEY_LEN]) {
    if (sodium_init() < 0) {
        return -1;
    }
    memset(vt, 0, sizeof(*vt));
    memcpy(vt->key, key, KEY_LEN);
    jb_init(&vt->jb);

    vt->fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (vt->fd < 0) {
        return -1;
    }
    int tos = 0xb8; /* DSCP EF (46 << 2) para cola de voz Wi-Fi WMM */
    setsockopt(vt->fd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));

    struct sockaddr_in local = {0};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = htons(local_port);
    if (bind(vt->fd, (struct sockaddr *)&local, sizeof(local)) < 0) {
        close(vt->fd);
        return -1;
    }

    vt->peer.sin_family = AF_INET;
    vt->peer.sin_port = htons(peer_port);
    if (inet_pton(AF_INET, peer_ip, &vt->peer.sin_addr) != 1) {
        close(vt->fd);
        return -1;
    }
    return 0;
}

ssize_t vt_send_opus(VoiceTransport *vt, const uint8_t *opus, uint16_t opus_len, uint32_t ts_ms) {
    if (opus_len == 0 || opus_len > MAX_OPUS_BYTES) {
        return -1;
    }
    uint32_t seq = ++vt->tx_seq;
    uint16_t ct_len = (uint16_t)(opus_len + TAG_LEN);

    FrameHdr hdr = {
        .type = PKT_AUDIO,
        .seq = htonl(seq),
        .ts_ms = htonl(ts_ms),
        .ct_len = htons(ct_len),
    };

    uint8_t pkt[sizeof(FrameHdr) + NONCE_LEN + MAX_OPUS_BYTES + TAG_LEN];
    uint8_t *nonce = pkt + sizeof(FrameHdr);
    uint8_t *ct = nonce + NONCE_LEN;

    memcpy(pkt, &hdr, sizeof(hdr));
    randombytes_buf(nonce, NONCE_LEN);

    unsigned long long out_len = 0;
    crypto_aead_xchacha20poly1305_ietf_encrypt(
        ct, &out_len, opus, opus_len,
        (const uint8_t *)&hdr, sizeof(hdr),
        NULL, nonce, vt->key);

    return sendto(vt->fd, pkt, sizeof(FrameHdr) + NONCE_LEN + (size_t)out_len, 0,
                  (struct sockaddr *)&vt->peer, sizeof(vt->peer));
}

int vt_recv_once(VoiceTransport *vt) {
    uint8_t pkt[sizeof(FrameHdr) + NONCE_LEN + MAX_OPUS_BYTES + TAG_LEN];
    ssize_t n = recv(vt->fd, pkt, sizeof(pkt), 0);
    if (n < (ssize_t)(sizeof(FrameHdr) + NONCE_LEN + TAG_LEN)) {
        return -1;
    }
    FrameHdr hdr;
    memcpy(&hdr, pkt, sizeof(hdr));
    uint16_t ct_len = ntohs(hdr.ct_len);
    if (hdr.type != PKT_AUDIO ||
        ct_len < TAG_LEN ||
        ct_len > MAX_OPUS_BYTES + TAG_LEN ||
        (size_t)n != sizeof(FrameHdr) + NONCE_LEN + ct_len) {
        return -1;
    }

    uint32_t seq = ntohl(hdr.seq);
    if (vt->has_rx && (int32_t)(seq - vt->highest_rx_seq) < -JB_SLOTS) {
        return -1; /* Descarta repeticiones viejas fuera de ventana */
    }

    const uint8_t *nonce = pkt + sizeof(FrameHdr);
    const uint8_t *ct = nonce + NONCE_LEN;
    uint8_t plain[MAX_OPUS_BYTES];
    unsigned long long plain_len = 0;

    if (crypto_aead_xchacha20poly1305_ietf_decrypt(
            plain, &plain_len, NULL,
            ct, ct_len,
            (const uint8_t *)&hdr, sizeof(hdr),
            nonce, vt->key) != 0) {
        return -1; /* Etiqueta AEAD inválida o paquete alterado */
    }

    if (!vt->has_rx || (int32_t)(seq - vt->highest_rx_seq) > 0) {
        vt->highest_rx_seq = seq;
        vt->has_rx = true;
    }
    jb_push(&vt->jb, seq, plain, (uint16_t)plain_len);
    return 0;
}
