#pragma once

#include "chat/Message.h"

#include <QHash>
#include <QObject>

#include <deque>
#include <memory>

namespace whisper {

// Fixed-capacity chat history ring (Boost is rejected by the locked stack).
// The cap is shared with ChatMessageModel so memory stays bounded no matter
// the input rate (T-01-06).
class Channel : public QObject
{
    Q_OBJECT
public:
    explicit Channel(QObject *parent = nullptr);

    // Appends; evicts the oldest row when capacity is exceeded.
    void append(std::shared_ptr<const Message> message);

    void clear();

    int size() const;
    std::shared_ptr<const Message> at(int index) const;

    // 02-04: O(1) reply-parent lookup. Every appended row (live AND
    // history alike) is indexed by its wire id; the index prunes at the
    // ring's eviction point (T-02-19: bounded by the shared cap) and
    // clears with the ring. The Message itself is the value — never a
    // row index, which eviction would silently invalidate. An empty or
    // absent id is a miss by contract (nullptr).
    [[nodiscard]] std::shared_ptr<const Message> lookup(const QString &messageId) const;

signals:
    void messageAppended(std::shared_ptr<const Message> message);
    void messagesCleared();

private:
    void assertGuiThread() const;

    std::deque<std::shared_ptr<const Message>> rows_;
    // wire id → row (02-04). The shared_ptr value keeps an indexed parent
    // alive exactly as long as the ring window holds it — pointer
    // identity, never a shifting row index.
    QHash<QString, std::shared_ptr<const Message>> byId_;
};

} // namespace whisper
