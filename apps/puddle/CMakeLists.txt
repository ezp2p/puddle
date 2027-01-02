cmake_minimum_required(VERSION 3.21)
project(puddle VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Homebrew's OpenSSL is keg-only on macOS; the system one is LibreSSL.
if(APPLE AND NOT IOS AND NOT OPENSSL_ROOT_DIR AND EXISTS /opt/homebrew/opt/openssl@3)
  set(OPENSSL_ROOT_DIR /opt/homebrew/opt/openssl@3)
endif()

# Release builds link OpenSSL statically so the binaries don't depend on the
# host's libssl version.
option(PUDDLE_STATIC_OPENSSL "Link OpenSSL statically" OFF)
if(PUDDLE_STATIC_OPENSSL)
  set(OPENSSL_USE_STATIC_LIBS TRUE)
endif()

# What a build is called. Release and store builds give these; a store refuses a build number it has seen before.
set(PUDDLE_APP_VERSION "${PROJECT_VERSION}" CACHE STRING "The app's version, X.Y.Z")
set(PUDDLE_BUILD_NUMBER "1" CACHE STRING "The app's build number, higher in every build sent to a store")

# An Xcode archive holds what is installed: the app, not the static libraries under it.
if(IOS)
  set(CMAKE_XCODE_ATTRIBUTE_SKIP_INSTALL YES)
endif()

# libyaml, for the config and profile files (pkg-config isn't assumed to exist).
find_path(YAML_INCLUDE_DIR yaml.h)
if(PUDDLE_STATIC_OPENSSL)
  find_library(YAML_LIBRARY NAMES libyaml.a yaml)
else()
  find_library(YAML_LIBRARY NAMES yaml)
endif()
if(NOT YAML_INCLUDE_DIR OR NOT YAML_LIBRARY)
  message(FATAL_ERROR "libyaml not found (brew install libyaml / apt install libyaml-dev)")
endif()

find_package(OpenSSL 3.0 REQUIRED)
find_package(Threads REQUIRED)

# libs/proto and libs/common are added by the CMakeLists.txt at the root of the repository, or here when Puddle is
# configured by itself (cmake -S apps/puddle), as its packaging scripts and release builds do.
if(PROJECT_IS_TOP_LEVEL)
  set(EZP2P_LIBS ${CMAKE_CURRENT_SOURCE_DIR}/../../libs)
  add_subdirectory(${EZP2P_LIBS}/proto ${CMAKE_CURRENT_BINARY_DIR}/libs/proto EXCLUDE_FROM_ALL)
  add_subdirectory(${EZP2P_LIBS}/common ${CMAKE_CURRENT_BINARY_DIR}/libs/common EXCLUDE_FROM_ALL)
endif()

add_compile_options(-Wall -Wextra)
# Paths are built as "<data_dir>/<name>" in PUDDLE_PATH_MAX buffers; data_dir is capped at
# PUDDLE_DATA_DIR_MAX when the config is read, so gcc's worst-case truncation warnings are noise.
add_compile_options(-Wno-format-truncation)

# glibc hides nftw()/FTW_*/memmem() unless asked; macOS exposes them by default.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_compile_definitions(_GNU_SOURCE)
endif()

# --- the Puddle, in layers (C++20, C-callable headers). Each layer links only the ones below it, so a file that
# includes a layer it may not use does not build. Every include names its folder: "core/identity.h".
# api/ and federation/ are siblings: neither links the other. The objects link neither http nor federation.

# platform, base, storage and pool are libs/common, shared with Lagoon. Puddle adds
# The one place the OS is chosen: each file in src/platform/ ends in _posix or _windows.
if(WIN32)
  target_sources(puddle_platform PRIVATE  src/platform/paths_windows.cpp
                 src/platform/keychain_windows.cpp)
  target_link_libraries(puddle_platform PUBLIC ws2_32 crypt32)
else()
  target_sources(puddle_platform PRIVATE src/platform/paths_posix.cpp
                 src/platform/keychain_posix.cpp)
endif()
# The OS's keychain (platform/keychain.h): the macOS Keychain; on Linux the Secret Service through libsecret, when it is there
# (without it a Puddle unlocks with a passphrase or a container secret instead).
if(APPLE)
  target_link_libraries(puddle_platform PUBLIC "-framework Security" "-framework CoreFoundation")
elseif(NOT WIN32 AND NOT ANDROID)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(LIBSECRET IMPORTED_TARGET libsecret-1)
  endif()
  if(LIBSECRET_FOUND)
    target_link_libraries(puddle_platform PRIVATE PkgConfig::LIBSECRET)
    target_compile_definitions(puddle_platform PRIVATE PUDDLE_HAVE_LIBSECRET)
    message(STATUS "keychain: the Secret Service, through libsecret")
  else()
    message(STATUS "keychain: none (no libsecret-1); unlocking by passphrase or container secret")
  endif()
endif()
target_include_directories(puddle_platform PUBLIC src)

target_include_directories(puddle_base PUBLIC src)
target_sources(puddle_storage PRIVATE
  src/storage/files.cpp
  src/storage/migrate.cpp
  src/storage/media.cpp)

# core: config, keys, and the records kept through storage/ (streams, people, conversations, groups, the outbox's queue, profile assignments)
add_library(puddle_core STATIC
  src/core/auth.cpp
  src/core/config.cpp
  src/core/context.cpp
  src/core/account.cpp
  src/core/account_import.cpp
  src/core/conversations.cpp
  src/core/group.cpp
  src/core/identity.cpp
  src/core/keyring.cpp
  src/core/levee.cpp
  src/core/link.cpp
  src/core/outbox.cpp
  src/core/people.cpp
  src/core/phrase.cpp
  src/core/ponds.cpp
  src/core/pond_dms.cpp
  src/core/profile.cpp
  src/core/streams.cpp
  src/core/backup.cpp
  src/core/devices.cpp
  src/core/devsync.cpp
  src/core/transfers.cpp)
target_link_libraries(puddle_core PUBLIC puddle_storage)
target_link_libraries(puddle_core PUBLIC puddle_yaml OpenSSL::Crypto Threads::Threads)

# wire: the shapes both APIs send
add_library(puddle_wire STATIC
  src/wire/wireprofile.cpp)
target_link_libraries(puddle_wire PUBLIC puddle_core)

# events: signed events: build, parse, sign, fold
add_library(puddle_events STATIC
  src/events/group_events.cpp
  src/events/message.cpp)
target_link_libraries(puddle_events PUBLIC puddle_core)

# objects: the owner API's objects: User, Stream, Conversation, Message, Group
add_library(puddle_objects STATIC
  src/objects/conversation.cpp
  src/objects/file.cpp
  src/objects/group.cpp
  src/objects/message.cpp
  src/objects/stream.cpp
  src/objects/profile.cpp
  src/objects/user.cpp)
target_link_libraries(puddle_objects PUBLIC puddle_events)

# http: TLS, the listener, the router, the client
add_library(puddle_http STATIC
  src/http/client.cpp
  src/http/reqsig.cpp
  src/http/router.cpp
)
target_link_libraries(puddle_http PUBLIC puddle_core puddle_https)
target_link_libraries(puddle_http PUBLIC OpenSSL::SSL)

# api: the owner API: routes that use the objects
add_library(puddle_api STATIC
  src/api/calls.cpp
  src/api/conversations.cpp
  src/api/devices.cpp
  src/api/levee.cpp
  src/api/levees.cpp
  src/api/files.cpp
  src/api/groups.cpp
  src/api/ponds.cpp
  src/api/pools.cpp
  src/api/profiles.cpp
  src/api/request.cpp
  src/api/routes.cpp
  src/api/streams.cpp
  src/api/users.cpp)
target_link_libraries(puddle_api PUBLIC puddle_objects puddle_http puddle_pool)

# federation: the stream API: routes other Puddles call, and how our news reaches them
add_library(puddle_federation STATIC
  src/federation/calls.cpp
  src/federation/groupcalls.cpp
  src/federation/pondvoice.cpp
  src/federation/voiceguard.cpp
  src/federation/files.cpp
  src/federation/access.cpp
  src/federation/courier.cpp
  src/federation/flow.cpp
  src/federation/groupapi.cpp
  src/federation/groupflow.cpp
  src/federation/inbound.cpp
  src/federation/keysync.cpp
  src/federation/messages.cpp
  src/federation/own.cpp
  src/federation/own_mirror.cpp
  src/federation/join.cpp
  src/federation/ponds.cpp
  src/federation/pond_dms.cpp
  src/federation/pools.cpp
  src/federation/profiles_api.cpp
  src/federation/sender.cpp)
target_link_libraries(puddle_federation PUBLIC puddle_wire puddle_events puddle_http puddle_pool)
# Calls (docs/calls.md) need libdatachannel. Without it a Puddle still builds, and has none: friends are told `no_calls`.
option(PUDDLE_CALLS "Calls with friends, with libdatachannel" ON)
# A project that builds Puddle inside it, with its own libdatachannel, names that target in PUDDLE_DATACHANNEL.
if(PUDDLE_CALLS AND NOT PUDDLE_DATACHANNEL)
  find_package(LibDataChannel QUIET)
  if(LibDataChannel_FOUND)
    set(PUDDLE_DATACHANNEL LibDataChannel::LibDataChannel)
  endif()
endif()
if(PUDDLE_CALLS AND PUDDLE_DATACHANNEL)
  target_link_libraries(puddle_federation PUBLIC ${PUDDLE_DATACHANNEL})
  target_compile_definitions(puddle_federation PUBLIC PUDDLE_HAVE_CALLS) # PUBLIC: the app sets up a phone's leg too
  message(STATUS "calls: with libdatachannel")
else()
  message(STATUS "calls: none (libdatachannel not found, or PUDDLE_CALLS off)")
endif()

# service: the assembled Puddle (server.cpp) and every route together
add_library(puddle_service STATIC
  src/service/levee.cpp
  src/service/levee_backup.cpp
  src/service/levee_copy.cpp
  src/service/main.cpp
  src/service/routes.cpp
  src/service/server.cpp
  src/service/unlock.cpp
  src/service/locked.cpp)
target_link_libraries(puddle_service PUBLIC puddle_api puddle_federation)

# --- puddled: headless service (systemd --user, launchd, ...) -----------------
if(NOT IOS) # iOS runs only apps: the Puddle is inside the one below
  add_executable(puddled src/service/main.cpp)
  target_link_libraries(puddled PRIVATE puddle_service)
  install(TARGETS puddled RUNTIME DESTINATION bin)
endif()

# A project that builds on these layers (a Pond, from ../pond) turns them off.
option(PUDDLE_BUILD_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})
# (the release builds turn them off too: they use POSIX headers, so not on Windows yet)

