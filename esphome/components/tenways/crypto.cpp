#include "crypto.h"

#include <cstring>
#include <psa/crypto.h>

#include "protocol.h"

namespace esphome::tenways::protocol {

static constexpr uint8_t PACKET_START = 0xA5;
static constexpr uint8_t PACKET_END = 0x5A;
static constexpr uint8_t PACKET_ENCRYPTED = 0x80;
static constexpr size_t BLOCK = 16;
// Largest padded frame wrap() encrypts; requests are far smaller.
static constexpr size_t MAX_PLAIN = MAX_PACKET_PAYLOAD;

// The input key of the session key derivation, fixed in the Tenways app.
static const uint8_t SESSION_SECRET[32] = {0x12, 0x34, 0x56, 0x78, 0x90, 0xAB, 0xCD, 0xEF, 0x11, 0x22, 0x33,
                                           0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE,
                                           0xFF, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};

// A key in the PSA store for as long as one operation needs it. PSA is the
// interface that mbedtls 3 (ESP-IDF 5) and 4 (ESP-IDF 6) have in common.
class PsaKey {
 public:
    PsaKey(psa_key_type_t type, psa_key_usage_t usage, psa_algorithm_t algorithm, const uint8_t *key, size_t len) {
        psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
        psa_set_key_type(&attributes, type);
        psa_set_key_usage_flags(&attributes, usage);
        psa_set_key_algorithm(&attributes, algorithm);
        // ESP-IDF 6 initializes PSA at boot, ESP-IDF 5 does not; again is harmless.
        this->ok_ =
            psa_crypto_init() == PSA_SUCCESS && psa_import_key(&attributes, key, len, &this->id_) == PSA_SUCCESS;
    }
    ~PsaKey() {
        if (this->ok_)
            psa_destroy_key(this->id_);
    }
    PsaKey(const PsaKey &) = delete;
    PsaKey &operator=(const PsaKey &) = delete;

    bool ok() const { return this->ok_; }
    psa_key_id_t id() const { return this->id_; }

 private:
    psa_key_id_t id_{};
    bool ok_;
};

// AES-256-CBC without padding; the callers pad.
static bool aes_cbc(const uint8_t key[32], const uint8_t iv[16], bool encrypt, const uint8_t *in, size_t len,
                    uint8_t *out) {
    static constexpr psa_algorithm_t ALGORITHM = PSA_ALG_CBC_NO_PADDING;
    const PsaKey aes(PSA_KEY_TYPE_AES, encrypt ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT, ALGORITHM, key, 32);
    if (!aes.ok())
        return false;
    psa_cipher_operation_t operation = PSA_CIPHER_OPERATION_INIT;
    size_t updated = 0;
    size_t finished = 0;
    const bool ok = (encrypt ? psa_cipher_encrypt_setup(&operation, aes.id(), ALGORITHM)
                             : psa_cipher_decrypt_setup(&operation, aes.id(), ALGORITHM)) == PSA_SUCCESS &&
                    psa_cipher_set_iv(&operation, iv, BLOCK) == PSA_SUCCESS &&
                    psa_cipher_update(&operation, in, len, out, len, &updated) == PSA_SUCCESS &&
                    psa_cipher_finish(&operation, out + updated, len - updated, &finished) == PSA_SUCCESS &&
                    updated + finished == len;
    psa_cipher_abort(&operation);
    return ok;
}

static bool hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len, uint8_t out[32]) {
    static constexpr psa_algorithm_t ALGORITHM = PSA_ALG_HMAC(PSA_ALG_SHA_256);
    const PsaKey hmac(PSA_KEY_TYPE_HMAC, PSA_KEY_USAGE_SIGN_MESSAGE, ALGORITHM, key, key_len);
    size_t written = 0;
    return hmac.ok() && psa_mac_compute(hmac.id(), ALGORITHM, data, len, out, 32, &written) == PSA_SUCCESS &&
           written == 32;
}

bool derive_session_key(const uint8_t app_random[16], const uint8_t device_random[16], uint8_t key[32]) {
    uint8_t prk[32];
    if (!hmac_sha256(app_random, HANDSHAKE_VALUE_LEN, SESSION_SECRET, sizeof(SESSION_SECRET), prk))
        return false;
    // A 32-byte key is a single expand block: T(1) = HMAC(PRK, info | 0x01).
    uint8_t info[HANDSHAKE_VALUE_LEN + 1];
    memcpy(info, device_random, HANDSHAKE_VALUE_LEN);
    info[HANDSHAKE_VALUE_LEN] = 0x01;
    return hmac_sha256(prk, sizeof(prk), info, sizeof(info), key);
}

const uint8_t *km_handshake_value(const uint8_t *data, size_t len, uint8_t type, uint8_t key) {
    if (len < 6 + HANDSHAKE_VALUE_LEN || data[0] != type || data[4] != key || data[5] != HANDSHAKE_VALUE_LEN)
        return nullptr;
    return data + 6;
}

const uint8_t *nus_handshake_value(const uint8_t *data, size_t len, uint8_t type, uint8_t key) {
    if (len < 4 + HANDSHAKE_VALUE_LEN || data[0] != type || data[2] != key || data[3] != HANDSHAKE_VALUE_LEN)
        return nullptr;
    return data + 4;
}

