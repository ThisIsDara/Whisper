pragma Singleton
import QtQuick

// Whisper's canonical Midnight + Electric Cyan design contract. Components
// bind semantic Theme.* tokens; raw color and geometry literals do not belong
// outside this file. Legacy names remain as aliases for rollback safety.
QtObject {
    readonly property color transparent: "transparent"

    readonly property QtObject bg: QtObject {
        readonly property color canvas: "#090D14"
        readonly property color elevated: "#0F1621"
        readonly property color chrome: "#0C131D"
        readonly property color raised: "#151F2C"
        readonly property color elevatedHover: "#1A2634"
        readonly property color rowHover: "#111A25"
        readonly property color selected: "#122532"
        readonly property color field: "#080C12"
    }

    readonly property QtObject border: QtObject {
        readonly property color subtle: "#263242"
        readonly property color handleHover: "#3B4A5C"
        readonly property color control: "#5A6C82"
        readonly property color strong: "#030609"
    }

    readonly property QtObject text: QtObject {
        readonly property color primary: "#E6EDF5"
        readonly property color secondary: "#A7B5C6"
        readonly property color muted: "#7D8DA1"
        readonly property color disabled: "#66768B"
    }

    readonly property color accent: "#22D3EE"
    readonly property color accentHover: "#67E8F9"
    readonly property color accentPressed: "#06B6D4"
    // QML reserves identifiers beginning with `on` for signal handlers, so
    // the approved on-accent foreground color uses a valid equivalent name.
    readonly property color accentForeground: "#041016"
    readonly property color destructive: "#F36C7A"
    readonly property color destructiveHover: "#FF98A2"
    readonly property color statusReconnecting: "#F2B84B"

    // Owner amendment (2026-12-02): the shell recedes while the standalone
    // Settings window is open. The Settings window itself never dims; only the
    // main window's content area is washed with this near-black veil.
    readonly property color shellScrim: "#59030609"

    readonly property QtObject events: QtObject {
        readonly property color sub: Theme.accent
        readonly property color raid: "#A78BFA"
        readonly property color subTint: "#0B2028"
        readonly property color raidTint: "#1B1929"
    }

    // 05-19 (D5-11): the mention-row surface. A 2px accent bar at the row's
    // left edge plus a 6% accent tint over the row. Both values are DERIVED
    // from the one functional accent and the shared hairline ring — never a
    // second accent colour and never an ad-hoc size literal. The treatment is
    // painted as an overlay so the row's width/height metrics never move.
    readonly property QtObject mention: QtObject {
        readonly property color tint: Qt.alpha(Theme.accent, 0.06)
        readonly property int barWidth: Theme.geometry.focusRing
    }

    readonly property QtObject menu: QtObject {
        readonly property color fill: "#111A24"
        readonly property color border: Theme.border.strong // legacy alias
        readonly property color hoverFill: "#1A2634"
        readonly property color separator: Theme.border.subtle
        readonly property int rowHeight: Theme.control.height // legacy alias
        readonly property int separatorHeight: Theme.spacing.sm // legacy alias
        readonly property int textInset: Theme.spacing.md // legacy alias
        readonly property int accentBarWidth: Theme.geometry.focusRing // legacy alias
        readonly property int fontSize: Theme.font.labelSize // legacy alias
        readonly property int width: 208
    }

    readonly property QtObject scrollbar: QtObject {
        readonly property color track: "#00000000"
        readonly property color handle: Theme.border.control
        readonly property color handleHover: Theme.text.muted
        readonly property color handlePressed: Theme.text.secondary
        readonly property int thickness: Theme.spacing.sm
        readonly property real minHandleRatio: 0.08
    }

    readonly property QtObject spacing: QtObject {
        readonly property int xs: 4
        readonly property int sm: 8
        readonly property int md: 16
        readonly property int lg: 24
        readonly property int xl: 32
        readonly property int xxl: 48
        readonly property int xxxl: 64
    }

    // Segoe UI with exactly four sizes and two weights. Consolas is scoped to
    // chatroom-ID and source-provided devtools copy.
    readonly property QtObject font: QtObject {
        readonly property string family: "Segoe UI"

        readonly property int bodySize: 14
        readonly property int bodyWeight: Font.Normal
        readonly property real bodyLineHeight: 1.5

        readonly property int labelSize: 12
        readonly property int labelWeight: Font.Normal
        readonly property int labelStrongWeight: Font.DemiBold
        readonly property real labelLineHeight: 1.33

        readonly property string monoFamily: "Consolas"
        readonly property int monoSize: 12
        readonly property int monoWeight: Font.Normal
        readonly property real monoLineHeight: 1.33

        readonly property int headingSize: 18
        readonly property int headingWeight: Font.DemiBold
        readonly property real headingLineHeight: 1.2

        readonly property int displaySize: 24
        readonly property int displayWeight: Font.DemiBold
        readonly property real displayLineHeight: 1.2
    }

    readonly property QtObject radius: QtObject {
        readonly property int chrome: 0
        readonly property int square: 0
        readonly property int sharp: 0
        readonly property int control: 2
        readonly property int panel: 2
        readonly property int pill: 12
    }

    readonly property QtObject geometry: QtObject {
        readonly property int hairline: 1
        readonly property int focusRing: 2
        readonly property int chromeHeight: 40
        readonly property int tabStripHeight: 40
        readonly property int controlHeight: Theme.control.height // legacy alias
        readonly property int fieldHeight: Theme.field.height // legacy alias
        readonly property int userCardDefaultMaxHeight: 360
    }

    readonly property QtObject window: QtObject {
        readonly property int defaultWidth: 440
        readonly property int defaultHeight: 700
        readonly property int minimumWidth: 360
        readonly property int minimumHeight: 520
        readonly property int contentInset: Theme.spacing.md
    }

    readonly property QtObject windowControl: QtObject {
        readonly property int size: 32
    }

    readonly property QtObject control: QtObject {
        readonly property int height: 24
    }

    readonly property QtObject field: QtObject {
        readonly property int height: 32
    }

    readonly property QtObject composer: QtObject {
        readonly property int stripHeight: 88
        readonly property int contentHeight: 72
        readonly property int footerHeight: 16
    }

    readonly property QtObject resize: QtObject {
        readonly property int edge: 8
        readonly property int topEdge: 4
    }

    readonly property QtObject tab: QtObject {
        readonly property int height: 32
        readonly property int minWidth: 80
        readonly property int maxWidth: 160
        readonly property int trailingSlot: 28
        readonly property int addButtonWidth: 28
        // 05-15 (D5-01): the background-tab live mark diameter. One solid
        // accent dot between the connection dot and the slug — never larger,
        // never a second colour; the sanctioned ambiguity fallback is a 2px
        // accent bottom underline (Theme.geometry.focusRing), not a resize.
        readonly property int liveMarkSize: 5
    }

    readonly property QtObject badge: QtObject {
        readonly property int height: 16
    }

    readonly property QtObject stateDot: QtObject {
        readonly property int size: 8
    }

    readonly property QtObject emote: QtObject {
        readonly property int height: 28
    }

    readonly property QtObject badgeImage: QtObject {
        readonly property int size: 18
    }

    readonly property QtObject avatar: QtObject {
        readonly property int size: 40
    }

    readonly property QtObject popover: QtObject {
        readonly property int width: 280
    }

    readonly property QtObject picker: QtObject {
        readonly property int width: 336
        readonly property int height: 384
    }

    readonly property QtObject userCard: QtObject {
        readonly property int width: 240
    }

    readonly property QtObject settings: QtObject {
        readonly property int contentMaxWidth: 320
        readonly property int ruleWidth: 32
    }

    readonly property QtObject primaryButton: QtObject {
        readonly property int width: 128
    }

    // `switch` is a reserved ECMAScript keyword and cannot be a QML property
    // identifier. The approved 36/20/12 sizing contract uses this valid name.
    readonly property QtObject toggleSwitch: QtObject {
        readonly property int width: 36
        readonly property int height: 20
        readonly property int thumb: 12
    }
}
