#pragma once

#include <QtGlobal>

#include <algorithm>
#include <chrono>

namespace whisper::backoff {

// Kick-agnostic reconnect constants. Time-capped, not step-capped: the
// progression is 1s, 2s, 4s, 8s, 16s, 30s, 30s, ... (chatterino's shape with
// the step cap replaced by a TIME cap per PATTERNS adaptation note).
inline constexpr qint64 BackoffBaseMs = 1000;
inline constexpr qint64 BackoffCapMs = 30000;

} // namespace whisper::backoff

namespace whisper {

class ExponentialBackoff
{
public:
    explicit ExponentialBackoff(
        std::chrono::milliseconds start = std::chrono::milliseconds(backoff::BackoffBaseMs))
        : startMs_(start.count())
    {
    }

    // Returns the current step and advances, capping by TIME (BackoffCapMs).
    std::chrono::milliseconds next()
    {
        // Clamp the shift so long-running reconnect loops can never overflow.
        const int shift = std::min(step_, 21);
        qint64 ms = startMs_ << (shift - 1);
        if (ms > backoff::BackoffCapMs) {
            ms = backoff::BackoffCapMs;
        }
        ++step_;
        return std::chrono::milliseconds(ms);
    }

    // Called on success — the next failure starts the progression over.
    void reset()
    {
        step_ = 1;
    }

private:
    qint64 startMs_;
    int step_ = 1;
};

} // namespace whisper
