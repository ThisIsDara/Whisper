cmake_minimum_required(VERSION 3.22)

project(Whisper VERSION 0.5.11 LANGUAGES CXX C)

# Windows executable icon: a multi-size ICO compiled into the binary so
# Explorer, the taskbar and shortcuts show it. The source PNG is embedded
# separately for the runtime window icon (see the app_icon resource below).
#
# windres is invoked directly (not through CMake's default RC rule) because that
# rule passes quoted -I include paths, which MinGW's rc preprocessor mis-splits
# whenever the source tree path contains a space. Copying both inputs into the
# build dir and compiling with relative names sidesteps the problem entirely.
set(WHISPER_WINDOWS_RESOURCE)
if(WIN32)
    enable_language(RC)
    configure_file(resources/win/whisper.ico
                   "${CMAKE_CURRENT_BINARY_DIR}/whisper.ico" COPYONLY)
    configure_file(resources/win/whisper.rc
                   "${CMAKE_CURRENT_BINARY_DIR}/whisper-app-icon.rc" COPYONLY)
    set(WHISPER_WINDOWS_RESOURCE "${CMAKE_CURRENT_BINARY_DIR}/whisper-app-icon.rc.obj")
    add_custom_command(
        OUTPUT "${WHISPER_WINDOWS_RESOURCE}"
        COMMAND "${CMAKE_RC_COMPILER}" -O coff
                whisper-app-icon.rc whisper-app-icon.rc.obj
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
        DEPENDS
            resources/win/whisper.ico
            resources/win/whisper.rc
        VERBATIM
    )
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The kit (MSVC or MinGW) is selected via CMAKE_PREFIX_PATH in CMakePresets.json.
# WebSockets is linked now even though the transport lands in plan 03 — this very
# configure proves the Task-1 Qt WebSockets module install.
find_package(Qt6 6.12 REQUIRED COMPONENTS Quick QuickControls2 WebSockets Network Test Svg)

qt_standard_project_setup(REQUIRES 6.5)

# Registering CTest at the top level (not inside the test guard) lets an
# app-only configure still answer `ctest` with "no tests" instead of failing.
enable_testing()

# --- 05-05 (MENT-01, D5-14): vendored mention-chime audio backend -------
# miniaudio 0.11.26 (tag 877ea4a7c2601c7b0f2a44e83dfac42e6470fea6), copied
# byte-for-byte from upstream. No package manager, no Qt Multimedia, no FFmpeg
# codec DLLs: the header dynamically loads the Windows audio DLLs itself.
# Compiled once into a static library and linked into every executable that
# compiles MentionChime.
add_library(whisper_miniaudio STATIC
    extern/miniaudio/miniaudio.c
)
target_include_directories(whisper_miniaudio PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/miniaudio
)
target_compile_options(whisper_miniaudio PRIVATE
    "-fmacro-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=Whisper"
    "-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=Whisper"
)
set_target_properties(whisper_miniaudio PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
)

# Literal Kick role-badge artwork. The chat wire's legacy badges carry only a
# type/text pair; badges_v2 carries image_url. These local SVGs fill the legacy
# gap so QML can render the real badge instead of printing "Broadcaster"/"VIP".
set(WHISPER_BADGE_ASSETS
    qml/badges/broadcaster.svg
    qml/badges/moderator.svg
    qml/badges/vip.svg
    qml/badges/og.svg
    qml/badges/subscriber.svg
    qml/badges/founder.svg
    qml/badges/sub_gifter.svg
    qml/badges/verified.svg
    qml/badges/bot.svg
    qml/badges/staff.svg
    qml/badges/sidekick.svg
)

