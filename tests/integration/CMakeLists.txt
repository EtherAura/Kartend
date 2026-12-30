# Integration test harness for UI-coordinator managers.
#
# Pure unit tests are not viable for managers that include ui_*.h headers
# (ApplicationManager, NavigationManager, ScrollManager, InteractionManager
# and friends) because they pull in the full MainWindow widget graph and
# cross-manager wiring. Instead, those tests run inside this single shared
# integration binary, which links every per-area kartend_<area> OBJECT lib
# directly so it sees every TU and AUTOMOC/AUTOUIC artifact already generated
# for the main executable.
#
# Add new test source files to INTEGRATION_TEST_SOURCES below. All tests share
# one binary because per-test executables would each pay the ~140-TU link cost
# of the full per-area closure declared in src/CMakeLists.txt.

set(INTEGRATION_TEST_SOURCES
  test_main.cpp
  mainwindowfixture.cpp
  mocks/mockedmainwindowfixture.cpp
  test_mainwindow_smoke.cpp
  test_menucontroller.cpp
  test_dialogcontroller.cpp
  test_scrapercontroller.cpp
  test_toolbarcontroller.cpp
  test_marqueecontroller.cpp
  test_scrolleventscontroller.cpp
  test_datauditcontroller.cpp
  test_librarytoolscontroller.cpp
  test_settingsdialog_scope.cpp
  test_applysettingsdialog.cpp
  test_applicationmanager_lifecycle.cpp
  test_playlistresync.cpp
  test_navigationmanager.cpp
  test_interactionmanager.cpp
  test_eventmanager_detailspane.cpp
  test_collectiontreepanel.cpp
  test_detailspane_coverflow.cpp
  test_settingsdialog_changes.cpp
  test_settingsdialog_navigation.cpp
  test_settingsdialog_perf.cpp
  test_scrapedialog_perf.cpp
  test_scrollmanager.cpp
  test_selectionoverlaymanager.cpp
  test_virtualcontainermanager.cpp
  test_filtermanager.cpp
  test_searchmanager.cpp
  test_selectiondisplaymanager.cpp
  test_detailspanemanager.cpp
  test_attractmanager.cpp
  test_dbeventscontroller.cpp
  test_detailpagemanager.cpp
  test_kartmanager.cpp
  test_launchflow.cpp
  test_launchericon_sidebar.cpp
  test_scanservice.cpp
)

set(INTEGRATION_TEST_HEADERS
  mainwindowfixture.h
  test_mainwindow_smoke.h
  test_menucontroller.h
  test_dialogcontroller.h
  test_scrapercontroller.h
  test_toolbarcontroller.h
  test_marqueecontroller.h
  test_scrolleventscontroller.h
  test_datauditcontroller.h
  test_librarytoolscontroller.h
  test_settingsdialog_scope.h
  test_applysettingsdialog.h
  test_applicationmanager_lifecycle.h
  test_navigationmanager.h
  test_interactionmanager.h
  test_eventmanager_detailspane.h
  test_collectiontreepanel.h
  test_detailspane_coverflow.h
  test_settingsdialog_changes.h
  test_settingsdialog_navigation.h
  test_settingsdialog_perf.h
  test_scrapedialog_perf.h
  test_scrollmanager.h
  test_selectionoverlaymanager.h
  test_virtualcontainermanager.h
  test_filtermanager.h
  test_searchmanager.h
  test_selectiondisplaymanager.h
  test_detailspanemanager.h
  test_attractmanager.h
  test_dbeventscontroller.h
  test_detailpagemanager.h
  test_kartmanager.h
  test_launchflow.h
  test_launchericon_sidebar.h
  test_scanservice.h
  test_playlistresync.h
  mocks/mockdatabasemanager.h
  mocks/mockedmainwindowfixture.h
  mocks/mocksettingsmanager.h
)

add_executable(test_integration
  ${INTEGRATION_TEST_SOURCES}
  ${INTEGRATION_TEST_HEADERS}
)

# TestKartManager also exercises the real --export-kart entry point.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_dependencies(test_integration kartend)
  set_property(SOURCE test_kartmanager.cpp APPEND PROPERTY COMPILE_DEFINITIONS
    KARTEND_EXECUTABLE="$<TARGET_FILE:kartend>")
endif()

# Each per-area OBJECT lib publishes its own PUBLIC include directories,
# compile definitions, and Qt link dependencies through the inter-area DAG
# declared in src/CMakeLists.txt, so listing every area pulls in the full
# include + Qt surface. OBJECT libs don't propagate through
# INTERFACE_LINK_LIBRARIES, so the executable + this binary both list every
# area directly (matches kartend's link line in the top-level CMakeLists).
target_link_libraries(test_integration
  PRIVATE
    ${KARTEND_AREA_LIBS}
    Qt6::Test
)
target_link_options(test_integration PRIVATE ${KARTEND_LTO_LINK_OPTIONS})

