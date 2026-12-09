#include "kick/FrameReplay.h"

#include "chat/ChatMessageModel.h"
#include "chat/Message.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QModelIndex>
#include <QStringList>

namespace whisper::kick {

FrameReplayTally replayFrameFile(const QString &path, ReplaySource &sink)
{
    FrameReplayTally tally;

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return tally;
    }
    // A diagnostic corpus is a handful of text lines. Bound the read so an
    // accidentally passed huge file (or device path) is refused instead of
    // materialised — readAll + a UTF-16 copy of every line could exhaust
    // memory. +1 so an over-cap file is detected, not silently truncated.
    static constexpr qint64 kMaxFrameReplayBytes = 64 * 1024 * 1024;
    const QByteArray contents = file.read(kMaxFrameReplayBytes + 1);
    file.close();
    if (contents.size() > kMaxFrameReplayBytes) {
        return tally;
    }

    ChatMessageModel *model = sink.model();

    // 02-10 / WR-02: tally at INSERTION time. endInsertRows() emits
    // rowsInserted before trimToCap() evicts the oldest rows, so a corpus
    // larger than kMessageBufferCap cannot hide its early event rows.
    // &sink is the connection context, so the hook dies with the source.
    const QMetaObject::Connection tallyHook = QObject::connect(
        model, &QAbstractItemModel::rowsInserted, &sink,
        [model, &tally](const QModelIndex &, int first, int last) {
            for (int row = first; row <= last; ++row) {
                const QModelIndex index = model->index(row, 0);
                ++tally.insertedRows;
                const int kind =
                    model->data(index, ChatMessageModel::RowKindRole).toInt();
                if (kind == static_cast<int>(RowKind::Message)) {
                    ++tally.chatRows;
                } else if (kind == static_cast<int>(RowKind::Event)) {
                    ++tally.eventRows;
                    const int event =
                        model->data(index, ChatMessageModel::EventKindRole).toInt();
                    switch (static_cast<EventKind>(event)) {
                    case EventKind::Sub:
                        ++tally.subRows;
                        break;
                    case EventKind::GiftedSub:
                        ++tally.giftedSubRows;
                        break;
                    case EventKind::Host:
                        ++tally.hostRows;
                        break;
                    case EventKind::None:
                        break;
                    }
                }
            }
        });

    const QStringList lines = QString::fromUtf8(contents).split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty()) {
            continue;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(line.toUtf8());
        if (!doc.isObject()) {
            ++tally.badRecords;
            continue;
        }
        const QJsonObject record = doc.object();
        const QJsonValue dir = record.value(QStringLiteral("dir"));
        const QJsonValue frame = record.value(QStringLiteral("frame"));
        // T-02-29: validate the record shape before it crosses into the
        // dispatcher. A malformed line is counted and skipped, never fatal.
        if (!dir.isString() || !frame.isString()) {
            ++tally.badRecords;
            continue;
        }
        if (dir.toString() != QLatin1String("recv")) {
            ++tally.sendSkipped;
            continue;
        }
        sink.feedFrame(frame.toString());
        ++tally.recvFrames;
    }

    // 02-10 / IN-02: one synchronous flush through the model's SINGLE
    // existing insert path — no 50 ms wall-clock settle, no nested event
    // loop. The rowsInserted hook above tallies as endInsertRows emits.
    model->flushPendingNow();
    // The hook borrows the local tally — detach before it goes out of scope.
    QObject::disconnect(tallyHook);
    tally.settleProducedNoRows = (tally.recvFrames > 0 && tally.insertedRows == 0);
    return tally;
}

} // namespace whisper::kick
