.pragma library

// 261208-badge-hover: the ONE badge-label vocabulary. Chat rows, the user card
// and the detached user window all render badges from the same role, so the
// hover tooltip must say the same thing on every surface.
//
// The wire's own `text` is the channel-authored label and wins when it adds
// information ("Founder", "3 Months", a custom tier name). When it merely
// repeats the machine type ("subscriber", "og") the friendly name is used
// instead. A subscriber badge also carries its month count, which the tooltip
// appends unless the channel's label already names it. Nothing is invented: an
// unknown badge with no text falls back to its (de-underscored) type.
var TYPE_LABELS = {
    broadcaster: "Broadcaster",
    moderator: "Moderator",
    vip: "VIP",
    og: "OG",
    subscriber: "Subscriber",
    founder: "Founder",
    sub_gifter: "Gifted Subscriber",
    verified: "Verified",
    bot: "Bot",
    staff: "Kick Staff",
    sidekick: "Sidekick",
    artist: "Artist",
    follower: "Follower"
}

function label(badge) {
    if (badge === undefined || badge === null) {
        return ""
    }
    var type = badge.type === undefined || badge.type === null
        ? "" : String(badge.type).trim().toLowerCase()
    var text = badge.text === undefined || badge.text === null
        ? "" : String(badge.text).trim()
    var count = badge.count === undefined || badge.count === null
        ? 0 : Number(badge.count)

    // A numeric level is a level, never a bare number.
    if (type === "level" && /^[0-9]+$/.test(text)) {
        return "Level " + text
    }

    var base = text
    if (base.length === 0 || base.toLowerCase() === type) {
        base = TYPE_LABELS[type] !== undefined
            ? TYPE_LABELS[type]
            : type.replace(/_/g, " ")
    }

    if (type === "subscriber" && count > 0
            && base.indexOf(String(count)) === -1) {
        base += " · " + count + (count === 1 ? " month" : " months")
    }
    return base
}
