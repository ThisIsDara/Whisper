#include "chat/Channel.h"

#include <QCoreApplication>
#include <QThread>

namespace whisper {

Channel::Channel(QObject *parent)
    : QObject(parent)
{
}

void Channel::append(std::shared_ptr<const Message> message)
{
    assertGuiThread();
    if (!message) {
        return;
    }

    // 02-04: index EVERY appended row by wire id — live and history rows
    // share one identity space (plan 03 put messageId on both
    // factories), so a reply resolves a parent of either provenance from
    // the same O(1) map.
    if (const std::optional<QString> &id = message->messageId(); id.has_value()) {
        byId_.insert(*id, message);
    }

    rows_.push_back(message);
    if ((int)rows_.size() > kMessageBufferCap) {
        // Prune at the SAME eviction point (T-02-19): the index can never
        // outlive the ring window or outgrow the cap. Erase only when the
        // evicted row is the one still indexed — a duplicate id (a
        // malformed feed echo) must not unindex the live row now holding
        // it. The evicted handle is copied out before pop_front.
        const std::shared_ptr<const Message> evicted = rows_.front();
        if (const std::optional<QString> &id = evicted->messageId(); id.has_value()) {
            const auto indexed = byId_.constFind(*id);
            if (indexed != byId_.constEnd() && indexed.value().get() == evicted.get()) {
                byId_.erase(indexed);
            }
        }
        rows_.pop_front();
    }
    Q_EMIT messageAppended(std::move(message));
}

void Channel::clear()
{
    assertGuiThread();
    if (rows_.empty()) {
        return;
    }
    rows_.clear();
    byId_.clear(); // the index dies with the ring (02-04) — no stale ids
    Q_EMIT messagesCleared();
}

int Channel::size() const
{
    return (int)rows_.size();
}

std::shared_ptr<const Message> Channel::at(int index) const
{
    return rows_.at((size_t)index);
}

std::shared_ptr<const Message> Channel::lookup(const QString &messageId) const
{
    assertGuiThread();
    if (messageId.isEmpty()) {
        return {}; // a row without an id can never be a parent by id
    }
    return byId_.value(messageId);
}

void Channel::assertGuiThread() const
{
    Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
}

} // namespace whisper