void Session::start(const uint8_t key[32], const uint8_t iv[16]) {
    memcpy(this->key_, key, sizeof(this->key_));
    memcpy(this->iv_, iv, sizeof(this->iv_));
    this->sequence_ = 0;
    this->active_ = true;
}

void Session::reset() {
    memset(this->key_, 0, sizeof(this->key_));
    memset(this->iv_, 0, sizeof(this->iv_));
    this->sequence_ = 0;
    this->active_ = false;
}

size_t Session::wrap(const uint8_t *frame, size_t len, uint8_t *out, size_t out_size) {
    const size_t cipher_len = (len / BLOCK + 1) * BLOCK;  // PKCS#7 always pads
    if (!this->active_ || cipher_len + PACKET_OVERHEAD > out_size || cipher_len > 0x7FFF)
        return 0;
    uint8_t *cipher = out + 5;
    memcpy(cipher, frame, len);
    memset(cipher + len, (int) (cipher_len - len), cipher_len - len);

    uint8_t padded[MAX_PLAIN];
    if (cipher_len > sizeof(padded))
        return 0;
    memcpy(padded, cipher, cipher_len);
    if (!aes_cbc(this->key_, this->iv_, true, padded, cipher_len, cipher))
        return 0;

    this->sequence_ = this->sequence_ == 0xFFFF ? 0 : this->sequence_ + 1;
    out[0] = PACKET_START;
    out[1] = PACKET_ENCRYPTED | ((cipher_len >> 8) & 0x7F);
    out[2] = cipher_len & 0xFF;
    out[3] = this->sequence_ >> 8;
    out[4] = this->sequence_ & 0xFF;
    const uint16_t crc = crc16(out, 5 + cipher_len);
    out[5 + cipher_len] = crc >> 8;
    out[6 + cipher_len] = crc & 0xFF;
    out[7 + cipher_len] = PACKET_END;
    return cipher_len + PACKET_OVERHEAD;
}

size_t Session::unwrap(const uint8_t *packet, size_t len, uint8_t *out, size_t out_size) {
    if (len < PACKET_OVERHEAD || packet[0] != PACKET_START)
        return 0;
    const bool encrypted = (packet[1] & PACKET_ENCRYPTED) != 0;
    const size_t payload_len = ((size_t) (packet[1] & 0x7F) << 8) | packet[2];
    if (len < payload_len + PACKET_OVERHEAD || payload_len > out_size || packet[7 + payload_len] != PACKET_END)
        return 0;
    const uint16_t expected = ((uint16_t) packet[5 + payload_len] << 8) | packet[6 + payload_len];
    if (crc16(packet, 5 + payload_len) != expected)
        return 0;
    if (!encrypted) {
        memcpy(out, packet + 5, payload_len);
        return payload_len;
    }
    if (!this->active_ || payload_len == 0 || payload_len % BLOCK != 0)
        return 0;

    if (!aes_cbc(this->key_, this->iv_, false, packet + 5, payload_len, out))
        return 0;
    const uint8_t pad = out[payload_len - 1];
    if (pad == 0 || pad > BLOCK)
        return 0;
    for (size_t i = payload_len - pad; i < payload_len; i++) {
        if (out[i] != pad)
            return 0;
    }
    return payload_len - pad;
}

void PacketAssembler::reset() {
    this->len_ = 0;
    this->returned_ = 0;
    this->skipped_bytes_ = 0;
}

void PacketAssembler::drop_partial() {
    this->skipped_bytes_ += this->len_ - this->returned_;
    this->len_ = 0;
    this->returned_ = 0;
}

void PacketAssembler::drop_(size_t count) {
    memmove(this->buffer_, this->buffer_ + count, this->len_ - count);
    this->len_ -= count;
}

size_t PacketAssembler::feed(const uint8_t *data, size_t len) {
    this->drop_(this->returned_);
    this->returned_ = 0;
    const size_t taken = len < sizeof(this->buffer_) - this->len_ ? len : sizeof(this->buffer_) - this->len_;
    memcpy(this->buffer_ + this->len_, data, taken);
    this->len_ += taken;
    return taken;
}

const uint8_t *PacketAssembler::next(size_t &len) {
    this->drop_(this->returned_);
    this->returned_ = 0;
    for (;;) {
        size_t start = 0;
        while (start < this->len_ && this->buffer_[start] != PACKET_START)
            ++start;
        this->skipped_bytes_ += start;
        this->drop_(start);
        if (this->len_ < 3)
            return nullptr;
        const size_t payload_len = ((size_t) (this->buffer_[1] & 0x7F) << 8) | this->buffer_[2];
        const size_t packet_len = payload_len + PACKET_OVERHEAD;
        if (payload_len <= MAX_PACKET_PAYLOAD) {
            if (this->len_ < packet_len)
                return nullptr;
            const uint16_t expected = ((uint16_t) this->buffer_[5 + payload_len] << 8) | this->buffer_[6 + payload_len];
            if (this->buffer_[packet_len - 1] == PACKET_END && crc16(this->buffer_, 5 + payload_len) == expected) {
                this->returned_ = packet_len;
                len = packet_len;
                return this->buffer_;
            }
        }
        // Not a packet start after all: search again from the next byte, so a
        // stray 0xA5 cannot swallow the real packets behind it.
        ++this->skipped_bytes_;
        this->drop_(1);
    }
}

}  // namespace esphome::tenways::protocol
