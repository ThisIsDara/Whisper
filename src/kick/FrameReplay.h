#pragma once

// The offline replay seam (02-08 gap closure). A captured RawFrameLog JSONL
// corpus is fed through KickChatSource::handleLine — the SAME protected
// dispatch the live transport calls — so no socket opens and no second
// event classifier exists. ReplaySource only widens that one seam.

#include "kick/KickChatSource.h"

#include <QString>

namespace whisper::kick {

// A KickChatSource whose single live-frame entry point is reachable offline.
// No behavior is overridden — feedFrame IS handleLine.
class ReplaySource : public KickChatSource
{
public:
    using KickChatSource::KickChatSource;

    void feedFrame(const QString &line) { handleLine(line); }
};

// The row tally for one replay run. Read it BEFORE stop(): stop() clears the
// model. One fresh sink per file is the contract.
struct FrameReplayTally {
    int recvFrames = 0;
    int sendSkipped = 0;
    int badRecords = 0;
    int chatRows = 0;
    int eventRows = 0;
    int subRows = 0;
    int giftedSubRows = 0;
    int hostRows = 0;
    // 02-10 / WR-02: rows observed at INSERTION time, before trimToCap()
    // evicts the oldest rows. Only this counts rows the post-hoc walk loses.
    int insertedRows = 0;
    // 02-10 / IN-02: recv frames were fed but NOT ONE row was inserted — a
    // genuinely empty settle, distinct from a dry window's exit 5.
    bool settleProducedNoRows = false;
};

// Reads a RawFrameLog JSONL file, feeds every dir=recv record's `frame`
// string into sink, then flushes the model SYNCHRONOUSLY (no wall-clock
// settle). Rows are tallied at INSERTION time via QAbstractItemModel's
// rowsInserted signal — emitted by endInsertRows() BEFORE trimToCap(), so
// rows evicted by the 1000-row cap are still counted. Never parses event
// names or payloads here — classification stays in kick/'s production
// dispatch. Caller owns sink.stop() and must read the tally first.
FrameReplayTally replayFrameFile(const QString &path, ReplaySource &sink);

} // namespace whisper::kick
