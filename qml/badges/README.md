# Kick chat badge artwork

These SVG files are the literal badge artwork used by Kick's public web client.
They were extracted from the production frontend bundle served by
`https://assets.kick.com/` on 2026-11-24 so Whisper can render the same role
badges instead of printing their labels as text.

Mapping:

| File | Kick badge type |
|------|-----------------|
| `broadcaster.svg` | `broadcaster` (the web client's `HostBadge` artwork) |
| `moderator.svg` | `moderator` |
| `vip.svg` | `vip` |
| `og.svg` | `og` |
| `subscriber.svg` | `subscriber` (default star; channel-custom subscriber art is not carried by the chat frame) |
| `founder.svg` | `founder` |
| `sub_gifter.svg` | `sub_gifter` |
| `verified.svg` | `verified` |
| `bot.svg` | `bot` |
| `staff.svg` | `staff` |
| `sidekick.svg` | `sidekick` |

The artwork belongs to Kick. It is bundled here only to display Kick's badges
inside a Kick chat client. `badges_v2` entries continue to use their wire-provided
`image_url` on `ext.cdn.kick.com`; these local files are the fallback for legacy
role badges, whose frame entries carry only `{type, text, count?}`.