# --- Puddle: the desktop app (Qt). Embeds the server, so nothing else is needed.
option(PUDDLE_BUILD_GUI "Build the Qt desktop app" ON)
if(PUDDLE_BUILD_GUI)
  find_package(Qt6 COMPONENTS Quick QuickControls2 Network Svg Multimedia Test QUIET) # Svg: the icons are SVG files; Multimedia: videos
  if(Qt6_FOUND)
    qt_standard_project_setup()
    qt_policy(SET QTP0001 NEW)
    # Qt 6.8 (Debian 13) refuses to start with the qmldir files the NEW policy writes beside each folder ("Puddle" is
    # ambiguous). There, only theme/ gets one, so that Theme is still a singleton (below).
    if(Qt6_VERSION VERSION_LESS 6.9)
      qt_policy(SET QTP0004 OLD)
    else()
      qt_policy(SET QTP0004 NEW)
    endif()
    qt_add_executable(puddle WIN32 MACOSX_BUNDLE
      src/gui/main.cpp
      src/gui/app/backend.cpp
      src/gui/app/backend.h
      src/gui/app/chats.cpp
      src/gui/app/chats.h
      src/gui/app/markdown.cpp
      src/gui/app/markdown.h
      src/gui/app/apiclient.cpp
      src/gui/app/apiclient.h
      src/gui/app/jsonlistmodel.cpp
      src/gui/app/jsonlistmodel.h
      src/gui/app/ponds.cpp
      src/gui/app/ponds.h
      src/gui/app/pools.cpp
      src/gui/app/pools.h
      src/gui/app/composer.cpp
      src/gui/app/composer.h
      src/gui/app/phone.cpp
      src/gui/app/phone.h
      src/gui/app/localonly.cpp
      src/gui/app/localonly.h
      src/gui/app/qrimage.cpp
      src/gui/app/qrimage.h
      src/gui/app/callmodel.cpp
      src/gui/app/callmodel.h
      src/gui/app/callleg.cpp
      src/gui/app/callleg.h
      src/gui/app/callvideo.cpp
      src/gui/app/callvideo.h
      src/gui/app/callaudio.cpp
      src/gui/app/callaudio.h)
    # a call's sound (callaudio.h): Opus. Without libopus a call still connects, in silence.
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
      pkg_check_modules(OPUS IMPORTED_TARGET opus)
    endif()
    if(NOT OPUS_FOUND)
      message(WARNING "libopus not found: calls in the window will be silent")
    endif()
    # and its echo canceller (callaudio.h, EchoCanceller): WebRTC's (webrtc-audio-processing) if there, else speexdsp's
    # (Homebrew has only that one), else none: the far end then hears itself back from this computer's speakers
    set(PUDDLE_ECHO auto CACHE STRING "Echo canceller for calls: auto, webrtc, speex or off")
    set_property(CACHE PUDDLE_ECHO PROPERTY STRINGS auto webrtc speex off)
    if(PkgConfig_FOUND AND PUDDLE_ECHO MATCHES "^(auto|webrtc)$")
      pkg_check_modules(WEBRTC_APM IMPORTED_TARGET webrtc-audio-processing-2)
      if(NOT WEBRTC_APM_FOUND)
        pkg_check_modules(WEBRTC_APM IMPORTED_TARGET webrtc-audio-processing-1)
      endif()
    endif()
    if(PkgConfig_FOUND AND NOT WEBRTC_APM_FOUND AND PUDDLE_ECHO MATCHES "^(auto|speex)$")
      pkg_check_modules(SPEEXDSP IMPORTED_TARGET speexdsp)
    endif()
    if(WEBRTC_APM_FOUND)
      message(STATUS "Calls cancel echo with webrtc-audio-processing ${WEBRTC_APM_VERSION}")
    elseif(SPEEXDSP_FOUND)
      message(STATUS "Calls cancel echo with speexdsp ${SPEEXDSP_VERSION}")
    elseif(NOT PUDDLE_ECHO STREQUAL "off")
      message(WARNING "neither webrtc-audio-processing nor speexdsp found: calls will not cancel echo")
    endif()
    # and its video (callvideo.h): H.264 with OpenH264. Without it a call is voice only.
    option(PUDDLE_VIDEO "Video in calls, with OpenH264" ON)
    if(PkgConfig_FOUND AND PUDDLE_VIDEO)
      pkg_check_modules(OPENH264 IMPORTED_TARGET openh264)
    endif()
    if(OPENH264_FOUND)
      message(STATUS "Calls have video with OpenH264 ${OPENH264_VERSION}")
    elseif(PUDDLE_VIDEO)
      message(WARNING "OpenH264 not found: calls will be voice only")
    endif()
    # everything that builds callaudio.cpp (and callvideo.cpp)
    function(puddle_call_sound t)
      if(OPENH264_FOUND)
        target_compile_definitions(${t} PRIVATE PUDDLE_HAVE_OPENH264)
        target_link_libraries(${t} PRIVATE PkgConfig::OPENH264)
      endif()
      if(OPUS_FOUND)
        target_compile_definitions(${t} PRIVATE PUDDLE_HAVE_OPUS)
        target_link_libraries(${t} PRIVATE PkgConfig::OPUS)
      endif()
      if(WEBRTC_APM_FOUND)
        target_compile_definitions(${t} PRIVATE PUDDLE_HAVE_WEBRTC_APM)
        target_link_libraries(${t} PRIVATE PkgConfig::WEBRTC_APM)
      elseif(SPEEXDSP_FOUND)
        target_compile_definitions(${t} PRIVATE PUDDLE_HAVE_SPEEXDSP)
        target_link_libraries(${t} PRIVATE PkgConfig::SPEEXDSP)
      endif()
    endfunction()
    puddle_call_sound(puddle)
    # the QR codes of links; without libqrencode a link is shown as text only
    find_library(QRENCODE_LIBRARY qrencode)
    find_path(QRENCODE_INCLUDE qrencode.h)
    function(puddle_qr_codes t)
      if(QRENCODE_LIBRARY AND QRENCODE_INCLUDE)
        target_compile_definitions(${t} PRIVATE PUDDLE_HAVE_QRENCODE)
        target_include_directories(${t} PRIVATE ${QRENCODE_INCLUDE})
        target_link_libraries(${t} PRIVATE ${QRENCODE_LIBRARY})
      endif()
    endfunction()
    puddle_qr_codes(puddle)
    file(GLOB PUDDLE_ICONS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} CONFIGURE_DEPENDS src/gui/assets/icons/tabler/*.svg)
    # Theme is a singleton: the colours and sizes everything else reads
    set_source_files_properties(src/gui/qml/theme/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
    qt_add_qml_module(puddle
      URI Puddle
      VERSION 1.0
      # The module's qmldir would otherwise land in build/Puddle/, the path the Linux binary needs
      OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/qml/Puddle
      QML_FILES
        src/gui/qml/Main.qml
        src/gui/qml/components/LinkCode.qml
        src/gui/qml/components/Money.js
        src/gui/qml/components/MessageText.qml
        src/gui/qml/components/MarkdownKeys.qml
        src/gui/qml/setup/AddressFields.qml
        src/gui/qml/setup/Setup.qml
        src/gui/qml/setup/Pair.qml
        src/gui/qml/setup/Unlock.qml
        src/gui/qml/setup/PhoneUnlock.qml
        src/gui/qml/setup/Starting.qml
        src/gui/qml/setup/Welcome.qml
        src/gui/qml/shell/CallBar.qml
        src/gui/qml/shell/VoicePanel.qml
        src/gui/qml/shell/Shell.qml
        src/gui/qml/shell/Sidebar.qml
        src/gui/qml/shell/SidebarRow.qml
        src/gui/qml/shell/HomePage.qml
        src/gui/qml/shell/ContextBar.qml
        src/gui/qml/shell/PondSidebar.qml
        src/gui/qml/shell/PondMembers.qml
        src/gui/qml/shell/PondMenuRow.qml
        src/gui/qml/shell/PondSettings.qml
        src/gui/qml/shell/PondRolesPane.qml
        src/gui/qml/shell/PondChannelEditor.qml
        src/gui/qml/shell/PondApplicationsPane.qml
        src/gui/qml/shell/PondShopPane.qml
        src/gui/qml/dialogs/NewConversationDialog.qml
        src/gui/qml/dialogs/JoinPondDialog.qml
        src/gui/qml/dialogs/PoolDialogs.qml
        src/gui/qml/shell/PoolMembers.qml
        src/gui/qml/shell/PoolSidebar.qml
        src/gui/qml/shell/PoolSettings.qml
        src/gui/qml/chat/PoolPage.qml
        src/gui/qml/dialogs/TrustPondDialog.qml
        src/gui/qml/dialogs/HandOverDialog.qml
        src/gui/qml/dialogs/ProfileDialog.qml
        src/gui/qml/chat/ChatPage.qml
        src/gui/qml/chat/InviteCard.qml
        src/gui/qml/chat/PondPage.qml
        src/gui/qml/chat/MessageLog.qml
        src/gui/qml/chat/EmojiPicker.qml
        src/gui/qml/chat/PageView.qml
        src/gui/qml/chat/MediaTile.qml
        src/gui/qml/components/WrapRadio.qml
        src/gui/qml/components/VoiceServerPick.qml
        src/gui/qml/components/WrapCheck.qml
        src/gui/qml/components/TabStrip.qml
        src/gui/qml/chat/PageRoles.qml
        src/gui/qml/chat/PageRolesSettings.qml
        src/gui/qml/chat/PageEvents.qml
        src/gui/qml/chat/PageForm.qml
        src/gui/qml/chat/PageFormSettings.qml
        src/gui/qml/chat/PageShop.qml
        src/gui/qml/chat/PageShopSettings.qml
        src/gui/qml/chat/MessageFiles.qml
        src/gui/qml/chat/MediaViewer.qml
        src/gui/qml/chat/FileActions.qml
        src/gui/qml/chat/AttachmentTray.qml
        src/gui/qml/settings/PersonRow.qml
        src/gui/qml/settings/LogPage.qml
        src/gui/qml/settings/LeveeNodes.qml
        src/gui/qml/components/Avatar.qml
        src/gui/qml/components/ProfileCard.qml
        src/gui/qml/components/PersonMenu.qml
        src/gui/qml/components/Button.qml
        src/gui/qml/components/Card.qml
        src/gui/qml/components/SettingsGroup.qml
        src/gui/qml/components/VideoPane.qml
        src/gui/qml/components/RoleBadge.qml
        src/gui/qml/components/Dialog.qml
        src/gui/qml/components/DialogButtonBox.qml
        src/gui/qml/components/PrimaryButton.qml
        src/gui/qml/components/PanelToggle.qml
        src/gui/qml/components/TextField.qml
        src/gui/qml/components/ToolButton.qml
        src/gui/qml/components/ContextTrigger.qml
        src/gui/qml/components/FieldMenu.qml
        src/gui/qml/components/ConfirmDialog.qml
        src/gui/qml/components/AcceptDialog.qml
        src/gui/qml/components/AppearAs.qml
        src/gui/qml/components/ConversationMenu.qml
        src/gui/qml/components/Icon.qml
        src/gui/qml/components/ScrollArea.qml
        src/gui/qml/components/ScrollList.qml
        src/gui/qml/components/WheelScroll.qml
        src/gui/qml/theme/Theme.qml
      RESOURCES src/gui/assets/puddle.png ${PUDDLE_ICONS})
    if(Qt6_VERSION VERSION_LESS 6.9)
      set(theme_qmldir ${CMAKE_CURRENT_BINARY_DIR}/theme.qmldir)
      file(WRITE ${theme_qmldir} "singleton Theme 1.0 Theme.qml\n")
      set_source_files_properties(${theme_qmldir} PROPERTIES QT_RESOURCE_ALIAS qmldir)
      qt_add_resources(puddle theme_qmldir PREFIX /qt/qml/Puddle/src/gui/qml/theme BASE ${CMAKE_CURRENT_BINARY_DIR}
                       FILES ${theme_qmldir})
    endif()
    target_link_libraries(puddle PRIVATE puddle_service Qt6::Quick Qt6::QuickControls2 Qt6::Network Qt6::Svg Qt6::Multimedia)
    # The tray icon (Qt.labs.platform) is drawn with Qt Widgets on Linux and Windows, which needs a QApplication
    if(NOT ANDROID AND NOT APPLE)
      find_package(Qt6 COMPONENTS Widgets REQUIRED)
      target_link_libraries(puddle PRIVATE Qt6::Widgets)
      target_compile_definitions(puddle PRIVATE PUDDLE_HAVE_WIDGETS)
    endif()
    if(APPLE AND NOT IOS)
      enable_language(OBJCXX)
      target_sources(puddle PRIVATE src/gui/app/dock_mac.mm)
      target_link_libraries(puddle PRIVATE "-framework AppKit" "-framework UserNotifications")
      # macOS allows notifications only for an app it knows by its bundle id: sign it under that id (the linker's own ad hoc
      # signature names it "Puddle"), and register it with Launch Services, as scripts/dev.sh starts the executable directly
      add_custom_command(TARGET puddle POST_BUILD
        COMMAND codesign --force --deep --sign - "$<TARGET_BUNDLE_DIR:puddle>"
        COMMAND /System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "$<TARGET_BUNDLE_DIR:puddle>"
        VERBATIM)
    endif()
    set_target_properties(puddle PROPERTIES
      OUTPUT_NAME Puddle
      MACOSX_BUNDLE_BUNDLE_NAME Puddle
      MACOSX_BUNDLE_GUI_IDENTIFIER org.ezp2p.puddle
      MACOSX_BUNDLE_SHORT_VERSION_STRING ${PUDDLE_APP_VERSION}
      MACOSX_BUNDLE_BUNDLE_VERSION ${PUDDLE_BUILD_NUMBER}
      # CMake's own template, with why the app asks for the microphone and the camera (macOS refuses both without)
      MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/Info.plist.in)
    if(IOS)
      # iPhone and iPad: its own Info.plist, the icon a store requires, and the signing a store build is given
      # (scripts/package-ios.sh). Whether the app's encryption is exempt is a legal declaration for whoever publishes it,
      # so the key is written only when they say (APPLE_USES_NON_EXEMPT_ENCRYPTION=true or false).
      set(PUDDLE_IOS_ENCRYPTION "")
      if(APPLE_USES_NON_EXEMPT_ENCRYPTION STREQUAL "true")
        set(PUDDLE_IOS_ENCRYPTION "<key>ITSAppUsesNonExemptEncryption</key><true/>")
      elseif(APPLE_USES_NON_EXEMPT_ENCRYPTION STREQUAL "false")
        set(PUDDLE_IOS_ENCRYPTION "<key>ITSAppUsesNonExemptEncryption</key><false/>")
      endif()
      qt_add_ios_ffmpeg_libraries(puddle) # what Qt's video and sound are built on, which iOS apps carry themselves
      configure_file(src/gui/Info.ios.plist.in ${CMAKE_CURRENT_BINARY_DIR}/Info.ios.plist.in @ONLY)
      target_sources(puddle PRIVATE src/gui/assets/ios/Assets.xcassets)
      set_source_files_properties(src/gui/assets/ios/Assets.xcassets PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
      set_target_properties(puddle PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_BINARY_DIR}/Info.ios.plist.in
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER org.ezp2p.puddle
        XCODE_ATTRIBUTE_ASSETCATALOG_COMPILER_APPICON_NAME AppIcon
        XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
        XCODE_ATTRIBUTE_SKIP_INSTALL NO
        XCODE_ATTRIBUTE_INSTALL_PATH "$(LOCAL_APPS_DIR)")
      if(PUDDLE_IOS_PROFILE)
        set_target_properties(puddle PROPERTIES
          XCODE_ATTRIBUTE_CODE_SIGN_STYLE Manual
          XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY "Apple Distribution"
          XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "${PUDDLE_IOS_TEAM}"
          XCODE_ATTRIBUTE_PROVISIONING_PROFILE_SPECIFIER "${PUDDLE_IOS_PROFILE}")
      endif()
    endif()
    if(ANDROID)
      set_target_properties(puddle PROPERTIES QT_ANDROID_PACKAGE_NAME org.ezp2p.puddle QT_ANDROID_APP_NAME Puddle
        QT_ANDROID_VERSION_NAME ${PUDDLE_APP_VERSION} QT_ANDROID_VERSION_CODE ${PUDDLE_BUILD_NUMBER}
        QT_ANDROID_TARGET_SDK_VERSION 36)
      # Google Play takes only libraries that load on devices with 16 KB memory pages
      target_link_options(puddle PRIVATE -Wl,-z,max-page-size=16384)
      # Qt loads OpenSSL for its own HTTPS at run time, so the two libraries go in the APK (scripts/package-android.sh)
      set_property(TARGET puddle APPEND PROPERTY QT_ANDROID_EXTRA_LIBS ${OPENSSL_SSL_LIBRARY} ${OPENSSL_CRYPTO_LIBRARY})
    endif()
    install(TARGETS puddle BUNDLE DESTINATION . RUNTIME DESTINATION bin LIBRARY DESTINATION lib)
    # what a Linux package puts beside the programs: the menu entry, its icon, and puddled's systemd user unit
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
      install(FILES dist/puddle.desktop DESTINATION share/applications)
      install(FILES src/gui/assets/puddle.png DESTINATION share/icons/hicolor/128x128/apps)
      # the licence, and that of the icons compiled into the app
      install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../../LICENSE.txt DESTINATION share/licenses/puddle)
      install(FILES src/gui/assets/icons/tabler/LICENSE DESTINATION share/licenses/puddle RENAME tabler-icons.txt)
      # the unit in dist/ is for a puddled unpacked into ~/.local; an installed one is where this install put it
      file(READ dist/puddled.service unit)
      string(REPLACE "%h/.local/bin/puddled" "${CMAKE_INSTALL_PREFIX}/bin/puddled" unit "${unit}")
      file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/puddled.service "${unit}")
      install(FILES ${CMAKE_CURRENT_BINARY_DIR}/puddled.service DESTINATION lib/systemd/user)
    endif()

    if(PUDDLE_BUILD_TESTS)
      # The first-run state machine, against the real core, with no window (needs the offscreen platform).
      add_executable(backend_test tests/backend_test.cpp src/gui/app/backend.cpp src/gui/app/backend.h src/gui/app/chats.cpp src/gui/app/chats.h src/gui/app/markdown.cpp src/gui/app/markdown.h
        src/gui/app/apiclient.cpp src/gui/app/apiclient.h src/gui/app/jsonlistmodel.cpp src/gui/app/jsonlistmodel.h src/gui/app/ponds.cpp src/gui/app/ponds.h src/gui/app/pools.cpp src/gui/app/pools.h src/gui/app/callmodel.cpp src/gui/app/callmodel.h src/gui/app/callleg.cpp src/gui/app/callleg.h
        src/gui/app/phone.cpp src/gui/app/phone.h)
      target_include_directories(backend_test PRIVATE src/gui/app)
      target_sources(backend_test PRIVATE src/gui/app/callaudio.cpp src/gui/app/callaudio.h src/gui/app/callvideo.cpp src/gui/app/callvideo.h)
      target_link_libraries(backend_test PRIVATE puddle_service Qt6::Gui Qt6::Network Qt6::Multimedia)
      if(APPLE)
        target_sources(backend_test PRIVATE src/gui/app/dock_mac.mm)
        target_link_libraries(backend_test PRIVATE "-framework AppKit" "-framework UserNotifications")
      endif()
      add_test(NAME backend COMMAND backend_test)

      # The app's view of a Puddle (owner API over pinned TLS), against two real Puddles talking to each other.
      add_executable(chats_test tests/chats_test.cpp src/gui/app/chats.cpp src/gui/app/chats.h src/gui/app/markdown.cpp src/gui/app/markdown.h src/gui/app/apiclient.cpp src/gui/app/apiclient.h
        src/gui/app/jsonlistmodel.cpp src/gui/app/jsonlistmodel.h src/gui/app/ponds.cpp src/gui/app/ponds.h src/gui/app/pools.cpp src/gui/app/pools.h src/gui/app/callmodel.cpp src/gui/app/callmodel.h src/gui/app/callleg.cpp src/gui/app/callleg.h)
      set_target_properties(chats_test PROPERTIES AUTOMOC ON)
      target_link_libraries(chats_test PRIVATE puddle_service Qt6::Core Qt6::Gui Qt6::Network Qt6::Test)
      add_test(NAME chats COMMAND chats_test)

      # The app as a phone: pairing with a real Puddle, then using it as a thin client (docs/identity.md, "Devices").
      add_executable(phone_test tests/phone_test.cpp src/gui/app/chats.cpp src/gui/app/chats.h src/gui/app/markdown.cpp src/gui/app/markdown.h src/gui/app/apiclient.cpp src/gui/app/apiclient.h
        src/gui/app/jsonlistmodel.cpp src/gui/app/jsonlistmodel.h src/gui/app/ponds.cpp src/gui/app/ponds.h src/gui/app/pools.cpp src/gui/app/pools.h src/gui/app/callmodel.cpp src/gui/app/callmodel.h src/gui/app/callleg.cpp src/gui/app/callleg.h src/gui/app/phone.cpp src/gui/app/phone.h)
      set_target_properties(phone_test PROPERTIES AUTOMOC ON)
      target_link_libraries(phone_test PRIVATE puddle_service Qt6::Core Qt6::Gui Qt6::Network Qt6::Test)
      add_test(NAME phone COMMAND phone_test)
      add_executable(pondvoice_test tests/pondvoice_test.cpp src/gui/app/chats.cpp src/gui/app/chats.h src/gui/app/markdown.cpp src/gui/app/markdown.h src/gui/app/apiclient.cpp src/gui/app/apiclient.h
        src/gui/app/jsonlistmodel.cpp src/gui/app/jsonlistmodel.h src/gui/app/ponds.cpp src/gui/app/ponds.h src/gui/app/pools.cpp src/gui/app/pools.h src/gui/app/callmodel.cpp src/gui/app/callmodel.h src/gui/app/callleg.cpp src/gui/app/callleg.h)
      set_target_properties(pondvoice_test PROPERTIES AUTOMOC ON)
      target_link_libraries(pondvoice_test PRIVATE puddle_service Qt6::Core Qt6::Gui Qt6::Network Qt6::Test)
      add_test(NAME pondvoice COMMAND pondvoice_test)
      set_tests_properties(phone PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
      set_tests_properties(pondvoice PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120 SKIP_RETURN_CODE 77)

      # The window, driven with real mouse and key events against two real Puddles.
      add_executable(ui_test tests/ui_test.cpp src/gui/app/backend.cpp src/gui/app/backend.h src/gui/app/chats.cpp src/gui/app/chats.h src/gui/app/markdown.cpp src/gui/app/markdown.h
        src/gui/app/apiclient.cpp src/gui/app/apiclient.h src/gui/app/jsonlistmodel.cpp src/gui/app/jsonlistmodel.h src/gui/app/ponds.cpp src/gui/app/ponds.h src/gui/app/pools.cpp src/gui/app/pools.h src/gui/app/callmodel.cpp src/gui/app/callmodel.h src/gui/app/callleg.cpp src/gui/app/callleg.h src/gui/app/composer.cpp src/gui/app/composer.h
        src/gui/app/phone.cpp src/gui/app/phone.h)
      set_target_properties(ui_test PROPERTIES AUTOMOC ON)
      target_include_directories(ui_test PRIVATE src/gui/app)
      target_compile_definitions(ui_test PRIVATE PUDDLE_GUI_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/gui/qml")
      target_link_libraries(ui_test PRIVATE puddle_service Qt6::Quick Qt6::QuickControls2 Qt6::Network Qt6::Multimedia Qt6::Test)
      target_sources(ui_test PRIVATE src/gui/app/callaudio.cpp src/gui/app/callaudio.h src/gui/app/callvideo.cpp src/gui/app/callvideo.h)
      puddle_call_sound(backend_test)
      puddle_call_sound(ui_test)
      target_sources(ui_test PRIVATE src/gui/app/localonly.cpp src/gui/app/localonly.h src/gui/app/qrimage.cpp src/gui/app/qrimage.h)
      puddle_qr_codes(ui_test)

      # A call's sound without devices: the jitter buffer, Opus there and back, and the echo canceller (callaudio.h).
      add_executable(callaudio_test tests/callaudio_test.cpp src/gui/app/callaudio.cpp src/gui/app/callaudio.h)
      set_target_properties(callaudio_test PROPERTIES AUTOMOC ON)
      target_include_directories(callaudio_test PRIVATE src/gui/app)
      target_link_libraries(callaudio_test PRIVATE Qt6::Core Qt6::Multimedia)
      puddle_call_sound(callaudio_test)
      add_test(NAME callaudio COMMAND callaudio_test)
      # A call's video without a camera: pictures to I420 and back, H.264 there and back, and senders coming and going.
      add_executable(callvideo_test tests/callvideo_test.cpp src/gui/app/callvideo.cpp src/gui/app/callvideo.h)
      set_target_properties(callvideo_test PROPERTIES AUTOMOC ON)
      target_include_directories(callvideo_test PRIVATE src/gui/app)
      target_link_libraries(callvideo_test PRIVATE Qt6::Gui Qt6::Multimedia)
      puddle_call_sound(callvideo_test)
      add_test(NAME callvideo COMMAND callvideo_test)
      set_tests_properties(callvideo PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;PUDDLE_TEST_NO_AUDIO=1")
      if(APPLE)
        target_sources(ui_test PRIVATE src/gui/app/dock_mac.mm)
        target_link_libraries(ui_test PRIVATE "-framework AppKit" "-framework UserNotifications")
      endif()
      # A message's markdown: formatted, made harmless, and spoilers kept out of previews (gui/app/markdown.h).
      add_executable(markdown_test tests/markdown_test.cpp src/gui/app/markdown.cpp src/gui/app/markdown.h)
      target_include_directories(markdown_test PRIVATE src/gui/app)
      target_link_libraries(markdown_test PRIVATE Qt6::Gui)
      add_test(NAME markdown COMMAND markdown_test)
      set_tests_properties(markdown PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
      add_test(NAME ui COMMAND ui_test)
      set_tests_properties(ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 180)
      set_tests_properties(chats PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
      set_tests_properties(backend PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
  else()
    message(WARNING "Qt6 Quick not found; skipping the Puddle app (set -DPUDDLE_BUILD_GUI=OFF to silence)")
  endif()
endif()

# --- tests --------------------------------------------------------------------
# (PUDDLE_BUILD_TESTS, the option, is set near the top)
if(PUDDLE_BUILD_TESTS)
enable_testing()
# Each layer of src/ includes only the layers it may (tests/layers.cmake).
add_test(NAME layers COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/src -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/layers.cmake)
# Nothing outside storage/ builds a path into the data folder (tests/data_paths.cmake).
add_test(NAME data_paths COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/src -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/data_paths.cmake)

foreach(t seal backup levee migrate account keyring files transfers people conversations config profile encoding identity auth reqsig phrase router routes link group groupapi groupowner streams access owner_streams client outbox inbound open_request flow message messages keysync devices protocol_vectors wireprofile profiles e2e group_e2e call groupcall ponds)
  add_executable(${t}_test tests/${t}_test.c)
  target_link_libraries(${t}_test PRIVATE puddle_service)
  add_test(NAME ${t} COMMAND ${t}_test)
  # fill new and freed heap memory with garbage, so reading memory nobody wrote shows up as a failure
  set_tests_properties(${t} PROPERTIES ENVIRONMENT "MallocScribble=1;MALLOC_PERTURB_=165")
endforeach()
add_executable(voiceguard_test tests/voiceguard_test.cpp)
target_link_libraries(voiceguard_test PRIVATE puddle_service)
add_test(NAME voiceguard COMMAND voiceguard_test)

add_executable(pools_test tests/pools_test.cpp)
target_link_libraries(pools_test PRIVATE puddle_service)
target_include_directories(pools_test PRIVATE ${EZP2P_LIBS}/common/tests)
add_test(NAME pools COMMAND pools_test)
add_executable(locked_test tests/locked_test.cpp)
target_link_libraries(locked_test PRIVATE puddle_service)
add_test(NAME locked COMMAND locked_test)
# call and groupcall skip (77) when built without libdatachannel
set_tests_properties(call groupcall PROPERTIES SKIP_RETURN_CODE 77)
# The Puddle Protocol's vectors, from the submodule third_party/protocol (or PUDDLE_PROTOCOL_DIR)
target_compile_definitions(protocol_vectors_test PRIVATE PUDDLE_PROTOCOL_DIR="${EZP2P_LIBS}")
endif()

# No test touches the system keychain of whoever runs it (platform/keychain.h): keyring_test tries it only when asked
# (PUDDLE_TEST_KEYCHAIN=1).
get_property(puddle_all_tests DIRECTORY PROPERTY TESTS)
if(puddle_all_tests)
  set_property(TEST ${puddle_all_tests} APPEND PROPERTY ENVIRONMENT "PUDDLE_NO_KEYCHAIN=1")
endif()

install(FILES dist/puddled.service DESTINATION share/puddle)
