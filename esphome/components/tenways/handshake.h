#pragma once

// The key exchange that starts an encrypted session (see crypto.h): the bridge
// writes 16 random bytes and gets the display's own, then reads the IV.

#include <cstddef>
#include <cstdint>

#include "crypto.h"

namespace esphome::tenways::protocol {

class Handshake {
 public:
    // Largest request it builds.
    static constexpr size_t MAX_REQUEST_LEN = HANDSHAKE_VALUE_LEN + 9;
    static constexpr uint32_t TIMEOUT_MS = 2000;

    // How the display's transport frames the requests.
    struct Framing {
        bool king_meter;
        bool crc_low_first;  // King Meter only
    };

    enum class Event : uint8_t {
        NONE,         // not a handshake reply
        IV_NEEDED,    // got the display's random; send iv_request() next
        ESTABLISHED,  // the session is active
        FAILED,       // gave up; continue unencrypted
    };

    void reset();
    // Starts the exchange and writes its first request to out, which must hold
    // MAX_REQUEST_LEN bytes; returns the length. first_request tells that the
    // display got no other request on this connection.
    size_t start(const Framing &framing, const uint8_t (&app_random)[HANDSHAKE_VALUE_LEN], bool first_request,
                 uint32_t now, uint8_t *out);
    size_t iv_request(uint8_t *out) const;

    // Takes a notification while waiting for a reply, which may be split over
    // several notifications.
    Event handle(const uint8_t *data, size_t len, uint32_t now, Session &session);
    // The display reported an error. True when that rejects the handshake.
    bool handle_error();
    // True once when the display did not reply in time.
    bool check_timeout(uint32_t now);

    // One attempt per connection.
    bool tried() const { return this->step_ != Step::IDLE; }
    bool waiting() const { return this->step_ == Step::WAIT_RANDOM || this->step_ == Step::WAIT_IV; }

 private:
    enum class Step : uint8_t { IDLE, WAIT_RANDOM, WAIT_IV, DONE };

    bool find_value_(const uint8_t *data, size_t len, uint8_t (&value)[HANDSHAKE_VALUE_LEN]);
    const uint8_t *value_at_(size_t pos) const;
    void finish_();

    Step step_{Step::IDLE};
    Framing framing_{};
    bool first_request_{false};
    uint32_t deadline_{0};
    uint8_t app_random_[HANDSHAKE_VALUE_LEN]{};
    uint8_t session_key_[32]{};
    // The end of what the display sent while waiting.
    uint8_t buffer_[64]{};
    size_t len_{0};
};

}  // namespace esphome::tenways::protocol
