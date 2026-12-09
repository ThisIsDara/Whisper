#pragma once

#include <QJsonValue>
#include <QString>

#include <cmath>
#include <optional>

namespace whisper {

// One lenient-but-safe number-or-string integer reader for untrusted JSON.
//
// Kick's wire mixes numbers and strings for the same field, so callers accept
// both. The previous per-file static_cast<qint64>(double) helpers had no
// validity gate: a hostile 1e300 (representable as a double) is undefined
// behaviour when cast, and 1.5 silently truncated to an id. This helper keeps
// the leniency but refuses anything that is not a finite, integral, exactly
// representable integer (|value| <= 2^53).
//
// Range policy (positive-only, zero-allowed, upper bound) stays with the
// caller: this only guarantees the conversion itself is safe.
[[nodiscard]] inline std::optional<qint64> jsonInteger(const QJsonValue &value)
{
    constexpr double kMaxExactJsonInteger = 9007199254740992.0; // 2^53
    if (value.isDouble()) {
        const double number = value.toDouble();
        if (!std::isfinite(number) || std::floor(number) != number
            || std::abs(number) > kMaxExactJsonInteger) {
            return std::nullopt;
        }
        return static_cast<qint64>(number);
    }
    if (value.isString()) {
        bool ok = false;
        const qint64 parsed = value.toString().toLongLong(&ok);
        if (ok) {
            return parsed;
        }
    }
    return std::nullopt;
}

} // namespace whisper