# AUTOUIC generates ui_*.h headers next to the consuming target's autogen
# directory. With the per-area OBJECT lib split, each area that owns a
# matching .ui file produces its own autogen include path: kartend_chrome
# for itemwidget.ui, kartend_core for mainwindow.ui, kartend_ui for every
# settings panel .ui under src/ui/dialogs/settings/, and detailspane.ui under
# src/ui/widgets/panes/. The integration test pulls headers (itemwidget.h,
# mainwindow.h, settingsdialog.h, detailspane.h) that #include those
# generated ui_*.h files, so all four autogen include dirs are needed.
target_include_directories(test_integration PRIVATE
  ${CMAKE_BINARY_DIR}/kartend_chrome_autogen/include
  ${CMAKE_BINARY_DIR}/kartend_core_autogen/include
  ${CMAKE_BINARY_DIR}/kartend_ui_autogen/include
  ${CMAKE_CURRENT_SOURCE_DIR}
)

# AUTOMOC/AUTOUIC are inherited from the top-level CMakeLists.txt
# (CMAKE_AUTOMOC/CMAKE_AUTOUIC are ON globally), so test_main.cpp can declare
# QObject-derived test classes without manual moc invocations. Search paths
# for AUTOUIC are also already configured at the top level.

# Register one ctest entry per test class (Kartend-40hxp). Every entry runs the
# same shared binary with a class-name selector (see kSuites in test_main.cpp)
# so `ctest -j` parallelizes across classes and a failure names the class
# instead of one opaque "Integration" result. Keep this list in sync with
# kSuites in test_main.cpp.
set(INTEGRATION_TEST_CLASSES
  TestMainWindowSmoke
  TestPlaylistResync
  TestMenuController
  TestDialogController
  TestScraperController
  TestToolbarController
  TestMarqueeController
  TestScrollEventsController
  TestDatAuditController
  TestLibraryToolsController
  TestSettingsDialogScope
  TestApplySettingsDialog
  TestApplicationManagerLifecycle
  TestNavigationManager
  TestInteractionManager
  TestDbEventsController
  TestEventManagerDetailsPane
  TestCollectionTreePanel
  TestLauncherIconSidebar
  TestDetailsPaneCoverflow
  TestSettingsDialogChanges
  TestSettingsDialogNavigation
  TestSettingsDialogPerf
  TestScrapeDialogPerf
  TestScrollManager
  TestSelectionOverlayManager
  TestVirtualContainerManager
  TestFilterManager
  TestSearchManager
  TestSelectionDisplayManager
  TestDetailsPaneManager
  TestAttractManager
  TestDetailPageManager
  TestKartManager
  TestScanService
  # TestLaunchFlow's harness writes the per-item launcher script in a
  # platform-appropriate form: a #!/bin/sh script on POSIX, a .cmd batch on
  # Windows (Kartend-mhgzq). Registered on all platforms; the Windows leg
  # exercises QProcess .cmd handling + LaunchManager launch semantics.
  TestLaunchFlow
)
foreach(_integration_class IN LISTS INTEGRATION_TEST_CLASSES)
  add_test(NAME Integration.${_integration_class}
           COMMAND test_integration ${_integration_class})
endforeach()

# The tree panel's icon geometry is dpr-sensitive (2026-08-17: a unit-mixing
# class of bug only shows on scaled displays), so its pixel tests also run
# at a forced 2x scale factor. Kept to this one suite — the rest of the
# integration binary is dpr-agnostic and doubling every entry would pad the
# suite for nothing.
add_test(NAME Integration.TestCollectionTreePanel.Scale2
         COMMAND test_integration TestCollectionTreePanel)
set_tests_properties(Integration.TestCollectionTreePanel.Scale2
                     PROPERTIES ENVIRONMENT "QT_SCALE_FACTOR=2")

# Kartend-kkeur: give the integration test its own HOME so QStandardPaths test
# mode (~/.qttest) is isolated from the unit tests under `ctest -j`. Mirrors
# the per-test HOME loop at the end of tests/CMakeLists.txt — that loop only
# sees tests registered in that directory, not this subdirectory's.
#
# Explicit TIMEOUT, higher than the 300s unit-test default in
# tests/CMakeLists.txt: each class boots the full MainWindow fixture (and
# TestLaunchFlow additionally round-trips launcher subprocesses), so these are
# the legitimately slow suites — but 900s still converts a hang into one named
# red test instead of a consumed job budget.
get_property(_kartend_integration_tests DIRECTORY PROPERTY TESTS)
foreach(_test IN LISTS _kartend_integration_tests)
  set(_test_home "${CMAKE_BINARY_DIR}/test-homes/${_test}")
  file(MAKE_DIRECTORY "${_test_home}")
  set_property(TEST ${_test} APPEND PROPERTY ENVIRONMENT "HOME=${_test_home}")
  if (WIN32)
    # On Windows QStandardPaths ignores HOME: test-mode locations derive from
    # APPDATA / LOCALAPPDATA (and USERPROFILE feeds QDir::home). Mirror the
    # per-test override block in tests/CMakeLists.txt so the planned
    # `ctest -j` rollout keeps the integration classes isolated from the unit
    # tests (and from each other) on Windows too.
    set_property(TEST ${_test} APPEND PROPERTY ENVIRONMENT
      "APPDATA=${_test_home}/AppData/Roaming"
      "LOCALAPPDATA=${_test_home}/AppData/Local"
      "USERPROFILE=${_test_home}")
  endif()
  set_property(TEST ${_test} PROPERTY TIMEOUT 900)
endforeach()