# 2026-12-07: Kick's built-in Global/Emojis emotes, bundled as a manifest plus
# one downscaled still per emote so the picker is populated on first launch and
# never re-downloads a default. Regenerate with tools/kick-defaults/generate.py.
file(GLOB WHISPER_KICK_EMOTE_STILLS CONFIGURE_DEPENDS
    RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}
    resources/kick-emotes/*.webp
)
set(WHISPER_KICK_EMOTE_ASSETS
    resources/kick-emotes/kick-emotes.json
    ${WHISPER_KICK_EMOTE_STILLS}
)

# Generate qmldir files for every directory that contains .qml files, so all
# module files (including qml/Theme/Theme.qml) resolve via implicit imports.
qt_policy(SET QTP0004 NEW)

# --- Kick OAuth build credentials (04-01) --------------------------------
# The client id/secret are NEVER committed. Each cache var defaults from the
# matching environment variable when it was not passed on the command line;
# a human's local override may live in the gitignored
# cmake/local-credentials.cmake and is included if present. Empty values are
# legal: the app compiles and beginLogin() answers "not configured".
set(WHISPER_KICK_CLIENT_ID "$ENV{WHISPER_KICK_CLIENT_ID}" CACHE STRING
    "Kick OAuth client id (never commit a value)")
set(WHISPER_KICK_CLIENT_SECRET "$ENV{WHISPER_KICK_CLIENT_SECRET}" CACHE STRING
    "Kick OAuth client secret (never commit a value)")
# The optional self-hosted OAuth relay. Non-empty selects proxy mode: every
# sign-in step talks to this base URL and the client carries no Kick id/secret.
# Empty selects the local/direct flow (a developer build with its own app).
set(WHISPER_PROXY_URL "$ENV{WHISPER_PROXY_URL}" CACHE STRING
    "Self-hosted OAuth relay base URL (empty = direct Kick, local dev)")
# Release builds blank both credentials and skip the gitignored local override,
# so the shipped executable can never carry a Kick id or secret.
option(WHISPER_DISABLE_LOCAL_CREDENTIALS
    "Ignore cmake/local-credentials.cmake (release builds)" OFF)
if(NOT WHISPER_DISABLE_LOCAL_CREDENTIALS)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/cmake/local-credentials.cmake)
        include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/local-credentials.cmake)
    endif()
endif()
configure_file(src/kick/KickCredentials.h.in
               ${CMAKE_CURRENT_BINARY_DIR}/generated/KickCredentials.h @ONLY)
configure_file(src/app/BuildVersion.h.in
               ${CMAKE_CURRENT_BINARY_DIR}/generated/BuildVersion.h @ONLY)

qt_add_executable(Whisper WIN32
    src/main.cpp
    src/app/BuildVersion.h.in
    # The validated, atomic protocol-freeze fixture boundary (04-12).
    src/diagnostics/FixtureWriter.h
    src/diagnostics/FixtureWriter.cpp
    src/app/Application.h
    src/app/Application.cpp
    # 05-34 (POLH-02 / WR-11): the pure exact-three soak registry rule.
    src/app/SoakRegistry.h
    # 05-03 (POLH-02): the one typed settings façade, owned by Application.
    src/app/AppSettings.h
    src/app/AppSettings.cpp
    # 261209-bs8: the in-app updater (GitHub releases -> verified setup install).
    src/app/UpdateController.h
    src/app/UpdateController.cpp
    # 05-09 (POLH-02): the global SOCKS5 policy core and the neutral probe
    # contract Plan 10's KickRest adapter returns.
    src/kick/ProxyProbeOutcome.h
    src/app/ProxyController.h
    src/app/ProxyController.cpp
    # 05-22 (POLH-02 / D5-25): the one app-tier flush of every proxy-routed
    # pool (catalog, image provider, identity client, per-tab REST/write).
    src/app/ProxyCacheInvalidator.h
    src/app/ProxyCacheInvalidator.cpp
    # 05-05 (MENT-01): the mention chime — miniaudio decoder/engine, bundled
    # WAV default, validated custom-sound transaction, bundled fallback.
    src/audio/MentionChime.h
    src/audio/MentionChime.cpp
    # The multi-channel tab registry (02-01): one ChatSource per open tab.
    src/app/TabListModel.h
    src/app/TabListModel.cpp
    src/chat/ChatSource.h
    src/chat/Message.h
    src/chat/Channel.h
    src/chat/Channel.cpp
    src/chat/ChatMessageModel.h
    src/chat/ChatMessageModel.cpp
    # 04-02: the ONE definition of the 500-grapheme / 2048-byte caps.
    src/chat/MessageLimits.h
    # 03-01: the one native emote image pipeline (provider + bounded cache).
    src/emotes/EmoteImageProvider.h
    src/emotes/EmoteImageProvider.cpp
    # 03-03: the 7TV catalog seam + channel/global name index. Listed so
    # AUTOMOC processes EmoteCatalog.h's Q_OBJECT.
    src/emotes/EmoteCatalog.h
    src/emotes/EmoteCatalog.cpp
    src/emotes/EmoteRepository.h
    src/emotes/EmoteRepository.cpp
    # 03-04 Task 1: the picker row model (Q_OBJECT → AUTOMOC).
    src/emotes/EmotePickerModel.h
    src/emotes/EmotePickerModel.cpp
    # 2026-12-07: the bundled Kick Global/Emojis defaults (manifest loader).
    src/emotes/KickEmoteDefaults.h
    src/emotes/KickEmoteDefaults.cpp
    src/mock/MockChatSource.h
    src/mock/MockChatSource.cpp
    src/util/ExponentialBackoff.h
    src/util/ResponseSize.h
    # The full live read path as of 01-03: the transport + sink from Task 1,
    # the real ChatSource from Task 2 (the seam swap that replaces the mock
    # as the app's default source).
    src/kick/KickTypes.h
    src/kick/KickRest.h
    src/kick/KickRest.cpp
    # 04-02: the authenticated write seam (POST /public/v1/chat + the freeze
    # captures). Endpoint strings live here, never outside src/kick/.
    src/kick/KickWrite.h
    src/kick/KickWrite.cpp
    # 04-01: the identity seam — pure PKCE/URL/body/parse helpers, the one
    # authenticated OAuth client, and the loopback receiver. The generated
    # credential header's template is listed so the IDE sees it.
    src/kick/KickCredentials.h.in
    src/kick/KickAuth.h
    src/kick/KickAuth.cpp
    src/kick/KickAuthClient.h
    src/kick/KickAuthClient.cpp
    src/kick/LoopbackServer.h
    src/kick/LoopbackServer.cpp
    src/auth/TokenStore.h
    src/auth/TokenStore.cpp
    # 05-17 (POLH-02): the one base64/DPAPI secret helper AppSettings' proxy
    # password uses (same two free functions as TokenStore).
    src/auth/SecretBlob.h
    # The parser was tests-only through 01-02; the live source's message
    # path needs it in the app now.
    src/kick/KickMessageParser.h
    src/kick/KickMessageParser.cpp
    # The history page parser (02-03): the verified /messages body to
    # typed rows plus the optional pin.
    src/kick/KickHistoryParser.h
    src/kick/KickHistoryParser.cpp
    src/kick/ws/Transport.h
    src/kick/ws/CentrifugoTransport.h
    src/kick/ws/CentrifugoTransport.cpp
    src/kick/RawFrameLog.h
    src/kick/RawFrameLog.cpp
    src/kick/KickChatSource.h
    src/kick/KickChatSource.cpp
    # 02-08: the offline replay seam — captured frames drive the production
    # handleLine dispatch with no socket and no second parser.
    src/kick/FrameReplay.h
    src/kick/FrameReplay.cpp
    ${WHISPER_WINDOWS_RESOURCE}
)

# Theme.qml is a design-token singleton; the pragma must also exist in the file.
set_source_files_properties(qml/Theme/Theme.qml PROPERTIES
    QT_QML_SINGLETON_TYPE TRUE
)

# ThemeController is the module's registered C++ singleton (QML_ELEMENT/QML_SINGLETON).
qt_add_qml_module(Whisper
    URI Whisper
    VERSION 1.0
    SOURCES
        src/ui/ThemeController.h
        src/ui/ThemeController.cpp
        # 03-01: the ONE shared ~20 ms animation tick, a QML singleton so
        # every emote delegate binds the same frame (no per-delegate Timer).
        src/emotes/AnimationClock.h
        src/emotes/AnimationClock.cpp
        # 03.3: the inline emote painter. Draws decoded frames from the frame
        # store (no per-frame image:// request, so no flicker).
        src/emotes/EmoteItem.h
        src/emotes/EmoteItem.cpp
        # 04-01: the identity QML singleton (QML_ELEMENT/QML_SINGLETON).
        src/auth/AuthController.h
        src/auth/AuthController.cpp
        # 04-02: the compose-limit singleton the composer's counter reads.
        src/chat/ComposeLimits.h
        src/chat/ComposeLimits.cpp
    QML_FILES
        qml/Main.qml
        qml/UpdateBar.qml
        qml/WindowChrome.qml
        qml/WindowResizeZones.qml
        qml/AppToolTip.qml
        qml/EmoteHoverPreview.qml
        qml/BadgeHoverPreview.qml
        qml/UserWindow.qml
        qml/SettingsPage.qml
    qml/SettingsWindow.qml
        qml/OverlayScrollBar.qml
        qml/TabBar.qml
        qml/TabHeader.qml
        qml/ChatView.qml
        qml/PinnedBanner.qml
        qml/AnchorPill.qml
        qml/MessageDelegate.qml
        qml/EventRow.qml
        qml/SystemRow.qml
        qml/EmotePicker.qml
        qml/ChatComposer.qml
        qml/AuthButton.qml
        qml/UserCard.qml
        # 04-05: the message context menu (MODR-03).
        qml/MessageContextMenu.qml
        qml/Theme/Theme.qml
        # 261208-badge-hover: the one badge-label script, shared by chat, the
        # card and the detached window (must live inside the module's qrc).
        qml/BadgeLabels.js
)

qt_add_resources(Whisper "badge_assets"
    PREFIX "/badges"
    BASE "qml/badges"
    FILES ${WHISPER_BADGE_ASSETS}
)

# 05-05: the bundled mention chime. Registered as a Qt resource so playback
# works from any working directory (and from the portable zip).
qt_add_resources(Whisper "mention_sound"
    PREFIX "/sounds"
    BASE "resources/sounds"
    FILES resources/sounds/mention.wav
)

# 2026-12-07: the bundled Kick defaults (manifest + one still per emote).
qt_add_resources(Whisper "kick_default_assets"
    PREFIX "/kick-emotes"
    BASE "resources/kick-emotes"
    FILES ${WHISPER_KICK_EMOTE_ASSETS}
)

# The application icon used for the runtime window and taskbar. The same artwork
# is embedded as a Windows icon resource above.
qt_add_resources(Whisper "app_icon"
    PREFIX "/"
    BASE "resources"
    FILES resources/whisper.png
)

target_link_libraries(Whisper PRIVATE
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::WebSockets
    Qt6::Network
    # Literal Kick role badges are bundled SVGs.
    Qt6::Svg
    # 03-01: QImageReader / QImage decode in the emote provider.
    Qt6::Gui
    # 05-05: the vendored miniaudio implementation, linked once.
    whisper_miniaudio
)

# MinGW's linker otherwise embeds the current wall-clock timestamp in the PE
# header. The release build also supplies SOURCE_DATE_EPOCH, but this flag makes
# the executable independent of linker timestamp insertion by construction.
if(MINGW)
    target_link_options(Whisper PRIVATE "-Wl,--no-insert-timestamp")
endif()

# The generated QML type registration includes QML_ELEMENT headers by
# basename (<ThemeController.h>), so the header's own directory must be on
# the include path.
target_include_directories(Whisper PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ui
    # 03-01: generated QML registration includes QML_ELEMENT headers by
    # basename (<AnimationClock.h>), so its directory must be on the path.
    ${CMAKE_CURRENT_SOURCE_DIR}/src/emotes
    # 04-01: same rule for the identity singleton (<AuthController.h>).
    ${CMAKE_CURRENT_SOURCE_DIR}/src/auth
    # 04-02: and for the compose-limit singleton (<ComposeLimits.h>).
    ${CMAKE_CURRENT_SOURCE_DIR}/src/chat
    # 04-01 / 05-11: generated KickCredentials.h and BuildVersion.h are reached
    # only through this build-tree include dir — no credential or duplicate
    # release-version literal lands in a tracked source file.
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)

# 04-01: DPAPI (CryptProtectData/CryptUnprotectData) — the Windows SDK's
# crypt32 is the only new link dependency in this plan.
if(WIN32)
    target_link_libraries(Whisper PRIVATE crypt32)
endif()

# The test sources are not part of the public source drop, so the test
# executables are optional here: -DWHISPER_BUILD_TESTS=OFF configures an
# app-only build from a tree that carries no tests at all.
option(WHISPER_BUILD_TESTS "Build the test executables and register ctest" ON)
# A tree without test sources (the public source drop) simply has no tests to
# build: configuring must still succeed with the default cache value.
if(WHISPER_BUILD_TESTS AND NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/tests/main.cpp)
    message(STATUS "Test sources are absent; configuring app-only (WHISPER_BUILD_TESTS=OFF)")
    set(WHISPER_BUILD_TESTS OFF)
endif()

if(WHISPER_BUILD_TESTS)

# 02-05 Task 1 (RESEARCH A6): the QML behaviour suite. Qt Quick Test links
# ONLY into the test executable below — never the shipping target
# (PATTERNS No-Analog row) — so the component enters a test-scoped
# find_package: an app-only or public build never needs QuickTest installed.
find_package(Qt6 6.12 REQUIRED COMPONENTS QuickTest)

add_executable(whisper_tests
    src/tests/main.cpp
    # The shared in-memory validated, atomic fixture writer (04-12).
    src/diagnostics/FixtureWriter.h
    src/diagnostics/FixtureWriter.cpp
    src/tests/TestChatDomain.h
    src/tests/TestChatDomain.cpp
    # 03-01 Task 2: the offline emote decode/cache fixture suite.
    src/tests/TestEmotes.h
    src/tests/TestEmotes.cpp
    # 03-04 Task 1: the picker-model fixtures.
    src/tests/TestEmotePicker.h
    src/tests/TestEmotePicker.cpp
    src/emotes/EmotePickerModel.h
    src/emotes/EmotePickerModel.cpp
    # The decoder seam under test — compiled into the test target directly.
    src/emotes/EmoteImageProvider.h
    src/emotes/EmoteImageProvider.cpp
    # 03.3: the inline emote painter and its frame-store seam (compile coverage;
    # the QML suite is where it renders).
    src/emotes/EmoteItem.h
    src/emotes/EmoteItem.cpp
    # The shared clock whose frame value the fixture drives through frameAt.
    src/emotes/AnimationClock.h
    src/emotes/AnimationClock.cpp
    # 03-03 Task 1: the catalog seam the offline fixtures exercise directly.
    src/emotes/EmoteCatalog.h
    src/emotes/EmoteCatalog.cpp
    src/emotes/EmoteRepository.h
    src/emotes/EmoteRepository.cpp
    # 2026-12-07: the bundled Kick defaults loader, proven by the picker and
    # repository fixtures below.
    src/emotes/KickEmoteDefaults.h
    src/emotes/KickEmoteDefaults.cpp
    src/tests/TestKickProtocol.h
    src/tests/TestKickProtocol.cpp
    # The offline tab-registry suite (02-01).
    src/tests/TestTabModel.h
    src/tests/TestTabModel.cpp
    src/app/TabListModel.h
    src/app/TabListModel.cpp
    src/chat/ChatSource.h
    src/chat/Message.h
    src/chat/Channel.h
    src/chat/Channel.cpp
    src/chat/ChatMessageModel.h
    src/chat/ChatMessageModel.cpp
    src/mock/MockChatSource.h
    src/mock/MockChatSource.cpp
    src/ui/ThemeController.h
    src/ui/ThemeController.cpp
    src/util/ExponentialBackoff.h
    src/util/ResponseSize.h
    src/kick/KickTypes.h
    src/kick/KickMessageParser.h
    src/kick/KickMessageParser.cpp
    # The history fixtures (02-03) parse through the same seam as the app.
    src/kick/KickHistoryParser.h
    src/kick/KickHistoryParser.cpp
    src/kick/KickRest.h
    src/kick/KickRest.cpp
    src/kick/ws/Transport.h
    src/kick/ws/CentrifugoTransport.h
    src/kick/ws/CentrifugoTransport.cpp
    src/kick/RawFrameLog.h
    src/kick/RawFrameLog.cpp
    # KickChatSource joins the test target for compile coverage (its logic
    # is live-path; the fixture tests drive the transport/parser seams).
    src/kick/KickChatSource.h
    src/kick/KickChatSource.cpp
    # 02-08: the replay seam is exercised by replayFeedsEventFramesThroughTheRealSource.
    src/kick/FrameReplay.h
    src/kick/FrameReplay.cpp
    # 04-01: the offline identity suite plus every seam it proves — PKCE/URL
    # builders, the loopback receiver, the DPAPI store, and the controller.
    src/tests/TestAuth.h
    src/tests/TestAuth.cpp
    src/kick/KickAuth.h
    src/kick/KickAuth.cpp
    src/kick/KickAuthClient.h
    src/kick/KickAuthClient.cpp
    src/kick/LoopbackServer.h
    src/kick/LoopbackServer.cpp
    src/auth/TokenStore.h
    src/auth/TokenStore.cpp
    # 05-17 (POLH-02): the same secret helper the shipping target compiles.
    src/auth/SecretBlob.h
    src/auth/AuthController.h
    src/auth/AuthController.cpp
    # 04-02: the offline write-API suite and the seams it proves.
    src/tests/TestWriteApi.h
    src/tests/TestWriteApi.cpp
    src/kick/KickWrite.h
    src/kick/KickWrite.cpp
    src/chat/MessageLimits.h
    # 04-02 Task 2: the QML singleton that delegates to MessageLimits, plus
    # the pure-limit suite that pins every counting rule with exact numbers.
    src/chat/ComposeLimits.h
    src/chat/ComposeLimits.cpp
    src/tests/TestMessageLimits.h
    src/tests/TestMessageLimits.cpp
    # 05-03: the typed settings façade and its offline persistence suite.
    src/app/AppSettings.h
    src/app/AppSettings.cpp
    src/tests/TestAppSettings.h
    src/tests/TestAppSettings.cpp
    # 05-09 (POLH-02): the global SOCKS5 policy controller and its offline
    # transaction/generation suite.
    src/kick/ProxyProbeOutcome.h
    src/app/ProxyController.h
    src/app/ProxyController.cpp
    # 05-22 (POLH-02 / D5-25): the cache-owner invalidator under test.
    src/app/ProxyCacheInvalidator.h
    src/app/ProxyCacheInvalidator.cpp
    src/tests/TestProxy.h
    src/tests/TestProxy.cpp
    # 05-34 (POLH-02 / WR-11): deterministic exact-three registry edges.
    src/app/SoakRegistry.h
    src/tests/TestSoakRegistry.h
    src/tests/TestSoakRegistry.cpp
    # 261209-bs8: the in-app updater and its loopback-fixture suite.
    src/app/UpdateController.h
    src/app/UpdateController.cpp
    src/tests/TestUpdate.h
    src/tests/TestUpdate.cpp
    # 05-05 (MENT-01): the chime service, compiled exactly once, plus the
    # bundled WAV resource the asset/decoder test reads.
    src/audio/MentionChime.h
    src/audio/MentionChime.cpp
)
target_link_libraries(whisper_tests PRIVATE
    Qt6::Test
    Qt6::Gui
    # 03-01: EmoteImageProvider.h includes QQuickAsyncImageProvider, whose
    # header ships with Quick — the test target compiles the decoder seam.
    Qt6::Quick
    Qt6::Qml
    # The kick/ protocol layer — QNAM from 01-02's KickRest, QWebSocket
    # from plan 03's transport (fixture tests drive the frame handler
    # directly; no socket ever opens).
    Qt6::Network
    Qt6::WebSockets
    # 05-05: the vendored miniaudio implementation, linked once per executable.
    whisper_miniaudio
)
target_include_directories(whisper_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    # 04-01 / 05-11: generated credential and version headers, same build-tree
    # directory as the app (EmoteCatalog.cpp is compiled into this target too).
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)
if(WIN32)
    target_link_libraries(whisper_tests PRIVATE crypt32)
endif()
qt_add_resources(whisper_tests "mention_sound"
    PREFIX "/sounds"
    BASE "resources/sounds"
    FILES resources/sounds/mention.wav
)
# 2026-12-07: the fixture suite proves the bundled Kick defaults are complete
# and that a bundled id resolves to its qrc still.
qt_add_resources(whisper_tests "kick_default_assets"
    PREFIX "/kick-emotes"
    BASE "resources/kick-emotes"
    FILES ${WHISPER_KICK_EMOTE_ASSETS}
)
add_test(NAME whisper_tests COMMAND whisper_tests)

# --- the QML behaviour suite (02-05 Task 1) ---------------------------
qt_add_executable(whisper_qml_tests
    src/tests/qml/main.cpp
    src/tests/qml/QmlAnchorModel.h
    src/tests/qml/QmlAnchorModel.cpp
    # 02-07: the real tab registry and its seam so TabBar.qml sees the same
    # tabModel it sees in the shipping app. ChatSource.h is listed so AUTOMOC
    # emits its metaobject for the HarnessSource subclass in main.cpp.
    src/app/TabListModel.h
    src/app/TabListModel.cpp
    src/chat/ChatSource.h
    src/chat/ChatMessageModel.h
    src/chat/ChatMessageModel.cpp
    src/chat/Channel.h
    src/chat/Channel.cpp
    # 03-01: MessageDelegate now references AnimationClock.frame. The test
    # module embeds the same delegate, so the singleton must be registered
    # under the test URI too (Qt 6 makes a module's own types visible to its
    # QML files without an explicit import).
    src/emotes/AnimationClock.h
    src/emotes/AnimationClock.cpp
    # 03-04: the picker model and the typed catalog seam it reads. The QML
    # suite seeds a small repository offline; EmoteCatalog is linked because
    # the model asks it for validated static image URLs.
    src/emotes/EmotePickerModel.h
    src/emotes/EmotePickerModel.cpp
    src/emotes/EmoteRepository.h
    src/emotes/EmoteRepository.cpp
    src/emotes/EmoteCatalog.h
    src/emotes/EmoteCatalog.cpp
    # 03.3: the inline emote painter. MessageDelegate instantiates it, and the
    # harness binds a preloaded frame store so the suite stays offline.
    src/emotes/EmoteItem.h
    src/emotes/EmoteItem.cpp
    # 06-08: the real shell resolves ThemeController under the test URI.
    src/ui/ThemeController.h
    src/ui/ThemeController.cpp
    # 261209-bs8: the shell binds the updater context property exactly as the
    # shipping app does; the harness instance never starts a check.
    src/app/UpdateController.h
    src/app/UpdateController.cpp
    # 05-03 (POLH-02): the production AppSettings class compiled into the QML
    # suite so FaultInjectingAppSettings derives from the SAME implementation.
    # The shipping target owns the only production instance; this is a test
    # binary copy, never a second QML singleton.
    src/app/AppSettings.h
    src/app/AppSettings.cpp
    # 05-22 (POLH-02): the real controller behind the isolated harness's
    # scripted probe/clear/reconnect callbacks, so Network Settings tests
    # exercise production validation/transaction logic with no network.
    src/app/ProxyController.h
    src/app/ProxyController.cpp
    # 05-17 (POLH-02): AppSettings' proxy secret calls the same DPAPI halves as
    # TokenStore, so this target compiles the one implementation (and links
    # crypt32 below) instead of duplicating it.
    src/auth/TokenStore.h
    src/auth/TokenStore.cpp
    src/auth/SecretBlob.h
    # 05-01 (STAT-01): the production kick/ read path so the recorded status
    # publication traverses KickChatSource::handleLine -> parseStatusEvent.
    # KickMessageParser.cpp appears exactly once per target (the app and
    # whisper_tests already list it; this is the QML suite's copy).
    src/kick/KickTypes.h
    src/kick/KickRest.h
    src/kick/KickRest.cpp
    src/kick/KickWrite.h
    src/kick/KickWrite.cpp
    src/kick/KickAuth.h
    src/kick/KickAuth.cpp
    src/kick/KickAuthClient.h
    src/kick/KickAuthClient.cpp
    src/kick/KickMessageParser.h
    src/kick/KickMessageParser.cpp
    src/kick/KickHistoryParser.h
    src/kick/KickHistoryParser.cpp
    src/kick/ws/Transport.h
    src/kick/ws/CentrifugoTransport.h
    src/kick/ws/CentrifugoTransport.cpp
    src/kick/RawFrameLog.h
    src/kick/RawFrameLog.cpp
    src/kick/KickChatSource.h
    src/kick/KickChatSource.cpp
    src/kick/FrameReplay.h
    src/kick/FrameReplay.cpp
    # 05-05 (MENT-01): the chime service compiled once in this suite too; the
    # same vendored backend and bundled WAV resource are linked below.
    src/audio/MentionChime.h
    src/audio/MentionChime.cpp
)
target_link_libraries(whisper_qml_tests PRIVATE
    Qt6::QuickTest
    Qt6::Quick
    Qt6::Qml
    Qt6::Network
    # 05-01: the production kick/ transport compiled into this suite links
    # QWebSocket (CentrifugoTransport); no socket ever opens in the harness.
    Qt6::WebSockets
    # The same badge SVGs the shipping module embeds.
    Qt6::Svg
    # 05-05: the vendored miniaudio implementation, linked once per executable.
    whisper_miniaudio
)
target_include_directories(whisper_qml_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ui
    ${CMAKE_CURRENT_SOURCE_DIR}/src/emotes
    # 04-02: the generated registration includes <ComposeLimits.h> by basename.
    ${CMAKE_CURRENT_SOURCE_DIR}/src/chat
    # 05-01 / 05-11: the generated credential and version headers, same
    # build-tree directory as the app (EmoteCatalog.cpp is compiled here too).
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)

# 05-17 (POLH-02): DPAPI (CryptProtectData/CryptUnprotectData) for the proxy
# password blob compiled into this suite — same Windows SDK dependency the app
# and whisper_tests already carry, no third-party crypto added.
if(WIN32)
    target_link_libraries(whisper_qml_tests PRIVATE crypt32)
endif()

# The suite's own embedded copy of the view components under a test-only
# URI: ChatView and its delegate chain, compiled from the same sources
# the shipping module registers. The engine's default qrc import path
# (/qt/qml) then resolves `import WhisperQmlTest` with no import-path
# setup at all — the same mechanism that resolves `import Whisper`
# inside the shipping exe (the generated qmldir's prefer redirect points
# into THIS executable's qrc, where it exists). A distinct URI keeps the
# generated artifacts out of the shipping module's build/Whisper output.
qt_add_qml_module(whisper_qml_tests
    URI WhisperQmlTest
    VERSION 1.0
    OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/WhisperQmlTest
    SOURCES
        src/emotes/AnimationClock.h
        src/emotes/AnimationClock.cpp
        # 04-02: ChatComposer.qml (compiled into this module too) resolves
        # ComposeLimits; a singleton missing from the test module would leave
        # tst_composer.qml unable to see it — the AnimationClock rule.
        src/chat/ComposeLimits.h
        src/chat/ComposeLimits.cpp
        # 06-08: Main.qml resolves the same settings singleton as production.
        src/ui/ThemeController.h
        src/ui/ThemeController.cpp
        src/emotes/EmoteItem.h
        src/emotes/EmoteItem.cpp
        src/emotes/EmotePickerModel.h
        src/emotes/EmotePickerModel.cpp
        src/emotes/KickEmoteDefaults.h
        src/emotes/KickEmoteDefaults.cpp
        src/emotes/EmoteCatalog.h
        src/emotes/EmoteCatalog.cpp
    QML_FILES
        qml/Main.qml
        qml/UpdateBar.qml
        qml/WindowChrome.qml
        qml/WindowResizeZones.qml
        qml/AppToolTip.qml
        qml/EmoteHoverPreview.qml
        qml/BadgeHoverPreview.qml
        qml/UserWindow.qml
        qml/SettingsPage.qml
    qml/SettingsWindow.qml
        qml/OverlayScrollBar.qml
        qml/TabBar.qml
        qml/TabHeader.qml
        qml/ChatView.qml
        qml/PinnedBanner.qml
        qml/AnchorPill.qml
        qml/MessageDelegate.qml
        qml/EventRow.qml
        qml/SystemRow.qml
        qml/EmotePicker.qml
        qml/ChatComposer.qml
        qml/AuthButton.qml
        qml/UserCard.qml
        # 04-05: the message context menu (MODR-03).
        qml/MessageContextMenu.qml
        qml/Theme/Theme.qml
        # 261208-badge-hover: same shared script as the shipping module.
        qml/BadgeLabels.js
)

qt_add_resources(whisper_qml_tests "badge_assets"
    PREFIX "/badges"
    BASE "qml/badges"
    FILES ${WHISPER_BADGE_ASSETS}
)

# 05-05: the same bundled mention chime the shipping target embeds.
qt_add_resources(whisper_qml_tests "mention_sound"
    PREFIX "/sounds"
    BASE "resources/sounds"
    FILES resources/sounds/mention.wav
)

# The runner discovers tst_*.qml under -input; pointing it at the source
# tests/qml directory keeps ONE canonical copy of the scripts (no
# build-dir duplication), identical for ctest and direct runs. QtTest suppresses
# console output under this host's CTest capture, so retain a diagnostic log in
# CTest's temporary directory without changing which suites are discovered.
add_test(NAME whisper_qml_tests
         COMMAND whisper_qml_tests -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/qml
             -o ${CMAKE_CURRENT_BINARY_DIR}/Testing/Temporary/whisper_qml_tests.txt,txt)

# --- plugin discovery for the test executables -------------------------
# A hand-copied Qt DLL set often sits beside the test binaries (that is how
# `ctest` resolves Qt without a PATH edit). Qt then treats the BUILD DIR as its
# prefix and loads image plugins only from <build>/imageformats. When that copy
# is stale, the suite silently loses a decoder — exactly how a missing
# `qwebp.dll` once made the 7TV tests look broken while the app was fine.
# Pin the kit's own plugin directory for both test targets so the suite always
# decodes with the plugins its binaries were built against, no matter what is
# copied next to the exe.
get_target_property(_whisper_qt_core_location Qt6::Core IMPORTED_LOCATION)
if(NOT _whisper_qt_core_location)
    get_target_property(_whisper_qt_core_location Qt6::Core IMPORTED_LOCATION_RELEASE)
endif()
if(_whisper_qt_core_location)
    get_filename_component(_whisper_qt_bin "${_whisper_qt_core_location}" DIRECTORY)
    get_filename_component(_whisper_qt_prefix "${_whisper_qt_bin}" DIRECTORY)
    set(_whisper_qt_plugins "${_whisper_qt_prefix}/plugins")
    if(EXISTS "${_whisper_qt_plugins}")
        message(STATUS "Test plugin path: ${_whisper_qt_plugins}")
        set_tests_properties(whisper_tests whisper_qml_tests PROPERTIES
            ENVIRONMENT "QT_PLUGIN_PATH=${_whisper_qt_plugins}")
    else()
        message(WARNING "Qt plugin directory not found at ${_whisper_qt_plugins}; "
                        "image-format tests may silently skip a decoder.")
    endif()
endif()

endif() # WHISPER_BUILD_TESTS
