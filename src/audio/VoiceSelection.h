#pragma once

#include <cstddef>
#include <optional>
#include <span>

namespace whisper::audio {

// WR-01: selection is deliberately independent of miniaudio and device state.
// The caller supplies a fresh snapshot of each voice's active flag; an active
// voice is never eligible for reuse, restart, or truncation.
[[nodiscard]] inline std::optional<std::size_t> selectInactiveVoice(
    std::span<const bool> activeFlags) noexcept
{
    for (std::size_t index = 0; index < activeFlags.size(); ++index) {
        if (!activeFlags[index]) {
            return index;
        }
    }
    return std::nullopt;
}

} // namespace whisper::audio
