#include "handshake.h"

#include <algorithm>
#include <cstring>

#include "protocol.h"

namespace esphome::tenways::protocol {

// A reply up to and including its value; the shorter Nordic UART one needs less.
static constexpr size_t REPLY_VALUE_END = 6 + HANDSHAKE_VALUE_LEN;

void Handshake::reset() {
    this->step_ = Step::IDLE;
    this->finish_();
}

// Forgets the secrets; the session has its own copy of what it needs.
void Handshake::finish_() {
    memset(this->app_random_, 0, sizeof(this->app_random_));
    memset(this->session_key_, 0, sizeof(this->session_key_));
    memset(this->buffer_, 0, sizeof(this->buffer_));
    this->len_ = 0;
}

size_t Handshake::start(const Framing &framing, const uint8_t (&app_random)[HANDSHAKE_VALUE_LEN], bool first_request,
                        uint32_t now, uint8_t *out) {
    this->framing_ = framing;
    this->first_request_ = first_request;
    memcpy(this->app_random_, app_random, sizeof(this->app_random_));
    this->len_ = 0;
    this->step_ = Step::WAIT_RANDOM;
    this->deadline_ = now + TIMEOUT_MS;
    if (framing.king_meter)
        return km::build_write(out, KEY_HANDSHAKE_RANDOM, app_random, sizeof(app_random), framing.crc_low_first);
    return build_write(out, KEY_HANDSHAKE_RANDOM, app_random, sizeof(app_random));
}

size_t Handshake::iv_request(uint8_t *out) const {
    static const uint8_t KEYS[] = {KEY_HANDSHAKE_IV};
    if (this->framing_.king_meter)
        return km::build_read(out, KEYS, sizeof(KEYS), this->framing_.crc_low_first);
    return build_request(out, KEYS, sizeof(KEYS));
}

const uint8_t *Handshake::value_at_(size_t pos) const {
    const uint8_t *data = this->buffer_ + pos;
    const size_t len = this->len_ - pos;
    const bool random = this->step_ == Step::WAIT_RANDOM;
    const uint8_t key = random ? KEY_HANDSHAKE_RANDOM : KEY_HANDSHAKE_IV;
    if (this->framing_.king_meter)
        return km_handshake_value(data, len, random ? km::TYPE_WRITE : km::TYPE_READ, key);
    return nus_handshake_value(data, len, random ? FRAME_WRITE : FRAME_START, key);
}

// The value does not wait for the CRC behind it: no capture shows its byte
// order, and a damaged value only makes the packets after it undecryptable.
bool Handshake::find_value_(const uint8_t *data, size_t len, uint8_t (&value)[HANDSHAKE_VALUE_LEN]) {
    while (len > 0) {
        const size_t taken = std::min(len, sizeof(this->buffer_) - this->len_);
        memcpy(this->buffer_ + this->len_, data, taken);
        this->len_ += taken;
        data += taken;
        len -= taken;
        for (size_t pos = 0; pos < this->len_; pos++) {
            const uint8_t *found = this->value_at_(pos);
            if (found == nullptr)
                continue;
            memcpy(value, found, sizeof(value));
            this->len_ = 0;
            return true;
        }
        // Keep what can still be the start of a reply.
        const size_t keep = std::min(this->len_, REPLY_VALUE_END - 1);
        memmove(this->buffer_, this->buffer_ + this->len_ - keep, keep);
        this->len_ = keep;
    }
    return false;
}

Handshake::Event Handshake::handle(const uint8_t *data, size_t len, uint32_t now, Session &session) {
    uint8_t value[HANDSHAKE_VALUE_LEN];
    if (!this->waiting() || !this->find_value_(data, len, value))
        return Event::NONE;
    if (this->step_ == Step::WAIT_RANDOM) {
        if (!derive_session_key(this->app_random_, value, this->session_key_)) {
            this->step_ = Step::DONE;
            this->finish_();
            return Event::FAILED;
        }
        this->step_ = Step::WAIT_IV;
        this->deadline_ = now + TIMEOUT_MS;
        return Event::IV_NEEDED;
    }
    session.start(this->session_key_, value);
    this->step_ = Step::DONE;
    this->finish_();
    return Event::ESTABLISHED;
}

bool Handshake::handle_error() {
    // With earlier requests on their way, the error can be about one of those:
    // then only the timeout ends the handshake.
    if (this->step_ != Step::WAIT_RANDOM || !this->first_request_)
        return false;
    this->step_ = Step::DONE;
    this->finish_();
    return true;
}

bool Handshake::check_timeout(uint32_t now) {
    if (!this->waiting() || (int32_t) (now - this->deadline_) < 0)
        return false;
    this->step_ = Step::DONE;
    this->finish_();
    return true;
}

}  // namespace esphome::tenways::protocol
