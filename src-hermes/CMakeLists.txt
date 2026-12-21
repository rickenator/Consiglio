cmake_minimum_required(VERSION 3.16)
project(ConsiglioHermes VERSION 0.2.3 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# Sources are UTF-8 (UI strings use …, ·, —); MSVC needs to be told.
if(MSVC)
    add_compile_options(/utf-8)
endif()

find_package(Qt5 REQUIRED COMPONENTS Core Gui Widgets Svg Sql Network Test)

# ─── ACP backend + command catalog (no widgets; shared by app and tests) ───
add_library(HermesAcp STATIC
    src/acpclient.cpp
    src/acpclient.h
    src/acptransport.cpp
    src/acptransport.h
    src/commandcatalog.cpp
    src/commandcatalog.h
    src/hermessetup.cpp
    src/hermessetup.h
    src/hermesremote.cpp
    src/hermesremote.h
    src/hostmanager.cpp
    src/hostmanager.h
    src/locations.cpp
    src/locations.h
    src/localmodel.cpp
    src/localmodel.h
    src/appsandbox.cpp
    src/appsandbox.h
    src/confighistory.cpp
    src/confighistory.h
    src/sessioncatalog.cpp
    src/sessioncatalog.h
)
target_include_directories(HermesAcp PUBLIC src)
target_compile_definitions(HermesAcp PUBLIC CONSIGLIO_HERMES_VERSION="${PROJECT_VERSION}")
target_link_libraries(HermesAcp PUBLIC Qt5::Core Qt5::Sql Qt5::Network)

# ─── UI library (everything but main(); linked by the app, GUI tests and the
#     screenshot tour) ─────────────────────────────────────────────────────
add_library(HermesUi STATIC
    resources/hermes.qrc
    src/uiutil.cpp
    src/uiutil.h
    src/theme.cpp
    src/theme.h
    src/syntax.cpp
    src/syntax.h
    src/media.cpp
    src/media.h
    src/spellcheck.cpp
    src/spellcheck.h
    src/chatpane.cpp
    src/chatpane.h
    src/commandpalette.cpp
    src/commandpalette.h
    src/commanddialog.cpp
    src/commanddialog.h
    src/commandui.cpp
    src/commandui.h
    src/commandhost.cpp
    src/commandhost.h
    src/commandlive.cpp
    src/commandlivehosts.cpp
    src/commandlivehosts.h
    src/hermescli.cpp
    src/hermescli.h
    src/hermesconfig.cpp
    src/hermesconfig.h
    src/localprovider.cpp
    src/localprovider.h
    src/providerstate.cpp
    src/providerstate.h
    src/localproviderpanel.cpp
    src/localproviderpanel.h
    src/settingsdialog.cpp
    src/settingsdialog.h
    src/sessionrail.cpp
    src/sessionrail.h
    src/sessionmetrics.cpp
    src/sessionmetrics.h
    src/sparkline.cpp
    src/sparkline.h
    src/filepicker.cpp
    src/filepicker.h
    src/filescanner.cpp
    src/filescanner.h
    src/remotemount.cpp
    src/remotemount.h
    src/filepane.cpp
    src/filepane.h
    src/workspacepicker.cpp
    src/workspacepicker.h
    src/fontsettings.cpp
    src/fontsettings.h
    src/mainwindow.cpp
    src/mainwindow.h
    src/hermessetupdialog.cpp
    src/hermessetupdialog.h
    src/installprocess.cpp
    src/installprocess.h
)
target_include_directories(HermesUi PUBLIC src)
target_link_libraries(HermesUi PUBLIC Qt5::Core Qt5::Gui Qt5::Widgets Qt5::Svg Qt5::Network HermesAcp)

# Optional inline video playback. Present in the standard Qt 5 desktop builds;
# when absent the app still builds and shows a poster/open-externally card.
find_package(Qt5 QUIET COMPONENTS Multimedia MultimediaWidgets)
if(TARGET Qt5::Multimedia AND TARGET Qt5::MultimediaWidgets)
    set(CONSIGLIO_HAS_MULTIMEDIA 1)
    target_compile_definitions(HermesUi PUBLIC CONSIGLIO_HAS_MULTIMEDIA=1)
    target_link_libraries(HermesUi PUBLIC Qt5::Multimedia Qt5::MultimediaWidgets)
    message(STATUS "Inline video playback: Qt5Multimedia enabled")
else()
    message(STATUS "Inline video playback: Qt5Multimedia not found — video shows a fallback card")
endif()

# ─── Main application ──────────────────────────────────────────────────────
set(APP_PLATFORM_SOURCES)
if(APPLE)
    set(MACOSX_BUNDLE_ICON_FILE ConsiglioHermes.icns)
    set(APP_PLATFORM_SOURCES resources/ConsiglioHermes.icns)
    set_source_files_properties(resources/ConsiglioHermes.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
elseif(WIN32)
    set(APP_PLATFORM_SOURCES resources/ConsiglioHermes.rc)
endif()
add_executable(ConsiglioHermes WIN32 MACOSX_BUNDLE src/main.cpp ${APP_PLATFORM_SOURCES})
target_link_libraries(ConsiglioHermes PRIVATE HermesUi)
set_target_properties(ConsiglioHermes PROPERTIES
    MACOSX_BUNDLE_BUNDLE_NAME "Consiglio Hermes"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.rickenator.consiglio.hermes"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_COPYRIGHT "Consiglio contributors")

# ─── Install + packaging ───────────────────────────────────────────────────
# Only the client is installed. The packages carry no maintainer scripts:
# nothing installs, updates or touches Hermes Agent or ~/.hermes at install
# time. Hermes is detected (read-only) on first launch and the user decides.
include(GNUInstallDirs)
if(APPLE)
    install(TARGETS ConsiglioHermes BUNDLE DESTINATION .)
else()
    install(TARGETS ConsiglioHermes RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
if(UNIX AND NOT APPLE)
    install(FILES resources/consiglio-hermes.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES resources/logo.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
            RENAME consiglio-hermes.svg)
    install(FILES resources/consiglio-hermes.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps)
endif()

set(CPACK_PACKAGE_NAME "consiglio-hermes")
set(CPACK_PACKAGE_VENDOR "Consiglio")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Native desktop client for the Hermes Agent")
set(CPACK_PACKAGE_CONTACT "Consiglio <rickenator@users.noreply.github.com>")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/rickenator/Consiglio")
set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_STRIP_FILES ON)
include(CPack)

# ─── Tests ─────────────────────────────────────────────────────────────────
enable_testing()
set(FAKE_ACP "${CMAKE_CURRENT_SOURCE_DIR}/tests/fake_hermes_acp.py")

add_executable(test_acpclient tests/test_acpclient.cpp)
target_link_libraries(test_acpclient PRIVATE Qt5::Core Qt5::Test HermesAcp)
target_compile_definitions(test_acpclient PRIVATE FAKE_ACP_SCRIPT="${FAKE_ACP}")
add_test(NAME AcpClientTests COMMAND test_acpclient)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_commandcatalog.cpp")
    add_executable(test_commandcatalog tests/test_commandcatalog.cpp)
    target_link_libraries(test_commandcatalog PRIVATE Qt5::Test HermesUi)
    target_compile_definitions(test_commandcatalog PRIVATE FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    add_test(NAME CommandCatalogTests COMMAND test_commandcatalog)
    set_tests_properties(CommandCatalogTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_commandui.cpp")
    add_executable(test_commandui tests/test_commandui.cpp)
    target_link_libraries(test_commandui PRIVATE Qt5::Test HermesUi)
    add_test(NAME CommandUiTests COMMAND test_commandui)
    set_tests_properties(CommandUiTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mainwindow.cpp")
    add_executable(test_mainwindow tests/test_mainwindow.cpp)
    target_link_libraries(test_mainwindow PRIVATE Qt5::Test HermesUi)
    target_compile_definitions(test_mainwindow PRIVATE FAKE_ACP_SCRIPT="${FAKE_ACP}")
    add_test(NAME MainWindowTests COMMAND test_mainwindow)
    set_tests_properties(MainWindowTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

add_executable(test_hermessetup tests/test_hermessetup.cpp)
target_link_libraries(test_hermessetup PRIVATE Qt5::Test HermesUi)
add_test(NAME HermesSetupTests COMMAND test_hermessetup)
set_tests_properties(HermesSetupTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_localprovider tests/test_localprovider.cpp)
target_link_libraries(test_localprovider PRIVATE Qt5::Test Qt5::Network HermesUi)
target_compile_definitions(test_localprovider PRIVATE FAKE_ACP_SCRIPT="${FAKE_ACP}")
add_test(NAME LocalProviderTests COMMAND test_localprovider)
set_tests_properties(LocalProviderTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_providerstate tests/test_providerstate.cpp)
target_link_libraries(test_providerstate PRIVATE Qt5::Test Qt5::Network HermesUi)
target_compile_definitions(test_providerstate PRIVATE FAKE_ACP_SCRIPT="${FAKE_ACP}")
add_test(NAME ProviderStateTests COMMAND test_providerstate)
set_tests_properties(ProviderStateTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_sessioncatalog tests/test_sessioncatalog.cpp)
target_link_libraries(test_sessioncatalog PRIVATE Qt5::Test Qt5::Sql HermesAcp)
add_test(NAME SessionCatalogTests COMMAND test_sessioncatalog)

add_executable(test_appsandbox tests/test_appsandbox.cpp)
target_link_libraries(test_appsandbox PRIVATE Qt5::Test HermesAcp)
add_test(NAME AppSandboxTests COMMAND test_appsandbox)

# The ACP and main-window suites drive the fake agent through a POSIX shell
# wrapper, so they are labelled and skipped on Windows CI.
set_tests_properties(AcpClientTests PROPERTIES LABELS posix)
if(TARGET test_mainwindow)
    set_tests_properties(MainWindowTests PROPERTIES LABELS posix)
endif()

add_executable(test_sessionmetrics tests/test_sessionmetrics.cpp)
target_link_libraries(test_sessionmetrics PRIVATE Qt5::Test HermesUi)
add_test(NAME SessionMetricsTests COMMAND test_sessionmetrics)
set_tests_properties(SessionMetricsTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_filescanner tests/test_filescanner.cpp)
target_link_libraries(test_filescanner PRIVATE Qt5::Test HermesUi)
add_test(NAME FileScannerTests COMMAND test_filescanner)
set_tests_properties(FileScannerTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_localmodel tests/test_localmodel.cpp)
target_link_libraries(test_localmodel PRIVATE Qt5::Test HermesAcp)
add_test(NAME LocalModelTests COMMAND test_localmodel)

add_executable(test_hostmanager tests/test_hostmanager.cpp)
target_link_libraries(test_hostmanager PRIVATE Qt5::Test HermesAcp)
add_test(NAME HostManagerTests COMMAND test_hostmanager)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_locations.cpp")
    add_executable(test_locations tests/test_locations.cpp)
    target_link_libraries(test_locations PRIVATE Qt5::Test HermesUi)
    add_test(NAME LocationsTests COMMAND test_locations)
    set_tests_properties(LocationsTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" LABELS posix)
endif()

add_executable(test_hermesremote tests/test_hermesremote.cpp)
target_link_libraries(test_hermesremote PRIVATE Qt5::Test HermesAcp)
add_test(NAME HermesRemoteTests COMMAND test_hermesremote)

add_executable(setuptour tests/setuptour.cpp)
target_link_libraries(setuptour PRIVATE Qt5::Test HermesUi)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_syntax.cpp")
    add_executable(test_syntax tests/test_syntax.cpp)
    target_link_libraries(test_syntax PRIVATE Qt5::Test HermesUi)
    add_test(NAME SyntaxTests COMMAND test_syntax)
    set_tests_properties(SyntaxTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_confighistory.cpp")
    add_executable(test_confighistory tests/test_confighistory.cpp)
    target_link_libraries(test_confighistory PRIVATE Qt5::Test HermesUi)
    target_compile_definitions(test_confighistory PRIVATE FAKE_ACP_SCRIPT="${FAKE_ACP}")
    add_test(NAME ConfigHistoryTests COMMAND test_confighistory)
    set_tests_properties(ConfigHistoryTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_spellcheck.cpp")
    add_executable(test_spellcheck tests/test_spellcheck.cpp)
    target_link_libraries(test_spellcheck PRIVATE Qt5::Test HermesUi)
    add_test(NAME SpellCheckTests COMMAND test_spellcheck)
    set_tests_properties(SpellCheckTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_media.cpp")
    add_executable(test_media tests/test_media.cpp)
    target_link_libraries(test_media PRIVATE Qt5::Test HermesUi)
    target_compile_definitions(test_media PRIVATE FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    add_test(NAME MediaTests COMMAND test_media)
    set_tests_properties(MediaTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

# Offscreen screenshot tour (not a test; run manually / in CI artifacts).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/uitour.cpp")
    add_executable(uitour tests/uitour.cpp)
    target_link_libraries(uitour PRIVATE Qt5::Test HermesUi)
    target_compile_definitions(uitour PRIVATE FAKE_ACP_SCRIPT="${FAKE_ACP}")
endif()
