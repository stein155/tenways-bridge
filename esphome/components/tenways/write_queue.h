#pragma once

// Frames waiting to be written to the display, spaced like the write queue of
// the Tenways app.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace esphome::tenways {

class WriteQueue {
 public:
    static constexpr size_t MAX_FRAME_LEN = 64;
    static constexpr size_t SIZE = 8;
    static constexpr uint32_t SPACING_MS = 150;

    struct Frame {
        uint8_t data[MAX_FRAME_LEN];
        uint8_t len;
        bool with_response;
    };

    // Returns false when the frame is too long or the queue is full.
    bool push(const uint8_t *data, size_t len, bool with_response) {
        if (len > MAX_FRAME_LEN || this->count_ == SIZE)
            return false;
        Frame &frame = this->frames_[(this->head_ + this->count_) % SIZE];
        memcpy(frame.data, data, len);
        frame.len = (uint8_t) len;
        frame.with_response = with_response;
        ++this->count_;
        return true;
    }

    // Takes the next frame once the previous one is SPACING_MS ago, or returns
    // nullptr. The frame stays valid until the next push().
    Frame *pop(uint32_t now) {
        if (this->count_ == 0 || now - this->last_pop_ms_ < SPACING_MS)
            return nullptr;
        Frame *frame = &this->frames_[this->head_];
        this->head_ = (this->head_ + 1) % SIZE;
        --this->count_;
        this->last_pop_ms_ = now;
        return frame;
    }

    void clear() { this->count_ = 0; }

 private:
    Frame frames_[SIZE]{};
    uint8_t head_{0};
    uint8_t count_{0};
    uint32_t last_pop_ms_{0};
};

}  // namespace esphome::tenways
