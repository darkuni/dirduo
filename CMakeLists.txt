cmake_minimum_required(VERSION 3.22)
project(dirduo VERSION 0.4.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(DIRDUO_APP_ID "com.monroeworld.DirDuo")

find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets Concurrent Network Qml PrintSupport)

# KIO adds servers (SFTP, FTP, SMB, WebDAV...) and archives as folders. Without
# it DirDuo still builds and handles local files.
option(DIRDUO_WITH_KIO "Use KIO for remote locations and archives" ON)
if(DIRDUO_WITH_KIO)
    find_package(KF6KIO 6.0 QUIET)
    find_package(KF6CoreAddons 6.0 QUIET)
    if(NOT KF6KIO_FOUND OR NOT KF6CoreAddons_FOUND)
        message(WARNING "KF6 KIO not found: building without remote locations and archives")
        set(DIRDUO_WITH_KIO OFF)
    endif()
endif()
message(STATUS "DirDuo with KIO: ${DIRDUO_WITH_KIO}")

option(DIRDUO_BUILD_TESTS "Build the unit tests" ON)

# Which build this is: build-id.txt (written by CI), else git, else "local build".
set(DIRDUO_BUILD_ID "local build")
if(EXISTS "${CMAKE_SOURCE_DIR}/build-id.txt")
    file(STRINGS "${CMAKE_SOURCE_DIR}/build-id.txt" DIRDUO_BUILD_ID LIMIT_COUNT 1)
else()
    find_package(Git QUIET)
    if(GIT_FOUND)
        execute_process(COMMAND ${GIT_EXECUTABLE} log -1 --format=%h%x20%cd --date=format:%Y-%m-%d
                        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR} OUTPUT_VARIABLE _git_id
                        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _git_ok)
        if(_git_ok EQUAL 0 AND _git_id)
            set(DIRDUO_BUILD_ID "${_git_id}")
        endif()
    endif()
endif()
message(STATUS "DirDuo build: ${DIRDUO_BUILD_ID}")

