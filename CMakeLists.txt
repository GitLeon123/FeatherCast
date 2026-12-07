cmake_minimum_required(VERSION 3.22)

if(NOT WIN32)
  message(FATAL_ERROR "FeatherCast Native is a Windows-only Win32 application.")
endif()

project(FeatherCastNative VERSION 0.13.0 LANGUAGES C CXX RC)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# FeatherCast is distributed as a self-contained native launcher. Keep every
# project target on the static MSVC runtime so the installer and portable ZIP
# do not depend on a separately installed Visual C++ Redistributable.
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY
      "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  # Release optimization: function/data-level linking, string pooling, inline
  # COMDAT stripping, and whole-program optimization (LTCG) so /OPT:REF /OPT:ICF
  # can dead-strip unused SQLite/STL subsystems and minimize exe & working-set footprint.
  add_compile_options(
    "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:/Gy>"
    "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:/Gw>"
    "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:/GF>"
    "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:/Zc:inline>"
    "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:/GL>"
  )
  set(CMAKE_STATIC_LINKER_FLAGS_RELEASE "${CMAKE_STATIC_LINKER_FLAGS_RELEASE} /LTCG")
  add_link_options("$<$<CONFIG:Release>:/LTCG>")
endif()

option(FEATHERCAST_WARNINGS_AS_ERRORS "Treat FeatherCast project warnings as errors" OFF)
set(FEATHERCAST_EXPECTED_PUBLISHER "" CACHE STRING "Expected Authenticode publisher subject")
set(FEATHERCAST_ALLOWED_SIGNER_THUMBPRINTS "" CACHE STRING
    "Semicolon-separated SHA-256 Authenticode signer certificate thumbprints")

function(feathercast_apply_project_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /FS)
    if(FEATHERCAST_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE /WX)
    endif()
  endif()
endfunction()

