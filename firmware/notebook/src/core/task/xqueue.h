// A fixed-size queue any task can push to and pop from. Push never blocks (a full queue
// refuses); pop can wait. Storage is inline, so a queue can be static.
#pragma once
#include <stdint.h>

#include "../hal/os.h"

namespace fy {

template <typename T, int N>
class XQueue {
public:
    bool push(const T &v) {
        {
            os::Lock g(m_);
            if (count_ == N) return false;
            items_[(head_ + count_) % N] = v;
            count_++;
            if (count_ > peak_) peak_ = count_;
        }
        ready_.give();
        return true;
    }

    bool tryPop(T &out) {
        os::Lock g(m_);
        if (!count_) return false;
        out = items_[head_];
        head_ = (head_ + 1) % N;
        count_--;
        return true;
    }

    // wait up to timeoutMs (os::FOREVER) for an item; false also when woken (wake) with none here
    bool pop(T &out, uint32_t timeoutMs) {
        if (tryPop(out)) return true;
        ready_.take(timeoutMs);
        return tryPop(out);
    }
    // a pop waiting now returns (the waiter has something else to look at)
    void wake() { ready_.give(); }

    int size() {
        os::Lock g(m_);
        return count_;
    }
    int peak() {
        os::Lock g(m_);
        return peak_;
    }
    static constexpr int capacity() { return N; }

private:
    os::Mutex m_;
    os::Signal ready_;
    T items_[N];
    int head_ = 0, count_ = 0, peak_ = 0;
};

}  // namespace fy
