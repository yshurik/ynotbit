# The Qt app, its tools and its tests: everything that needs Qt. CMakeLists.txt includes this file when YNOTBIT_QT is ON.
# miniupnpc, to open the node's port on a home router (UPnP IGD). Pinned and
# checksummed; built static, nothing installed. Like secp256k1, it comes from the submodule
# in third_party/miniupnp when there is one and is fetched when there is not.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniupnp/miniupnpc/CMakeLists.txt)
 set(FETCHCONTENT_SOURCE_DIR_MINIUPNPC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniupnp)
endif()
set(UPNPC_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(UPNPC_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(UPNPC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(UPNPC_BUILD_SAMPLE OFF CACHE BOOL "" FORCE)
set(UPNPC_NO_INSTALL ON CACHE BOOL "" FORCE)
FetchContent_Declare(miniupnpc
 URL https://github.com/miniupnp/miniupnp/archive/refs/tags/miniupnpc_2_3_3.tar.gz
 URL_HASH SHA256=8cf2c833b3e76fc4893ff29c2a376e3394962449e5970e373c0a91421724d222
 SOURCE_SUBDIR miniupnpc)
FetchContent_MakeAvailable(miniupnpc)
add_library(bmcore src/chat_format.cpp src/chat_store.cpp src/storage.cpp src/mailbox_ops.cpp src/protocol.cpp src/protocol_wire.cpp src/key_search.cpp src/pow.cpp src/gpu_pow.cpp src/gpu_opencl.cpp src/delivery.cpp src/cache.cpp src/scanner.cpp src/updates.cpp src/message_search.cpp src/port_mapper.cpp src/port_mapper_miniupnpc.cpp src/tor_detector.cpp src/tor_detector.h src/sound_theme.cpp src/sound_theme.h)
target_include_directories(bmcore PUBLIC src)
target_link_libraries(bmcore PUBLIC Threads::Threads notbit_codec secp256k1 miniupnpc::miniupnpc Qt6::Core Qt6::Network PkgConfig::SODIUM PkgConfig::SQLCIPHER OpenSSL::Crypto ntb_object_db bmclient)
if(APPLE)
 # Proof of work on the GPU through Metal (src/gpu_metal.mm).
 enable_language(OBJCXX)
 target_sources(bmcore PRIVATE src/gpu_metal.mm)
 set_source_files_properties(src/gpu_metal.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
 target_link_libraries(bmcore PUBLIC "-framework Metal" "-framework Foundation" "-framework IOKit")
endif()
add_executable(chat_tests tests/chat_tests.cpp)
target_link_libraries(chat_tests PRIVATE bmcore)
add_test(NAME chat COMMAND chat_tests)
add_executable(core_tests tests/core_tests.cpp)
target_link_libraries(core_tests PRIVATE bmcore)
# The theme tests build their own ZIPs, so they may use the vendored miniz.
target_include_directories(core_tests PRIVATE third_party/miniz)
add_test(NAME core COMMAND core_tests)

target_compile_definitions(bmcore PUBLIC SQLITE_HAS_CODEC)
if(MSVC)
 target_compile_options(bmcore PRIVATE /FI "${CMAKE_CURRENT_SOURCE_DIR}/src/msvc_ssize_t.h")
else()
 target_compile_options(bmcore PRIVATE -Wno-deprecated-declarations)
endif()

# Names for addresses: coolname's vocabulary, pinned in third_party/coolname.
set(COOLNAME_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/coolname)
file(GLOB COOLNAME_DATA CONFIGURE_DEPENDS ${COOLNAME_DIR}/data/*)
# coolname's code with its data: a target naming addresses needs both.
function(add_coolname target)
 target_sources(${target} PRIVATE src/coolname.cpp src/coolname.h)
 qt_add_resources(${target} "coolname_data" PREFIX "/coolname" BASE ${COOLNAME_DIR}
  FILES ${COOLNAME_DATA} ${COOLNAME_DIR}/excluded.txt)
endfunction()
# Built-in mini apps (Poll, Chess, Catalog) packed from resources into ordinary .ynapp packages.
set(MINIAPPS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/miniapps)
file(GLOB_RECURSE MINIAPPS_FILES CONFIGURE_DEPENDS ${MINIAPPS_DIR}/*)
function(add_builtin_miniapps target)
 qt_add_resources(${target} "builtin_miniapps" PREFIX "/miniapps" BASE ${MINIAPPS_DIR}
  FILES ${MINIAPPS_FILES})
 qt_add_resources(${target} "builtin_miniapps_chessjs" PREFIX "/miniapps/chess"
  BASE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/chess.js
  FILES ${CMAKE_CURRENT_SOURCE_DIR}/third_party/chess.js/chess.js)
endfunction()
# The API explorer (Settings > API & AI): Swagger UI, pinned in third_party/swagger-ui, with our
# pages; the app serves them at /docs/.
set(SWAGGER_UI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/swagger-ui)
set(API_EXPLORER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/assets/api-explorer)
function(add_api_explorer target)
 qt_add_resources(${target} "api_explorer_swagger" PREFIX "/api-explorer" BASE ${SWAGGER_UI_DIR}
  FILES ${SWAGGER_UI_DIR}/swagger-ui-bundle.js ${SWAGGER_UI_DIR}/swagger-ui.css)
 qt_add_resources(${target} "api_explorer_pages" PREFIX "/api-explorer" BASE ${API_EXPLORER_DIR}
  FILES ${API_EXPLORER_DIR}/index.html ${API_EXPLORER_DIR}/explorer.js ${API_EXPLORER_DIR}/explorer.css
  ${API_EXPLORER_DIR}/events.html ${API_EXPLORER_DIR}/events.js ${API_EXPLORER_DIR}/openapi.json)
endfunction()
qt_add_executable(ynotbit MACOSX_BUNDLE src/main.cpp src/i18n.cpp src/i18n.h src/quoting.cpp src/quoting.h src/letter_document.cpp src/letter_document.h src/letter_document.cpp src/letter_document.h src/session.cpp src/session_groups.cpp src/session_miniapps.cpp src/session.h
 assets/icons.qrc
 src/appearance.cpp src/appearance.h
 src/desktop_window.cpp src/desktop_window.h src/settings_pane.cpp src/settings_pane.h src/new_vault_dialog.cpp src/new_vault_dialog.h src/letter_render.cpp src/letter_render.h src/feed_view.cpp src/feed_view.h src/feed_card.cpp src/feed_card.h src/markdown_edit.cpp src/markdown_edit.h src/post_box.cpp src/post_box.h src/message_model.cpp src/message_model.h
 third_party/qrcodegen/qrcodegen.cpp third_party/qrcodegen/qrcodegen.hpp)
target_include_directories(ynotbit PRIVATE third_party/qrcodegen)
target_sources(ynotbit PRIVATE src/single_instance.cpp src/single_instance.h src/mcp_stdio.cpp src/mcp_stdio.h)
add_api_explorer(ynotbit)
add_coolname(ynotbit)
add_builtin_miniapps(ynotbit)
if(APPLE)
 set_source_files_properties(assets/ynotbit.icns PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
 target_sources(ynotbit PRIVATE assets/ynotbit.icns)
 set_target_properties(ynotbit PROPERTIES MACOSX_BUNDLE_ICON_FILE "ynotbit.icns")
endif()
if(WIN32)
 enable_language(RC)
 configure_file(assets/ynotbit.rc.in ${CMAKE_CURRENT_BINARY_DIR}/ynotbit.rc @ONLY)
 target_sources(ynotbit PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/ynotbit.rc)
 set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/ynotbit.rc PROPERTIES
  OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/ynotbit.ico")
endif()
target_link_libraries(ynotbit PRIVATE bmcore Qt6::Widgets Qt6::Network)
# A windowed app on Windows: no console window opens alongside it. Also give the main thread an
# 8 MB stack on MSVC so QuickJS's 1 MB JS stack limit never collides with Windows' 1 MB default.
set_target_properties(ynotbit PROPERTIES WIN32_EXECUTABLE TRUE)
if(MSVC)
 target_link_options(ynotbit PRIVATE /STACK:8388608)
endif()
target_sources(ynotbit PRIVATE src/relay_bridge.cpp)
target_link_libraries(ynotbit PRIVATE notbit_engine)
set_target_properties(ynotbit PROPERTIES MACOSX_BUNDLE_BUNDLE_NAME "ynotbit" MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.yshurik.ynotbit" MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}" MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
target_compile_definitions(ynotbit PRIVATE YNOTBIT_VERSION="${PROJECT_VERSION}")
install(TARGETS ynotbit BUNDLE DESTINATION . RUNTIME DESTINATION bin)
if(UNIX AND NOT APPLE)
 include(GNUInstallDirs)
 # The name the desktop entry, the icons and the metainfo are installed under. A Flatpak names
 # them by its app ID (-DYNOTBIT_APP_ID=io.github.yshurik.ynotbit) and takes the files of
 # packaging/flatpak, whose icons stop at 512x512.
 set(YNOTBIT_APP_ID ynotbit CACHE STRING "Name the desktop entry, icons and metainfo install under")
 if(YNOTBIT_APP_ID STREQUAL "ynotbit")
  install(FILES assets/ynotbit.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  set(icon_sizes 16 20 24 32 40 48 64 96 128 256 512 1024)
 else()
  install(FILES packaging/flatpak/${YNOTBIT_APP_ID}.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES packaging/flatpak/${YNOTBIT_APP_ID}.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
  set(icon_sizes 16 20 24 32 40 48 64 96 128 256 512)
 endif()
 foreach(size ${icon_sizes})
  install(FILES assets/icons/application/${size}.png
   DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps RENAME ${YNOTBIT_APP_ID}.png)
 endforeach()
 install(FILES assets/ynotbit.svg
  DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps RENAME ${YNOTBIT_APP_ID}.svg)
 set(license_dir ${CMAKE_INSTALL_DATADIR}/licenses/${YNOTBIT_APP_ID})
 install(DIRECTORY licenses/ DESTINATION ${license_dir})
 install(FILES third_party/notbit/COPYING DESTINATION ${license_dir} RENAME notbit.txt)
 install(FILES LICENSE THIRD_PARTY.md DESTINATION ${license_dir})
endif()
add_executable(lifecycle_tests tests/lifecycle_tests.cpp)
target_link_libraries(lifecycle_tests PRIVATE bmcore)
add_test(NAME lifecycle COMMAND lifecycle_tests)
# The row index of the Subscriptions feed's virtual list: plain C++, no Qt.
add_executable(feed_heights_tests tests/feed_heights_tests.cpp)
target_include_directories(feed_heights_tests PRIVATE src)
add_test(NAME feed-heights COMMAND feed_heights_tests)
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
 # peer-connectivity, node-catch-up, node-sleep and relay-download run on bmnode only (CMakeLists.txt):
 # `ynotbit --node` is the same ntb_daemon, and the two bridges that write status.json (src/relay_bridge.cpp
 # here, bmclient's for bmnode) are held to the same keys and the same peers.json by relay_test.py, which runs
 # on both.
 add_test(NAME relay COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/relay_test.py $<TARGET_FILE:ynotbit>)
 add_test(NAME relay-verack-first COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/relay_test.py $<TARGET_FILE:ynotbit> verack-first)
 add_test(NAME proxy-bootstrap COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/proxy_bootstrap_test.py $<TARGET_FILE:ynotbit>)
 set_tests_properties(relay relay-verack-first proxy-bootstrap PROPERTIES TIMEOUT 60)
add_test(NAME tls-interop COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/tls_interop.py $<TARGET_FILE:ynotbit>)
set_tests_properties(tls-interop PROPERTIES TIMEOUT 120)
add_test(NAME listen-fallback COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/listen_fallback_test.py $<TARGET_FILE:ynotbit>)
set_tests_properties(listen-fallback PROPERTIES TIMEOUT 60)
add_test(NAME second-launch COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/second_launch_test.py $<TARGET_FILE:ynotbit>)
set_tests_properties(second-launch PROPERTIES TIMEOUT 90)
endif()
add_test(NAME gui-smoke COMMAND ynotbit --offline --data-dir ${CMAKE_CURRENT_BINARY_DIR}/smoke-node --smoke-test)
set_tests_properties(gui-smoke PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
# With the network on, the app starts its node (itself, with --node) and the smoke test waits for
# it to be up: the whole of the app's way to a node, which 0.8.0 could not walk on Windows.
add_test(NAME node-smoke COMMAND ynotbit --data-dir ${CMAKE_CURRENT_BINARY_DIR}/node-smoke-data --smoke-test)
set_tests_properties(node-smoke PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)
# A zero or non-numeric retention limit must stop the node, not delete everything.
add_test(NAME node-rejects-bad-retention COMMAND ynotbit --node -D ${CMAKE_CURRENT_BINARY_DIR}/bad-retention-node -R 0)
add_test(NAME node-rejects-bad-age COMMAND ynotbit --node -D ${CMAKE_CURRENT_BINARY_DIR}/bad-retention-node -A x)
set_tests_properties(node-rejects-bad-retention node-rejects-bad-age PROPERTIES WILL_FAIL TRUE TIMEOUT 10)
# The same two checks against the node without Qt: the engine validates both, whatever starts it.
add_test(NAME node-rejects-bad-retention-bmnode COMMAND $<TARGET_FILE:bmnode> --node -D ${CMAKE_CURRENT_BINARY_DIR}/bad-retention-bmnode -R 0)
add_test(NAME node-rejects-bad-age-bmnode COMMAND $<TARGET_FILE:bmnode> --node -D ${CMAKE_CURRENT_BINARY_DIR}/bad-retention-bmnode -A x)
set_tests_properties(node-rejects-bad-retention-bmnode node-rejects-bad-age-bmnode PROPERTIES WILL_FAIL TRUE TIMEOUT 10)
qt_add_executable(desktop_tests tests/widgets_tests.cpp src/i18n.cpp src/quoting.cpp src/letter_document.cpp src/session.cpp src/session_groups.cpp src/session_miniapps.cpp src/session.h src/message_model.cpp src/message_model.h src/desktop_window.cpp src/desktop_window.h src/settings_pane.cpp src/settings_pane.h src/new_vault_dialog.cpp src/new_vault_dialog.h src/letter_render.cpp src/letter_render.h src/feed_view.cpp src/feed_view.h src/feed_card.cpp src/feed_card.h src/markdown_edit.cpp src/markdown_edit.h src/post_box.cpp src/post_box.h src/appearance.cpp src/appearance.h
 assets/icons.qrc
 third_party/qrcodegen/qrcodegen.cpp third_party/qrcodegen/qrcodegen.hpp)
target_include_directories(desktop_tests PRIVATE third_party/qrcodegen)
add_coolname(desktop_tests)
add_builtin_miniapps(desktop_tests)
target_link_libraries(desktop_tests PRIVATE bmcore Qt6::Widgets Qt6::Network Qt6::Test)
add_test(NAME desktop COMMAND desktop_tests)
set_tests_properties(desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 630)
qt_add_executable(groups_ui_tests tests/groups_ui_tests.cpp src/i18n.cpp src/quoting.cpp src/letter_document.cpp src/session.cpp src/session_groups.cpp src/session_miniapps.cpp src/session.h src/message_model.cpp src/message_model.h src/desktop_window.cpp src/desktop_window.h src/settings_pane.cpp src/settings_pane.h src/new_vault_dialog.cpp src/new_vault_dialog.h src/letter_render.cpp src/letter_render.h src/feed_view.cpp src/feed_view.h src/feed_card.cpp src/feed_card.h src/markdown_edit.cpp src/markdown_edit.h src/post_box.cpp src/post_box.h src/appearance.cpp src/appearance.h
 assets/icons.qrc
 third_party/qrcodegen/qrcodegen.cpp third_party/qrcodegen/qrcodegen.hpp)
target_include_directories(groups_ui_tests PRIVATE third_party/qrcodegen)
add_coolname(groups_ui_tests)
add_builtin_miniapps(groups_ui_tests)
target_link_libraries(groups_ui_tests PRIVATE bmcore Qt6::Widgets Qt6::Network Qt6::Test)
add_dependencies(groups_ui_tests ynotbit)
add_test(NAME groups-ui COMMAND groups_ui_tests $<TARGET_FILE:ynotbit>)
set_tests_properties(groups-ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
qt_add_executable(miniapp_feed_tests tests/miniapp_feed_tests.cpp src/i18n.cpp src/quoting.cpp src/letter_document.cpp src/session.cpp src/session_groups.cpp src/session_miniapps.cpp src/session.h src/message_model.cpp src/message_model.h src/desktop_window.cpp src/desktop_window.h src/settings_pane.cpp src/settings_pane.h src/new_vault_dialog.cpp src/new_vault_dialog.h src/letter_render.cpp src/letter_render.h src/feed_view.cpp src/feed_view.h src/feed_card.cpp src/feed_card.h src/markdown_edit.cpp src/markdown_edit.h src/post_box.cpp src/post_box.h src/appearance.cpp src/appearance.h
 assets/icons.qrc
 third_party/qrcodegen/qrcodegen.cpp third_party/qrcodegen/qrcodegen.hpp)
target_include_directories(miniapp_feed_tests PRIVATE third_party/qrcodegen)
add_coolname(miniapp_feed_tests)
add_builtin_miniapps(miniapp_feed_tests)
target_link_libraries(miniapp_feed_tests PRIVATE bmcore Qt6::Widgets Qt6::Network Qt6::Test)
add_dependencies(miniapp_feed_tests ynotbit)
add_test(NAME miniapp-feed COMMAND miniapp_feed_tests $<TARGET_FILE:ynotbit>)
set_tests_properties(miniapp-feed PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
# README screenshots from demo data; built only on request:
#   cmake --build build --target readme_screenshots && build/readme_screenshots docs/images
qt_add_executable(readme_screenshots EXCLUDE_FROM_ALL tools/readme_screenshots.cpp
 src/i18n.cpp src/quoting.cpp src/letter_document.cpp src/session.cpp src/session_groups.cpp src/session_miniapps.cpp src/session.h src/message_model.cpp src/message_model.h src/desktop_window.cpp src/settings_pane.cpp src/settings_pane.h src/new_vault_dialog.cpp src/new_vault_dialog.h
 src/desktop_window.h src/letter_render.cpp src/letter_render.h src/feed_view.cpp src/feed_view.h src/feed_card.cpp src/feed_card.h src/markdown_edit.cpp src/markdown_edit.h src/post_box.cpp src/post_box.h src/appearance.cpp src/appearance.h assets/icons.qrc
 third_party/qrcodegen/qrcodegen.cpp third_party/qrcodegen/qrcodegen.hpp)
target_include_directories(readme_screenshots PRIVATE third_party/qrcodegen)
add_coolname(readme_screenshots)
target_link_libraries(readme_screenshots PRIVATE bmcore Qt6::Widgets Qt6::Network Qt6::Test)
# How smoothly the Subscriptions feed scrolls (frame times); built only on request:
#   cmake --build build --target feed_scroll_bench && build/feed_scroll_bench
qt_add_executable(feed_scroll_bench EXCLUDE_FROM_ALL tools/feed_scroll_bench.cpp
 src/i18n.cpp src/quoting.cpp src/letter_document.cpp src/session.cpp src/session_groups.cpp src/session_miniapps.cpp src/session.h src/message_model.cpp src/message_model.h src/desktop_window.cpp src/settings_pane.cpp src/settings_pane.h src/new_vault_dialog.cpp src/new_vault_dialog.h
 src/desktop_window.h src/letter_render.cpp src/letter_render.h src/feed_view.cpp src/feed_view.h src/feed_card.cpp src/feed_card.h src/markdown_edit.cpp src/markdown_edit.h src/post_box.cpp src/post_box.h src/appearance.cpp src/appearance.h assets/icons.qrc
 third_party/qrcodegen/qrcodegen.cpp third_party/qrcodegen/qrcodegen.hpp)
target_include_directories(feed_scroll_bench PRIVATE third_party/qrcodegen)
add_coolname(feed_scroll_bench)
target_link_libraries(feed_scroll_bench PRIVATE bmcore Qt6::Widgets Qt6::Network)
# How smoothly a long chat opens and scrolls (frame times); built only on request:
#   cmake --build build --target chat_scroll_bench && build/chat_scroll_bench
qt_add_executable(chat_scroll_bench EXCLUDE_FROM_ALL tools/chat_scroll_bench.cpp
 src/chats_pane.cpp src/chats_pane.h src/card_view.cpp src/card_view.h src/letter_render.cpp src/letter_render.h
 src/letter_document.cpp src/quoting.cpp src/appearance.cpp src/appearance.h assets/icons.qrc)
target_include_directories(chat_scroll_bench PRIVATE src)
target_link_libraries(chat_scroll_bench PRIVATE bmclient Qt6::Widgets)
foreach(desktop_target ynotbit desktop_tests groups_ui_tests miniapp_feed_tests readme_screenshots feed_scroll_bench)
 target_sources(${desktop_target} PRIVATE src/chats_pane.cpp src/chats_pane.h src/card_view.cpp src/card_view.h src/appbox_client.cpp src/appbox_client.h src/miniapp_dev_dialog.cpp src/miniapp_dev_dialog.h src/new_chat_dialog.cpp src/new_chat_dialog.h
  src/group_dialogs.cpp src/group_dialogs.h src/group_invites_pane.cpp src/group_invites_pane.h
  src/group_pane.cpp src/group_pane.h src/group_about_dialog.cpp src/group_about_dialog.h
  src/join_channel_dialog.cpp src/join_channel_dialog.h src/subscribe_dialog.cpp src/subscribe_dialog.h src/tray_icon.cpp src/tray_icon.h src/desktop_entry.cpp src/desktop_entry.h src/data_migration.cpp src/data_migration.h
  src/app_badge.cpp src/app_badge.h src/rail_badge.cpp src/rail_badge.h src/pybm_import_dialog.cpp src/pybm_import_dialog.h src/nick_client.cpp src/nick_client.h src/nickbots_page.cpp src/nickbots_page.h src/nickname_dialog.cpp src/nickname_dialog.h src/find_people_dialog.cpp src/find_people_dialog.h src/sound_notifier.cpp src/sound_notifier.h assets/sounds.qrc
  src/http_server.cpp src/http_server.h src/websocket.cpp src/websocket.h src/api_access.cpp src/api_access.h src/api_ops.cpp src/api_ops.h
  src/api_events.cpp src/api_events.h src/mcp_server.cpp src/mcp_server.h src/local_api.cpp src/local_api.h src/api_page.cpp src/api_page.h)
 target_link_libraries(${desktop_target} PRIVATE appbox Qt6::Multimedia)
 if(APPLE)
  # The Dock icon and bringing the app forward (src/mac_integration.mm).
  target_sources(${desktop_target} PRIVATE src/mac_integration.mm src/mac_integration.h)
  target_link_libraries(${desktop_target} PRIVATE "-framework AppKit" "-framework CoreServices")
 endif()
endforeach()
if(APPLE)
 set_source_files_properties(src/mac_integration.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
endif()
# Proof-of-work speed on the CPU and on each GPU backend; built only on request:
#   cmake --build build --target pow_bench && build/pow_bench
add_executable(pow_bench EXCLUDE_FROM_ALL tools/pow_bench.cpp)
target_link_libraries(pow_bench PRIVATE bmcore)
# Release announcement broadcast ("ynotbit X.Y.Z" from the release address);
# built only on request. Dry run unless --send:
#   cmake --build build --target announce_release
#   build/announce_release --keys release_key.dat --version 0.5.1 --notes notes.md --send
# Bitmessage digest issue (the digest address, footer appended; with --chan <phrase> a
# letter to that chan instead, without the footer); built only on request. Dry run unless --send:
#   cmake --build build --target post_digest
#   build/post_digest --keys digest_keys.dat --issue issue.md --send
# (chat_responder, a chat peer to try the chats against, has no Qt and is built by the top-level
# CMakeLists.txt, with its engine and tests.)
foreach(tool announce_release post_digest)
 qt_add_executable(${tool} EXCLUDE_FROM_ALL tools/${tool}.cpp
  tools/publish_broadcast.cpp tools/publish_broadcast.h
  src/i18n.cpp src/session.cpp src/session_groups.cpp src/session_miniapps.cpp src/session.h src/appbox_client.cpp src/appbox_client.h src/message_model.cpp src/message_model.h
  src/nick_client.cpp src/nick_client.h src/appearance.cpp src/appearance.h src/relay_bridge.cpp)
 add_coolname(${tool}) # session.cpp names addresses
 target_include_directories(${tool} PRIVATE tools)
 target_link_libraries(${tool} PRIVATE bmcore appbox notbit_engine Qt6::Widgets Qt6::Network)
 target_compile_definitions(${tool} PRIVATE YNOTBIT_VERSION="${PROJECT_VERSION}")
endforeach()
# The footer of a digest issue belongs to a broadcast, not to a letter to chans.
qt_add_executable(digest_body_tests tests/digest_body_tests.cpp tools/digest_body.h)
target_include_directories(digest_body_tests PRIVATE tools)
target_link_libraries(digest_body_tests PRIVATE Qt6::Core)
add_test(NAME digest-body COMMAND digest_body_tests)
add_executable(outbox_tests tests/outbox_tests.cpp)
target_link_libraries(outbox_tests PRIVATE bmcore)
add_test(NAME outbox COMMAND outbox_tests)

add_executable(wire_tests tests/wire_tests.cpp)
target_link_libraries(wire_tests PRIVATE bmcore)
add_test(NAME wire COMMAND wire_tests)

add_executable(delivery_tests tests/delivery_tests.cpp)
target_link_libraries(delivery_tests PRIVATE bmcore)
add_test(NAME delivery COMMAND delivery_tests)
set_tests_properties(delivery PROPERTIES TIMEOUT 120)


# --- Interface translations ---------------------------------------------------
# translations/ynotbit_<lang>.ts hold the translations; `cmake --build build
# --target update_translations` refreshes them from the sources (including the
# storage/protocol error catalogue). Compiled .qm files, plus Qt's own qtbase
# translations for standard buttons and dialogs, are embedded under :/i18n.
set(YNOTBIT_LANGUAGES de es fr pt_BR zh_CN zh_TW ja ko ru uk)
set(YNOTBIT_TS_FILES)
foreach(lang IN LISTS YNOTBIT_LANGUAGES)
 list(APPEND YNOTBIT_TS_FILES ${CMAKE_CURRENT_SOURCE_DIR}/translations/ynotbit_${lang}.ts)
endforeach()
qt_add_lupdate(TS_FILES ${YNOTBIT_TS_FILES}
 SOURCES src/desktop_window.cpp src/letter_render.cpp src/chats_pane.cpp src/card_view.cpp src/appbox_client.cpp src/miniapp_dev_dialog.cpp src/new_chat_dialog.cpp src/group_dialogs.cpp src/group_invites_pane.cpp src/group_pane.cpp src/group_about_dialog.cpp src/join_channel_dialog.cpp src/subscribe_dialog.cpp src/settings_pane.cpp src/new_vault_dialog.cpp src/pybm_import_dialog.cpp src/session.cpp src/session_groups.cpp src/session_miniapps.cpp src/feed_view.cpp src/feed_card.cpp src/markdown_edit.cpp src/post_box.cpp src/updates.cpp src/nick_client.cpp src/nickbots_page.cpp src/nickname_dialog.cpp src/find_people_dialog.cpp src/api_page.cpp src/local_api.cpp src/i18n/error_catalog.cpp
 LUPDATE_TARGET update_translations
 OPTIONS -no-obsolete -locations none)
qt_add_lrelease(TS_FILES ${YNOTBIT_TS_FILES} QM_FILES_OUTPUT_VARIABLE YNOTBIT_QM_FILES
 LRELEASE_TARGET ynotbit_lrelease)
set(QT_BASE_QM_FILES)
foreach(lang IN LISTS YNOTBIT_LANGUAGES)
 set(qm "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_TRANSLATIONS}/qtbase_${lang}.qm")
 if(EXISTS "${qm}")
  list(APPEND QT_BASE_QM_FILES "${qm}")
 else()
  message(WARNING "Qt translation not found, standard dialogs stay English: ${qm}")
 endif()
endforeach()
qt_add_executable(quoting_tests tests/quoting_tests.cpp src/quoting.cpp src/quoting.h)
target_include_directories(quoting_tests PRIVATE src)
target_link_libraries(quoting_tests PRIVATE Qt6::Gui)
add_test(NAME quoting COMMAND quoting_tests)
set_tests_properties(quoting PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
qt_add_executable(letter_document_tests tests/letter_document_tests.cpp src/letter_document.cpp
 src/quoting.cpp)
target_include_directories(letter_document_tests PRIVATE src)
target_link_libraries(letter_document_tests PRIVATE Qt6::Gui)
add_test(NAME letter-document COMMAND letter_document_tests)
set_tests_properties(letter-document PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
qt_add_executable(picture_tests tests/picture_tests.cpp src/letter_render.cpp src/letter_render.h
 src/letter_document.cpp src/quoting.cpp src/appearance.cpp src/appearance.h)
target_include_directories(picture_tests PRIVATE src)
target_link_libraries(picture_tests PRIVATE Qt6::Widgets)
add_test(NAME pictures COMMAND picture_tests)
# As on a Retina screen: pictures are kept at twice their size in points.
set_tests_properties(pictures PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=2")
qt_add_executable(card_view_tests tests/card_view_tests.cpp src/card_view.cpp src/card_view.h
 src/chats_pane.cpp src/chats_pane.h src/letter_render.cpp src/letter_render.h
 src/letter_document.cpp src/quoting.cpp src/appearance.cpp src/appearance.h assets/icons.qrc)
target_include_directories(card_view_tests PRIVATE src)
target_link_libraries(card_view_tests PRIVATE bmclient Qt6::Widgets Qt6::Test)
add_test(NAME card-view COMMAND card_view_tests)
set_tests_properties(card-view PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
qt_add_executable(appbox_client_tests tests/appbox_client_tests.cpp src/appbox_client.cpp src/appbox_client.h)
target_include_directories(appbox_client_tests PRIVATE src)
target_link_libraries(appbox_client_tests PRIVATE appbox Qt6::Core)
add_dependencies(appbox_client_tests ynotbit)
add_test(NAME appbox-client COMMAND appbox_client_tests $<TARGET_FILE:ynotbit>)
set_tests_properties(appbox-client PROPERTIES TIMEOUT 60)
qt_add_executable(miniapp_ui_tests tests/miniapp_ui_tests.cpp src/i18n.cpp src/quoting.cpp src/letter_document.cpp src/session.cpp src/session_groups.cpp src/session_miniapps.cpp src/session.h src/message_model.cpp src/message_model.h src/chats_pane.cpp src/chats_pane.h src/card_view.cpp src/card_view.h src/appbox_client.cpp src/appbox_client.h src/miniapp_dev_dialog.cpp src/miniapp_dev_dialog.h src/letter_render.cpp src/letter_render.h src/appearance.cpp src/appearance.h src/nick_client.cpp src/nick_client.h assets/icons.qrc)
target_include_directories(miniapp_ui_tests PRIVATE src)
add_coolname(miniapp_ui_tests)
add_builtin_miniapps(miniapp_ui_tests)
target_link_libraries(miniapp_ui_tests PRIVATE bmcore appbox Qt6::Widgets Qt6::Network Qt6::Test)
add_dependencies(miniapp_ui_tests ynotbit)
add_test(NAME miniapp-ui COMMAND miniapp_ui_tests $<TARGET_FILE:ynotbit>)
set_tests_properties(miniapp-ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
qt_add_executable(i18n_tests tests/i18n_tests.cpp src/i18n.cpp src/i18n.h)
target_include_directories(i18n_tests PRIVATE src)
target_link_libraries(i18n_tests PRIVATE Qt6::Core)
add_test(NAME i18n COMMAND i18n_tests)
qt_add_executable(coolname_tests tests/coolname_tests.cpp)
target_include_directories(coolname_tests PRIVATE src)
target_link_libraries(coolname_tests PRIVATE Qt6::Core)
add_coolname(coolname_tests)
add_test(NAME coolname COMMAND coolname_tests ${CMAKE_CURRENT_SOURCE_DIR})
# The notification-area icon and the second launch, without the window; the window's side is in desktop_tests.
qt_add_executable(tray_tests tests/tray_tests.cpp src/desktop_entry.cpp src/desktop_entry.h src/tray_icon.cpp src/tray_icon.h src/single_instance.cpp src/single_instance.h)
target_include_directories(tray_tests PRIVATE src)
target_link_libraries(tray_tests PRIVATE Qt6::Widgets Qt6::Network Qt6::Test)
if(APPLE)
 target_sources(tray_tests PRIVATE src/mac_integration.mm src/mac_integration.h)
 target_link_libraries(tray_tests PRIVATE "-framework AppKit" "-framework CoreServices")
endif()
# Ends the busy cursor GNOME's tray extension starts with a click in the menu (finishStartupSequence);
# without xcb's headers the app builds without it.
if(UNIX AND NOT APPLE)
 pkg_check_modules(XCB IMPORTED_TARGET xcb)
 if(XCB_FOUND)
  foreach(tray_target ynotbit desktop_tests tray_tests)
   target_link_libraries(${tray_target} PRIVATE PkgConfig::XCB)
   target_compile_definitions(${tray_target} PRIVATE YNOTBIT_HAVE_XCB)
  endforeach()
 endif()
endif()
# The local API, its events and the MCP server (docs/local-api.md), against real sockets on the
# loopback interface and a real offline Session.
qt_add_executable(api_tests tests/api_tests.cpp src/http_server.cpp src/http_server.h
 src/websocket.cpp src/websocket.h src/api_access.cpp src/api_access.h
 src/i18n.cpp src/session.cpp src/session_groups.cpp src/session_miniapps.cpp src/session.h src/appbox_client.cpp src/appbox_client.h src/message_model.cpp src/message_model.h
 src/nick_client.cpp src/nick_client.h src/appearance.cpp src/appearance.h
 src/letter_document.cpp src/letter_document.h src/quoting.cpp src/quoting.h
 src/api_ops.cpp src/api_ops.h src/local_api.cpp src/local_api.h src/api_events.cpp src/api_events.h src/mcp_server.cpp src/mcp_server.h src/api_page.cpp src/api_page.h src/mcp_stdio.cpp src/mcp_stdio.h)
target_include_directories(api_tests PRIVATE src)
add_coolname(api_tests) # session.cpp names addresses
add_api_explorer(api_tests)
target_link_libraries(api_tests PRIVATE bmcore appbox Qt6::Widgets Qt6::Network Qt6::Test)
add_test(NAME api COMMAND api_tests)
set_tests_properties(api PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 180)
# Looking for Tor on this computer (src/tor_detector.cpp), against a fake SOCKS server.
qt_add_executable(tor_detector_tests tests/tor_detector_tests.cpp)
target_link_libraries(tor_detector_tests PRIVATE bmcore Qt6::Network Qt6::Test)
add_test(NAME tor-detector COMMAND tor_detector_tests)
set_tests_properties(tor-detector PROPERTIES TIMEOUT 60)
qt_add_executable(badge_tests tests/badge_tests.cpp src/app_badge.cpp src/app_badge.h)
target_include_directories(badge_tests PRIVATE src)
target_link_libraries(badge_tests PRIVATE Qt6::Gui)
qt_add_executable(migration_tests tests/migration_tests.cpp src/data_migration.cpp src/data_migration.h)
target_include_directories(migration_tests PRIVATE src)
target_link_libraries(migration_tests PRIVATE Qt6::Core)
add_test(NAME migration COMMAND migration_tests)
add_test(NAME badge COMMAND badge_tests)
add_test(NAME tray COMMAND tray_tests)
set_tests_properties(tray PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(APPLE)
 # A click on the icon in the real menu bar, which the offscreen platform above has none of.
 # Skipped (77) where there is no window server to put the icon in.
 qt_add_executable(tray_click_tests tests/tray_click_tests.mm src/tray_icon.cpp src/tray_icon.h
  src/mac_integration.mm src/mac_integration.h)
 target_include_directories(tray_click_tests PRIVATE src)
 target_link_libraries(tray_click_tests PRIVATE Qt6::Widgets Qt6::Test "-framework AppKit" "-framework CoreServices")
 set_source_files_properties(tests/tray_click_tests.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
 add_test(NAME tray-click COMMAND tray_click_tests)
 set_tests_properties(tray-click PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=cocoa" SKIP_RETURN_CODE 77 TIMEOUT 60)
endif()
if(Python3_Interpreter_FOUND)
 add_test(NAME translations COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-translations.py)
 # The API explorer's Swagger UI ships with its licence, its NOTICE and its bundle's notices.
 add_test(NAME swagger-ui-notice COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-swagger-ui-notice.py)
 # The libraries built into the app ship with their licences, read from the sources built.
 add_test(NAME third-party-licences COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-third-party-licences.py
  ${secp256k1_SOURCE_DIR} ${miniupnpc_SOURCE_DIR})
 set_tests_properties(translations swagger-ui-notice third-party-licences PROPERTIES LABELS checks)
endif()
foreach(target ynotbit desktop_tests readme_screenshots i18n_tests)
 add_dependencies(${target} ynotbit_lrelease)
 qt_add_resources(${target} "ynotbit_translations" PREFIX "/i18n"
  BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES ${YNOTBIT_QM_FILES})
 if(QT_BASE_QM_FILES)
  qt_add_resources(${target} "qt_translations" PREFIX "/i18n"
   BASE "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_TRANSLATIONS}" FILES ${QT_BASE_QM_FILES})
 endif()
endforeach()

# --- bmclient against Qt ---------------------------------------------------------------------------
# The text, JSON, chat-format and update-notice helpers of bmclient answer as Qt did. These tests run
# Qt's own functions on random input beside them; they need Qt, so they live here, not in bmclient.
file(GLOB BMC_PARITY_TESTS CONFIGURE_DEPENDS tests/bmclient/parity/*_test.cpp)
add_executable(bmclient_parity_tests tests/bmclient/main.cpp ${BMC_PARITY_TESTS})
target_link_libraries(bmclient_parity_tests PRIVATE bmclient Qt6::Core)
add_test(NAME bmclient-parity COMMAND bmclient_parity_tests)
set_tests_properties(bmclient-parity PROPERTIES TIMEOUT 600)
label_tests(app)