set(FEATHERCAST_ICON "${CMAKE_CURRENT_SOURCE_DIR}/build/icon.ico")
set(FEATHERCAST_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/native/app.manifest")
configure_file(native/FeatherCast.rc.in native/FeatherCast.rc @ONLY)
configure_file(native/src/version.hpp.in generated/version.hpp @ONLY)

add_library(FeatherCastSQLite STATIC
  third_party/sqlite/sqlite3.c
)

target_include_directories(FeatherCastSQLite PUBLIC third_party/sqlite)

target_compile_definitions(FeatherCastSQLite PRIVATE
  SQLITE_ENABLE_FTS5
  SQLITE_OMIT_LOAD_EXTENSION
  SQLITE_THREADSAFE=1
  SQLITE_DEFAULT_CACHE_SIZE=-512
  SQLITE_DEFAULT_MEMSTATUS=0
  SQLITE_TEMP_STORE=2
  SQLITE_DQS=0
  SQLITE_DEFAULT_WAL_SYNCHRONOUS=1
  SQLITE_LIKE_DOESNT_MATCH_BLOBS
  SQLITE_MAX_EXPR_DEPTH=0
  SQLITE_OMIT_DECLTYPE
  SQLITE_OMIT_DEPRECATED
  SQLITE_OMIT_SHARED_CACHE
  SQLITE_OMIT_TCL_VARIABLE
  SQLITE_OMIT_TRACE
)

add_library(FeatherCastRuntime STATIC
  native/src/runtime.cpp
  native/src/timer_service.cpp
  native/src/persistence_service.cpp
  native/src/search_coordinator.cpp
  native/src/search_pipeline.cpp
  native/src/discovery_service.cpp
  native/src/command_catalog.cpp
  native/src/capability_catalog.cpp
  native/src/settings_catalog.cpp
  native/src/background_services.cpp
  native/src/capture_service.cpp
  native/src/screenshot_rasterizer.cpp
  native/src/network_client.cpp
  native/src/file_content.cpp
  native/src/file_index_service.cpp
  native/src/file_search_service.cpp
  native/src/game_discovery.cpp
  native/src/preview_service.cpp
  native/src/library.cpp
  native/src/snippets_io.cpp
  native/src/phone_crypto.cpp
  native/src/phone_service.cpp
  native/src/phone_screen_playback.cpp
)

target_include_directories(FeatherCastRuntime PUBLIC native/src)
target_compile_definitions(FeatherCastRuntime PUBLIC
  UNICODE
  _UNICODE
  NOMINMAX
  WIN32_LEAN_AND_MEAN
)
target_link_libraries(FeatherCastRuntime PUBLIC
  FeatherCastSQLite
  advapi32
  crypt32
  d3d11
  dxgi
  gdi32
  mfplat
  mfreadwrite
  mfuuid
  wmcodecdspuuid
  ole32
  shell32
  windowsapp
  windowscodecs
  winhttp
  ws2_32
  bcrypt
  iphlpapi
)

add_library(FeatherCastUi STATIC
  native/src/ui.cpp
  native/src/result_icons.cpp
  native/src/library_ui.cpp
  native/src/phone_ui.cpp
  native/src/phone_screen_ui.cpp
)

# Vendored MIT QR code encoder; kept out of the project warning policy.
add_library(FeatherCastQrCode STATIC third_party/qrcodegen/qrcodegen.cpp)
target_include_directories(FeatherCastQrCode PUBLIC third_party/qrcodegen)

target_include_directories(FeatherCastUi PUBLIC native/src)
target_compile_definitions(FeatherCastUi PUBLIC
  UNICODE
  _UNICODE
  NOMINMAX
  WIN32_LEAN_AND_MEAN
)
target_link_libraries(FeatherCastUi PUBLIC FeatherCastRuntime FeatherCastQrCode d2d1 dwrite dwmapi shlwapi windowscodecs oleacc uiautomationcore uuid comctl32 uxtheme)

add_executable(FeatherCast WIN32
  native/src/main.cpp
  native/src/audio_volume.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/native/FeatherCast.rc
  ${FEATHERCAST_MANIFEST}
)

add_executable(FeatherCastPluginHost
  native/src/plugin_host.cpp
)

add_executable(InputBroker WIN32
  native/src/input_broker.cpp
  native/src/input_broker_task.cpp
  native/broker.manifest
)

target_compile_definitions(FeatherCast PRIVATE
  UNICODE
  _UNICODE
  NOMINMAX
  WIN32_LEAN_AND_MEAN
)

target_include_directories(FeatherCast PRIVATE native/src "${CMAKE_CURRENT_BINARY_DIR}/generated")

target_compile_definitions(FeatherCastPluginHost PRIVATE
  UNICODE
  _UNICODE
  NOMINMAX
  WIN32_LEAN_AND_MEAN
)

target_include_directories(FeatherCastPluginHost PRIVATE native/src)

target_compile_definitions(InputBroker PRIVATE
  UNICODE
  _UNICODE
  NOMINMAX
  WIN32_LEAN_AND_MEAN
)

target_include_directories(InputBroker PRIVATE native/src)
target_link_libraries(InputBroker PRIVATE advapi32 user32 ole32 oleaut32 taskschd)
target_sources(FeatherCast PRIVATE native/src/input_broker_task.cpp)
target_link_libraries(FeatherCast PRIVATE taskschd)
if(MSVC)
  target_link_libraries(InputBroker PRIVATE delayimp)
  target_link_options(InputBroker PRIVATE
    "/MANIFESTUAC:level='asInvoker' uiAccess='false'"
    "/DELAYLOAD:ole32.dll"
    "/DELAYLOAD:oleaut32.dll"
  )
endif()

target_link_libraries(FeatherCast PRIVATE
  FeatherCastRuntime
  FeatherCastUi
  FeatherCastSQLite
  d2d1
  d3d11
  dxgi
  dcomp
  dwrite
  windowscodecs
  shell32
  shlwapi
  ole32
  oleaut32
  oleacc
  uuid
  propsys
  dwmapi
  comctl32
  advapi32
  imm32
  normaliz
  powrprof
  wintrust
  crypt32
)
if(MSVC)
  # Defer loading feature-gated and graphics/accessibility system DLLs until
  # actually used, keeping hidden-idle working set and startup DLL load cost low.
  target_link_libraries(FeatherCast PRIVATE delayimp)
  target_link_options(FeatherCast PRIVATE
    "/DELAYLOAD:mfplat.dll"
    "/DELAYLOAD:mfreadwrite.dll"
    "/DELAYLOAD:winhttp.dll"
    "/DELAYLOAD:wintrust.dll"
    "/DELAYLOAD:ws2_32.dll"
    "/DELAYLOAD:iphlpapi.dll"
    "/DELAYLOAD:powrprof.dll"
    "/DELAYLOAD:d2d1.dll"
    "/DELAYLOAD:d3d11.dll"
    "/DELAYLOAD:dcomp.dll"
    "/DELAYLOAD:DWrite.dll"
    "/DELAYLOAD:dwmapi.dll"
    "/DELAYLOAD:OLEACC.dll"
    "/DELAYLOAD:ext-ms-win-uiacore-l1-1-0.dll"
    "/DELAYLOAD:ext-ms-win-uiacore-l1-1-1.dll"
    "/DELAYLOAD:COMDLG32.dll"
    "/DELAYLOAD:COMCTL32.dll"
    "/DELAYLOAD:UxTheme.dll"
    "/DELAYLOAD:CRYPT32.dll"
    "/DELAYLOAD:bcrypt.dll"
    "/DELAYLOAD:IMM32.dll"
    "/DELAYLOAD:Normaliz.dll"
    "/DELAYLOAD:OLEAUT32.dll"
    "/DELAYLOAD:api-ms-win-core-winrt-l1-1-0.dll"
    "/DELAYLOAD:api-ms-win-core-winrt-error-l1-1-1.dll"
  )
endif()

# Shipped executables keep full PDBs in Release (CI archives them for crash
# analysis). /DEBUG switches the linker to /OPT:NOREF,NOICF, so restore both.
function(feathercast_enable_release_symbols target)
  if(MSVC)
    target_compile_options(${target} PRIVATE "$<$<CONFIG:Release>:/Zi>")
    target_link_options(${target} PRIVATE
      "$<$<CONFIG:Release>:/DEBUG:FULL>"
      "$<$<CONFIG:Release>:/OPT:REF>"
      "$<$<CONFIG:Release>:/OPT:ICF>"
    )
  endif()
endfunction()

# Version metadata for the helper executables (FeatherCast.rc covers the app).
function(feathercast_add_version_resource target description)
  set(FEATHERCAST_FILE_DESCRIPTION "${description}")
  set(FEATHERCAST_INTERNAL_NAME "${target}")
  set(FEATHERCAST_ORIGINAL_FILENAME "${target}.exe")
  set(version_rc "${CMAKE_CURRENT_BINARY_DIR}/native/${target}.version.rc")
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/native/version.rc.in" "${version_rc}" @ONLY)
  target_sources(${target} PRIVATE "${version_rc}")
endfunction()

if(MSVC)
  target_compile_options(FeatherCast PRIVATE /bigobj)
endif()
feathercast_enable_release_symbols(FeatherCast)
feathercast_enable_release_symbols(FeatherCastPluginHost)
feathercast_enable_release_symbols(InputBroker)
feathercast_add_version_resource(FeatherCastPluginHost "FeatherCast plugin host")
feathercast_add_version_resource(InputBroker "FeatherCast input broker")

add_executable(FeatherCastCoreTests
  native/tests/core_tests.cpp
)

add_executable(FeatherCastImprovementTests native/tests/improvement_tests.cpp)
target_link_libraries(FeatherCastImprovementTests PRIVATE FeatherCastRuntime)
feathercast_apply_project_warnings(FeatherCastImprovementTests)
add_test(NAME FeatherCastImprovementTests COMMAND FeatherCastImprovementTests)

add_library(FeatherCastTestExtension SHARED
  native/tests/test_extension.cpp
)

add_library(FeatherCastV1TestExtension SHARED
  native/tests/test_extension.cpp
)

add_library(FeatherCastBadApiExtension SHARED
  native/tests/test_extension.cpp
)

add_executable(FeatherCastPluginHostTests
  native/tests/plugin_host_tests.cpp
)

add_executable(FeatherCastSearchBenchmarks
  native/tests/search_benchmarks.cpp
)

add_executable(FeatherCastFileSearchBenchmarks
  native/tests/file_search_benchmarks.cpp
)

add_executable(FeatherCastSettingsExecutorTests
  native/tests/settings_executor_tests.cpp
)

add_executable(FeatherCastStorageTrustTests
  native/tests/storage_trust_tests.cpp
)

add_executable(FeatherCastInteractionStateTests
  native/tests/interaction_state_tests.cpp
)

add_executable(FeatherCastUiEventQueueTests
  native/tests/ui_event_queue_tests.cpp
)

add_executable(FeatherCastPerformanceGovernorTests
  native/tests/performance_governor_tests.cpp
)

add_executable(FeatherCastPerformanceSelfTest
  native/tests/performance_self_test.cpp
)

add_executable(FeatherCastPersistenceServiceTests
  native/tests/persistence_service_tests.cpp
)

add_executable(FeatherCastSearchCoordinatorTests
  native/tests/search_coordinator_tests.cpp
)

add_executable(FeatherCastDiscoveryServiceTests
  native/tests/discovery_service_tests.cpp
)

add_executable(FeatherCastCatalogUiStateTests
  native/tests/catalog_ui_state_tests.cpp
)

add_executable(FeatherCastBackgroundServicesTests
  native/tests/background_services_tests.cpp
)

add_executable(FeatherCastRuntimeLifecycleTests
  native/tests/runtime_lifecycle_tests.cpp
)

add_executable(FeatherCastProductivityPackTests
  native/tests/productivity_pack_tests.cpp
)

add_executable(FeatherCastLibraryTests
  native/tests/library_tests.cpp
)

add_executable(FeatherCastSearchFilesTests
  native/tests/search_files_tests.cpp
)

add_executable(FeatherCastGameDiscoveryTests
  native/tests/game_discovery_tests.cpp
)

target_include_directories(FeatherCastCoreTests PRIVATE native/src "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(FeatherCastCoreTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(FeatherCastCoreTests PRIVATE FeatherCastSQLite advapi32 bcrypt normaliz wintrust crypt32)

target_include_directories(FeatherCastTestExtension PRIVATE native/src)
target_include_directories(FeatherCastV1TestExtension PRIVATE native/src)
target_include_directories(FeatherCastBadApiExtension PRIVATE native/src)
target_include_directories(FeatherCastPluginHostTests PRIVATE native/src)
target_include_directories(FeatherCastSearchBenchmarks PRIVATE native/src)
target_include_directories(FeatherCastFileSearchBenchmarks PRIVATE native/src third_party/sqlite)
target_include_directories(FeatherCastSettingsExecutorTests PRIVATE native/src)
target_include_directories(FeatherCastStorageTrustTests PRIVATE native/src third_party/sqlite)
target_include_directories(FeatherCastInteractionStateTests PRIVATE native/src)
target_include_directories(FeatherCastUiEventQueueTests PRIVATE native/src)
target_include_directories(FeatherCastPerformanceGovernorTests PRIVATE native/src)
target_include_directories(FeatherCastPerformanceSelfTest PRIVATE native/src)
target_include_directories(FeatherCastPersistenceServiceTests PRIVATE native/src third_party/sqlite)
target_include_directories(FeatherCastSearchCoordinatorTests PRIVATE native/src)
target_include_directories(FeatherCastDiscoveryServiceTests PRIVATE native/src)
target_include_directories(FeatherCastCatalogUiStateTests PRIVATE native/src)
target_include_directories(FeatherCastBackgroundServicesTests PRIVATE native/src)
target_include_directories(FeatherCastRuntimeLifecycleTests PRIVATE native/src third_party/sqlite)
target_include_directories(FeatherCastProductivityPackTests PRIVATE native/src)
target_include_directories(FeatherCastLibraryTests PRIVATE native/src)
target_include_directories(FeatherCastSearchFilesTests PRIVATE native/src third_party/sqlite)
target_include_directories(FeatherCastGameDiscoveryTests PRIVATE native/src)

target_compile_definitions(FeatherCastV1TestExtension PRIVATE FEATHERCAST_TEST_API_VERSION=1)
target_compile_definitions(FeatherCastBadApiExtension PRIVATE FEATHERCAST_TEST_BAD_API)
target_compile_definitions(FeatherCastPluginHostTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastSearchBenchmarks PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastFileSearchBenchmarks PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastSettingsExecutorTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastStorageTrustTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastInteractionStateTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastUiEventQueueTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastPerformanceGovernorTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastPerformanceSelfTest PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastPersistenceServiceTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastSearchCoordinatorTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastDiscoveryServiceTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastCatalogUiStateTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastBackgroundServicesTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastRuntimeLifecycleTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastProductivityPackTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastLibraryTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastSearchFilesTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(FeatherCastGameDiscoveryTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(FeatherCastUiEventQueueTests PRIVATE FeatherCastRuntime)
target_link_libraries(FeatherCastPersistenceServiceTests PRIVATE FeatherCastRuntime)
target_link_libraries(FeatherCastSearchCoordinatorTests PRIVATE FeatherCastRuntime)
target_link_libraries(FeatherCastDiscoveryServiceTests PRIVATE FeatherCastRuntime)
target_link_libraries(FeatherCastCatalogUiStateTests PRIVATE FeatherCastRuntime FeatherCastUi)
target_link_libraries(FeatherCastBackgroundServicesTests PRIVATE FeatherCastRuntime)
target_link_libraries(FeatherCastRuntimeLifecycleTests PRIVATE FeatherCastRuntime)
target_link_libraries(FeatherCastProductivityPackTests PRIVATE FeatherCastRuntime)
target_link_libraries(FeatherCastLibraryTests PRIVATE FeatherCastRuntime)
target_link_libraries(FeatherCastSearchFilesTests PRIVATE FeatherCastRuntime)
target_link_libraries(FeatherCastGameDiscoveryTests PRIVATE FeatherCastRuntime)
target_link_libraries(FeatherCastPerformanceSelfTest PRIVATE FeatherCastRuntime)
target_link_libraries(FeatherCastSearchBenchmarks PRIVATE FeatherCastRuntime)
target_link_libraries(FeatherCastFileSearchBenchmarks PRIVATE FeatherCastRuntime)
target_link_libraries(FeatherCastStorageTrustTests PRIVATE FeatherCastSQLite advapi32 bcrypt crypt32)

if(MSVC)
  target_compile_options(FeatherCastCoreTests PRIVATE /bigobj)
endif()

feathercast_apply_project_warnings(FeatherCast)
feathercast_apply_project_warnings(InputBroker)
feathercast_apply_project_warnings(FeatherCastPluginHost)
feathercast_apply_project_warnings(FeatherCastCoreTests)
feathercast_apply_project_warnings(FeatherCastPluginHostTests)
feathercast_apply_project_warnings(FeatherCastTestExtension)
feathercast_apply_project_warnings(FeatherCastV1TestExtension)
feathercast_apply_project_warnings(FeatherCastBadApiExtension)
feathercast_apply_project_warnings(FeatherCastSearchBenchmarks)
feathercast_apply_project_warnings(FeatherCastFileSearchBenchmarks)
feathercast_apply_project_warnings(FeatherCastSettingsExecutorTests)
feathercast_apply_project_warnings(FeatherCastStorageTrustTests)
feathercast_apply_project_warnings(FeatherCastInteractionStateTests)
feathercast_apply_project_warnings(FeatherCastRuntime)
feathercast_apply_project_warnings(FeatherCastUi)
feathercast_apply_project_warnings(FeatherCastUiEventQueueTests)
feathercast_apply_project_warnings(FeatherCastPerformanceGovernorTests)
feathercast_apply_project_warnings(FeatherCastPerformanceSelfTest)
feathercast_apply_project_warnings(FeatherCastPersistenceServiceTests)
feathercast_apply_project_warnings(FeatherCastSearchCoordinatorTests)
feathercast_apply_project_warnings(FeatherCastDiscoveryServiceTests)
feathercast_apply_project_warnings(FeatherCastCatalogUiStateTests)
feathercast_apply_project_warnings(FeatherCastBackgroundServicesTests)
feathercast_apply_project_warnings(FeatherCastRuntimeLifecycleTests)
feathercast_apply_project_warnings(FeatherCastProductivityPackTests)
feathercast_apply_project_warnings(FeatherCastLibraryTests)
feathercast_apply_project_warnings(FeatherCastSearchFilesTests)
feathercast_apply_project_warnings(FeatherCastGameDiscoveryTests)

add_executable(FeatherCastAccessibilitySmokeTests
  native/tests/accessibility_smoke_tests.cpp
)
target_include_directories(FeatherCastAccessibilitySmokeTests PRIVATE native/src)
target_compile_definitions(FeatherCastAccessibilitySmokeTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(FeatherCastAccessibilitySmokeTests PRIVATE oleacc oleaut32 uiautomationcore user32 uuid)
feathercast_apply_project_warnings(FeatherCastAccessibilitySmokeTests)

enable_testing()
add_test(NAME FeatherCastCoreTests COMMAND FeatherCastCoreTests)
add_test(NAME FeatherCastInputBrokerTaskTests
  COMMAND powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass
    -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test-input-broker-task.ps1")
add_executable(FeatherCastProductivityBehaviorTests native/tests/productivity_behavior_tests.cpp)
target_link_libraries(FeatherCastProductivityBehaviorTests PRIVATE FeatherCastRuntime)
feathercast_apply_project_warnings(FeatherCastProductivityBehaviorTests)
add_test(NAME FeatherCastProductivityBehaviorTests COMMAND FeatherCastProductivityBehaviorTests)
add_test(NAME FeatherCastPluginHostTests
  COMMAND FeatherCastPluginHostTests
    $<TARGET_FILE:FeatherCastPluginHost>
    $<TARGET_FILE:FeatherCastTestExtension>
    $<TARGET_FILE:FeatherCastV1TestExtension>
    $<TARGET_FILE:FeatherCastBadApiExtension>
)
add_test(NAME FeatherCastSettingsExecutorTests COMMAND FeatherCastSettingsExecutorTests)
add_test(NAME FeatherCastStorageTrustTests COMMAND FeatherCastStorageTrustTests)
add_test(NAME FeatherCastInteractionStateTests COMMAND FeatherCastInteractionStateTests)
add_test(NAME FeatherCastUiEventQueueTests COMMAND FeatherCastUiEventQueueTests)
add_test(NAME FeatherCastPerformanceGovernorTests COMMAND FeatherCastPerformanceGovernorTests)
add_test(NAME FeatherCastPerformanceSelfTest
  COMMAND FeatherCastPerformanceSelfTest
    $<TARGET_FILE:FeatherCastPluginHost>
    $<TARGET_FILE:FeatherCastTestExtension>
)
add_test(NAME FeatherCastPersistenceServiceTests COMMAND FeatherCastPersistenceServiceTests)
add_test(NAME FeatherCastSearchCoordinatorTests COMMAND FeatherCastSearchCoordinatorTests)
add_test(NAME FeatherCastDiscoveryServiceTests COMMAND FeatherCastDiscoveryServiceTests)
add_test(NAME FeatherCastCatalogUiStateTests COMMAND FeatherCastCatalogUiStateTests)
add_test(NAME FeatherCastBackgroundServicesTests COMMAND FeatherCastBackgroundServicesTests)
add_test(NAME FeatherCastRuntimeLifecycleTests COMMAND FeatherCastRuntimeLifecycleTests)
add_test(NAME FeatherCastProductivityPackTests COMMAND FeatherCastProductivityPackTests)
add_test(NAME FeatherCastLibraryTests COMMAND FeatherCastLibraryTests)
add_test(NAME FeatherCastSearchFilesTests COMMAND FeatherCastSearchFilesTests)
add_test(NAME FeatherCastGameDiscoveryTests COMMAND FeatherCastGameDiscoveryTests)
add_test(NAME FeatherCastAccessibilitySmokeTests COMMAND FeatherCastAccessibilitySmokeTests)
add_test(NAME FeatherCastSilentLifecycleTests COMMAND FeatherCast --self-test)
add_executable(FeatherCastPhoneProtocolTests native/tests/phone_protocol_tests.cpp)
target_include_directories(FeatherCastPhoneProtocolTests PRIVATE native/src)
target_compile_definitions(FeatherCastPhoneProtocolTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(FeatherCastPhoneProtocolTests PRIVATE FeatherCastRuntime ws2_32 bcrypt)
feathercast_apply_project_warnings(FeatherCastPhoneProtocolTests)
add_test(NAME FeatherCastPhoneProtocolTests COMMAND FeatherCastPhoneProtocolTests)
set_tests_properties(FeatherCastPhoneProtocolTests PROPERTIES TIMEOUT 60)
add_executable(FeatherCastPhoneStoreTests native/tests/phone_store_tests.cpp)
target_include_directories(FeatherCastPhoneStoreTests PRIVATE native/src)
target_compile_definitions(FeatherCastPhoneStoreTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(FeatherCastPhoneStoreTests PRIVATE FeatherCastRuntime)
feathercast_apply_project_warnings(FeatherCastPhoneStoreTests)
add_test(NAME FeatherCastPhoneStoreTests COMMAND FeatherCastPhoneStoreTests)
add_executable(FeatherCastPhoneScreenTests native/tests/phone_screen_tests.cpp)
target_link_libraries(FeatherCastPhoneScreenTests PRIVATE FeatherCastUi mfreadwrite)
feathercast_apply_project_warnings(FeatherCastPhoneScreenTests)
add_test(NAME FeatherCastPhoneScreenTests COMMAND FeatherCastPhoneScreenTests)
add_executable(FeatherCastPhonePresentationTests native/tests/phone_presentation_tests.cpp)
target_include_directories(FeatherCastPhonePresentationTests PRIVATE native/src)
target_compile_definitions(FeatherCastPhonePresentationTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
feathercast_apply_project_warnings(FeatherCastPhonePresentationTests)
add_test(NAME FeatherCastPhonePresentationTests COMMAND FeatherCastPhonePresentationTests)

add_executable(FeatherCastRenderingPerformanceTests native/tests/rendering_performance_tests.cpp)
target_include_directories(FeatherCastRenderingPerformanceTests PRIVATE native/src)
target_compile_definitions(FeatherCastRenderingPerformanceTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(FeatherCastRenderingPerformanceTests PRIVATE d2d1 dwrite windowscodecs ole32)
feathercast_apply_project_warnings(FeatherCastRenderingPerformanceTests)
add_test(NAME FeatherCastRenderingPerformanceTests COMMAND FeatherCastRenderingPerformanceTests)
add_executable(FeatherCastSearchOptimizationTests native/tests/search_optimization_tests.cpp)
target_link_libraries(FeatherCastSearchOptimizationTests PRIVATE FeatherCastRuntime)
feathercast_apply_project_warnings(FeatherCastSearchOptimizationTests)
add_test(NAME FeatherCastSearchOptimizationTests COMMAND FeatherCastSearchOptimizationTests)
add_executable(FeatherCastTextUtilitiesTests native/tests/text_utilities_tests.cpp)
target_link_libraries(FeatherCastTextUtilitiesTests PRIVATE FeatherCastRuntime)
feathercast_apply_project_warnings(FeatherCastTextUtilitiesTests)
add_test(NAME FeatherCastTextUtilitiesTests COMMAND FeatherCastTextUtilitiesTests)
set_tests_properties(FeatherCastSearchOptimizationTests PROPERTIES TIMEOUT 30)
set_tests_properties(FeatherCastTextUtilitiesTests PROPERTIES TIMEOUT 30)
add_executable(FeatherCastVisualMotionTests native/tests/visual_motion_tests.cpp)
target_include_directories(FeatherCastVisualMotionTests PRIVATE native/src)
target_compile_definitions(FeatherCastVisualMotionTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(FeatherCastVisualMotionTests PRIVATE dwrite)
feathercast_apply_project_warnings(FeatherCastVisualMotionTests)
add_test(NAME FeatherCastVisualMotionTests COMMAND FeatherCastVisualMotionTests)
set_tests_properties(FeatherCastVisualMotionTests PROPERTIES TIMEOUT 30)
set_tests_properties(FeatherCastRenderingPerformanceTests PROPERTIES TIMEOUT 30)
set_tests_properties(FeatherCastPhoneScreenTests PROPERTIES TIMEOUT 30)
set_tests_properties(FeatherCastInputBrokerTaskTests PROPERTIES TIMEOUT 60)

set_tests_properties(
  FeatherCastCoreTests
  FeatherCastSettingsExecutorTests
  FeatherCastStorageTrustTests
  FeatherCastInteractionStateTests
  FeatherCastUiEventQueueTests
  FeatherCastPerformanceGovernorTests
  FeatherCastPerformanceSelfTest
  FeatherCastPersistenceServiceTests
  FeatherCastSearchCoordinatorTests
  FeatherCastDiscoveryServiceTests
  FeatherCastCatalogUiStateTests
  FeatherCastBackgroundServicesTests
  FeatherCastProductivityPackTests
  FeatherCastLibraryTests
  FeatherCastGameDiscoveryTests
  FeatherCastAccessibilitySmokeTests
  FeatherCastProductivityBehaviorTests
  FeatherCastPhoneStoreTests
  PROPERTIES TIMEOUT 30
)
set_tests_properties(
  FeatherCastPluginHostTests
  FeatherCastRuntimeLifecycleTests
  FeatherCastSearchFilesTests
  FeatherCastSilentLifecycleTests
  PROPERTIES TIMEOUT 120
)

install(TARGETS FeatherCast FeatherCastPluginHost InputBroker RUNTIME DESTINATION bin)
install(FILES scripts/input-broker-task.ps1 DESTINATION bin)
install(FILES LICENSE DESTINATION . RENAME LICENSE.txt)
install(FILES third_party/qrcodegen/README.md DESTINATION licenses RENAME qrcodegen.md)
install(FILES third_party/sqlite/README.md DESTINATION licenses RENAME sqlite.md)
# The phone app is built separately (scripts/build-android.ps1); FeatherCast serves it
# to phones from next to its exe, so ship it when it has been built.
install(FILES "${CMAKE_BINARY_DIR}/FeatherCast-Phone.apk" DESTINATION bin OPTIONAL)

set(CPACK_PACKAGE_NAME "FeatherCast")
set(CPACK_PACKAGE_VENDOR "Leon")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_FILE_NAME "FeatherCast-${PROJECT_VERSION}-win64")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "FeatherCast")
set(CPACK_PACKAGE_INSTALL_REGISTRY_KEY "FeatherCast")
set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL OFF)
set(CPACK_GENERATOR "ZIP;NSIS")
set(CPACK_NSIS_DISPLAY_NAME "FeatherCast")
set(CPACK_NSIS_PACKAGE_NAME "FeatherCast")
set(CPACK_PACKAGE_EXECUTABLES "FeatherCast" "FeatherCast")
set(CPACK_NSIS_MUI_ICON "${FEATHERCAST_ICON}")
set(CPACK_NSIS_MUI_UNIICON "${FEATHERCAST_ICON}")
# The installer runs elevated. Launch through the desktop shell so FeatherCast
# starts with the signed-in user's normal token, not the installer's admin one.
set(CPACK_NSIS_INSTALLER_MUI_FINISHPAGE_RUN_CODE [=[
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_FUNCTION FeatherCastFinishRun
Function FeatherCastFinishRun
  Exec '"$WINDIR\explorer.exe" "$INSTDIR\bin\FeatherCast.exe"'
FunctionEnd
]=])
# NSIS already requests administrator rights; task setup reuses that approval.
set(CPACK_NSIS_EXTRA_PREINSTALL_COMMANDS [=[
  IfFileExists "$INSTDIR\bin\input-broker-task.ps1" 0 +3
    nsExec::ExecToLog '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$INSTDIR\bin\input-broker-task.ps1" -Mode Stop'
    Pop $0
]=])
set(CPACK_NSIS_EXTRA_INSTALL_COMMANDS [=[
  nsExec::ExecToStack '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$INSTDIR\bin\input-broker-task.ps1" -Mode Install'
  Pop $0
  Pop $1
  StrCmp $0 "0" broker_setup_complete
  FileOpen $2 "$INSTDIR\broker-setup.log" w
  FileWrite $2 "$1"
  FileClose $2
  MessageBox MB_OK|MB_ICONEXCLAMATION "The elevated Windows-key broker could not be configured. See broker-setup.log in the installation folder for details." /SD IDOK
  SetErrorLevel 1
  broker_setup_complete:
]=])
set(CPACK_NSIS_EXTRA_UNINSTALL_COMMANDS [=[
  nsExec::ExecToLog '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$INSTDIR\bin\input-broker-task.ps1" -Mode Uninstall'
  Pop $0
  StrCmp $0 "0" +3
    MessageBox MB_OK|MB_ICONSTOP "The elevated input broker could not be removed. Uninstall has been stopped so its executable stays protected." /SD IDOK
    Abort
  DeleteRegValue HKCU "Software\Microsoft\Windows\CurrentVersion\Run" "FeatherCast"
  Delete "$INSTDIR\broker-setup.log"
]=])
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_VERBATIM_VARIABLES TRUE)
include(CPack)