add_compile_definitions(
    DIRDUO_VERSION="${PROJECT_VERSION}"
    DIRDUO_BUILD_ID="${DIRDUO_BUILD_ID}"
    DIRDUO_APP_ID="${DIRDUO_APP_ID}"
    QT_NO_KEYWORDS
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
endif()

# Paired Android devices: the list, this computer's key, and the encrypted
# client. Apart from the rest because the KIO worker (a plugin and a process
# of its own) needs just this.
find_package(OpenSSL 3.0 QUIET)
add_library(dirduo_peer STATIC
    src/core/Paths.cpp
    src/core/Devices.cpp
    src/peer/PeerClient.cpp
    src/peer/PeerDiscovery.cpp
    src/peer/PeerFiles.cpp
    src/peer/PeerServer.cpp
)
set_target_properties(dirduo_peer PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(dirduo_peer PUBLIC src)
target_link_libraries(dirduo_peer PUBLIC Qt6::Core Qt6::Network)
if(OPENSSL_FOUND)
    target_link_libraries(dirduo_peer PRIVATE OpenSSL::Crypto)
    target_compile_definitions(dirduo_peer PRIVATE DIRDUO_HAVE_OPENSSL)
else()
    message(WARNING "OpenSSL 3 not found: no pairing with Android devices")
endif()

# Core: no widgets. Everything that runs without a window lives here.
add_library(dirduo_core STATIC
    src/core/AliasManager.cpp
    src/core/FileItem.cpp
    src/core/DirLister.cpp
    src/core/FileOps.cpp
    src/core/Trash.cpp
    src/core/Job.cpp
    src/core/JobManager.cpp
    src/core/CommandParser.cpp
    src/core/CommandEngine.cpp
    src/core/Zip.cpp
    src/core/RenameEngine.cpp
    src/core/FolderSync.cpp
    src/core/Collections.cpp
    src/core/FindEngine.cpp
    src/core/Favorites.cpp
    src/core/CommandCatalog.cpp
    src/core/ImageConvert.cpp
    src/core/Attributes.cpp
    src/core/HostRun.cpp
    src/core/Executables.cpp
    src/core/SelfUpdate.cpp
    src/core/Sharing.cpp
    src/core/Servers.cpp
    src/core/ScriptRunner.cpp
    src/core/Apps.cpp
    src/core/Prefs.cpp
    src/core/KeyMap.cpp
    src/core/SavedFilters.cpp
    src/core/TabGroups.cpp
    src/core/ContextMenus.cpp
    src/core/FileIndex.cpp
    src/core/FileTags.cpp
    src/core/Checksum.cpp
    src/core/StatusFormat.cpp
    src/core/SteamShortcut.cpp
    src/core/Scripting.cpp
    src/core/Metadata.cpp
    src/core/Thumbnails.cpp
    src/core/History.cpp
    src/core/SelectRules.cpp
    src/core/Archive.cpp
    src/core/Condition.cpp
    src/core/DriveList.cpp
    src/core/FileKind.cpp
    src/core/LabelRules.cpp
    src/core/FolderSizes.cpp
    src/core/Location.cpp
    src/core/RemoteBackend.cpp
    src/core/RemoteBackend.h
)
target_include_directories(dirduo_core PUBLIC src)
target_link_libraries(dirduo_core PUBLIC dirduo_peer Qt6::Core Qt6::Gui Qt6::Concurrent Qt6::Qml)
find_package(ZLIB QUIET)
if(ZLIB_FOUND)
    target_link_libraries(dirduo_core PRIVATE ZLIB::ZLIB)
    target_compile_definitions(dirduo_core PRIVATE DIRDUO_HAVE_ZLIB)
endif()

# Creating and extracting archives. Optional, but the Flatpak requires it.
option(DIRDUO_REQUIRE_LIBARCHIVE "Fail when libarchive is missing" OFF)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(LIBARCHIVE QUIET IMPORTED_TARGET libarchive)
endif()
if(LIBARCHIVE_FOUND)
    target_link_libraries(dirduo_core PRIVATE PkgConfig::LIBARCHIVE)
    target_compile_definitions(dirduo_core PRIVATE DIRDUO_HAVE_LIBARCHIVE)
    message(STATUS "libarchive ${LIBARCHIVE_VERSION}: archives on")
elseif(DIRDUO_REQUIRE_LIBARCHIVE)
    message(FATAL_ERROR "libarchive not found (DIRDUO_REQUIRE_LIBARCHIVE is on)")
else()
    message(WARNING "libarchive not found: no Add to Archive or Extract")
endif()

# Music tags and photo details. Both optional: without them the columns stay
# empty (photos still get their size in pixels).
option(DIRDUO_WITH_METADATA "Read music tags (TagLib) and photo details (Exiv2) when found" ON)
if(DIRDUO_WITH_METADATA)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(TAGLIB QUIET IMPORTED_TARGET taglib)
        pkg_check_modules(EXIV2 QUIET IMPORTED_TARGET exiv2)
    endif()
    if(TAGLIB_FOUND)
        target_link_libraries(dirduo_core PRIVATE PkgConfig::TAGLIB)
        target_compile_definitions(dirduo_core PRIVATE DIRDUO_HAVE_TAGLIB)
        message(STATUS "TagLib ${TAGLIB_VERSION}: music tags on")
    else()
        message(WARNING "TagLib not found: no music tags")
    endif()
    if(EXIV2_FOUND)
        target_link_libraries(dirduo_core PRIVATE PkgConfig::EXIV2)
        target_compile_definitions(dirduo_core PRIVATE DIRDUO_HAVE_EXIV2)
        message(STATUS "Exiv2 ${EXIV2_VERSION}: photo details on")
    else()
        message(WARNING "Exiv2 not found: no camera details")
    endif()
endif()

option(DIRDUO_BUILD_UI "Build the application (off: core library and its tests only)" ON)

if(DIRDUO_BUILD_UI)
# UI: listers, displays, dialogs.
add_library(dirduo_ui STATIC
    src/ui/FileListModel.cpp
    src/ui/FileSortProxy.cpp
    src/ui/RenameDelegate.cpp
    src/ui/FolderTab.cpp
    src/ui/ThumbDelegate.cpp
    src/ui/ThumbMakers.cpp
    src/ui/BreadcrumbBar.cpp
    src/ui/FileDisplay.cpp
    src/ui/ButtonBar.cpp
    src/ui/CollisionDialog.cpp
    src/ui/ProgressWindow.cpp
    src/ui/DrivesBar.cpp
    src/ui/ToolbarStrip.cpp
    src/ui/Style.cpp
    src/ui/GroupTreeView.cpp
    src/ui/FolderFormats.cpp
    src/ui/FolderTree.cpp
    src/ui/ButtonEditor.cpp
    src/ui/CustomizeDialog.cpp
    src/ui/CommandConsole.cpp
    src/ui/AdvancedRenameDialog.cpp
    src/ui/SyncDialog.cpp
    src/ui/DuplicatesDialog.cpp
    src/ui/FindDialog.cpp
    src/ui/FavoritesDialog.cpp
    src/ui/ImageConvertDialog.cpp
    src/ui/ArchiveDialog.cpp
    src/ui/PropertiesDialog.cpp
    src/ui/Glyphs.cpp
    src/ui/ServerDialog.cpp
    src/ui/DevicesDialog.cpp
    src/ui/UpdateBar.cpp
    src/ui/OpenWithDialog.cpp
    src/ui/ViewerWindow.cpp
    src/ui/KeysPage.cpp
    src/ui/Notifier.cpp
    src/ui/IndexSearch.cpp
    src/ui/PdfDoc.cpp
    src/ui/MediaPanel.cpp
    src/ui/TagsDialog.cpp
    src/ui/ChecksumDialog.cpp
    src/ui/StatusLine.cpp
    src/ui/HistoryDialog.cpp
    src/ui/SelectDialog.cpp
    src/ui/Launch.cpp
    src/ui/MetadataPane.cpp
    src/ui/PreferencesDialog.cpp
    src/ui/ViewerPane.cpp
    src/ui/ListerWindow.cpp
    src/ui/AppContext.cpp
)
target_link_libraries(dirduo_ui PUBLIC dirduo_core Qt6::Widgets Qt6::Network Qt6::PrintSupport)
# Desktop notifications when a long job finishes. Optional.
find_package(Qt6 QUIET COMPONENTS DBus)
if(Qt6DBus_FOUND)
    target_link_libraries(dirduo_ui PUBLIC Qt6::DBus)
    target_compile_definitions(dirduo_ui PUBLIC DIRDUO_HAVE_DBUS)
endif()

# Playing music and video in the viewer pane. Optional; the Flatpak has it.
option(DIRDUO_REQUIRE_MULTIMEDIA "Fail when Qt Multimedia is missing" OFF)
find_package(Qt6 QUIET COMPONENTS Multimedia MultimediaWidgets)
if(Qt6Multimedia_FOUND AND Qt6MultimediaWidgets_FOUND)
    target_link_libraries(dirduo_ui PUBLIC Qt6::Multimedia Qt6::MultimediaWidgets)
    target_compile_definitions(dirduo_ui PUBLIC DIRDUO_HAVE_MULTIMEDIA)
    message(STATUS "Qt Multimedia: playback in the viewer on")
elseif(DIRDUO_REQUIRE_MULTIMEDIA)
    message(FATAL_ERROR "Qt Multimedia not found (DIRDUO_REQUIRE_MULTIMEDIA is on)")
endif()

# PDFs in the viewer and the viewer pane: Poppler (the Flatpak builds it), or
# Qt PDF without it. Optional.
option(DIRDUO_REQUIRE_PDF "Fail when neither Poppler nor Qt PDF is found" OFF)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(POPPLER_QT6 QUIET IMPORTED_TARGET poppler-qt6)
endif()
find_package(Qt6 QUIET COMPONENTS Pdf)
if(POPPLER_QT6_FOUND)
    target_link_libraries(dirduo_ui PUBLIC PkgConfig::POPPLER_QT6)
    target_compile_definitions(dirduo_ui PUBLIC DIRDUO_HAVE_PDF DIRDUO_HAVE_POPPLER)
    message(STATUS "Poppler ${POPPLER_QT6_VERSION}: PDFs in the viewer on")
elseif(Qt6Pdf_FOUND)
    target_link_libraries(dirduo_ui PUBLIC Qt6::Pdf)
    target_compile_definitions(dirduo_ui PUBLIC DIRDUO_HAVE_PDF DIRDUO_HAVE_QTPDF)
    message(STATUS "Qt PDF: PDFs in the viewer on")
elseif(DIRDUO_REQUIRE_PDF)
    message(FATAL_ERROR "No PDF library: neither Poppler (poppler-qt6) nor Qt PDF found (DIRDUO_REQUIRE_PDF is on)")
endif()

if(DIRDUO_WITH_KIO)
    add_library(dirduo_kio STATIC
        src/kio/KioBackend.cpp
        src/kio/RemoteJob.cpp
    )
    target_link_libraries(dirduo_kio PUBLIC dirduo_core Qt6::Widgets KF6::KIOCore KF6::KIOGui KF6::KIOWidgets KF6::CoreAddons)
    target_compile_definitions(dirduo_kio PUBLIC DIRDUO_HAVE_KIO)
    target_link_libraries(dirduo_ui PUBLIC dirduo_kio)

    # dirduo://, the paired Android devices, as a KIO worker. KIO finds it in
    # kf6/kio on the Qt plugin path.
    add_library(kio_dirduo MODULE src/kio/DeviceWorker.cpp)
    target_link_libraries(kio_dirduo PRIVATE dirduo_peer KF6::KIOCore)
    set_target_properties(kio_dirduo PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/plugins/kf6/kio)
endif()

add_executable(dirduo src/main.cpp)
target_link_libraries(dirduo PRIVATE dirduo_ui)

include(GNUInstallDirs)
install(TARGETS dirduo RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(DIRDUO_WITH_KIO)
    set(DIRDUO_QT_PLUGIN_DIR "${CMAKE_INSTALL_LIBDIR}/plugins" CACHE STRING "Where Qt looks for plugins")
    install(TARGETS kio_dirduo LIBRARY DESTINATION ${DIRDUO_QT_PLUGIN_DIR}/kf6/kio)
endif()
install(FILES data/${DIRDUO_APP_ID}.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES data/${DIRDUO_APP_ID}.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
install(FILES data/${DIRDUO_APP_ID}.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
endif()

if(DIRDUO_BUILD_TESTS)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    enable_testing()
    foreach(t aliases commandparser fileops trash jobmanager commandengine drives location listing condition rename foldersync find imageconvert metadata thumbnails history selectrules archive attributes apps filetags checksum statusformat scripting fileindex executables devices selfupdate sharing)
        add_executable(tst_${t} tests/tst_${t}.cpp)
        target_link_libraries(tst_${t} PRIVATE dirduo_core Qt6::Test)
        add_test(NAME ${t} COMMAND tst_${t})
        set_tests_properties(${t} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endforeach()

    # Shares a folder for the Android app's client: tests/remote/run-phone-client.sh
    add_executable(dirduo_shareserver tests/shareserver.cpp)
    target_link_libraries(dirduo_shareserver PRIVATE dirduo_core)

    # The archive test makes a hostile archive with libarchive itself.
    if(LIBARCHIVE_FOUND)
        target_link_libraries(tst_archive PRIVATE PkgConfig::LIBARCHIVE)
        target_compile_definitions(tst_archive PRIVATE DIRDUO_HAVE_LIBARCHIVE)
    endif()

    # The metadata test writes tags and EXIF with the libraries themselves.
    if(TAGLIB_FOUND)
        target_link_libraries(tst_metadata PRIVATE PkgConfig::TAGLIB)
        target_compile_definitions(tst_metadata PRIVATE DIRDUO_HAVE_TAGLIB)
    endif()
    if(EXIV2_FOUND)
        target_link_libraries(tst_metadata PRIVATE PkgConfig::EXIV2)
        target_compile_definitions(tst_metadata PRIVATE DIRDUO_HAVE_EXIV2)
    endif()

    if(DIRDUO_BUILD_UI)
        if(DIRDUO_WITH_KIO)
            # Needs live servers: tests/remote/run-remote-tests.sh starts them.
            add_executable(tst_remote tests/tst_remote.cpp)
            target_link_libraries(tst_remote PRIVATE dirduo_kio Qt6::Test)
            add_dependencies(tst_remote kio_dirduo)
        endif()

        add_executable(tst_ui tests/tst_ui.cpp)
        target_link_libraries(tst_ui PRIVATE dirduo_ui Qt6::Test)
        add_test(NAME ui COMMAND tst_ui)
        set_tests_properties(ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

        # Renders a lister offscreen and saves a PNG. Used to eyeball the UI without a desktop.
        add_executable(dirduo_snapshot tests/snapshot.cpp)
        target_link_libraries(dirduo_snapshot PRIVATE dirduo_ui Qt6::Test)

        # Showcase screenshots of a made-up Deck in every theme.
        add_executable(dirduo_sizzle tests/sizzle.cpp)
        target_link_libraries(dirduo_sizzle PRIVATE dirduo_ui Qt6::Test)
    endif()
endif()
