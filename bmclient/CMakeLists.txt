# bmclient: the client's core with no Qt. The Qt app reaches it through the wrappers in src/.
add_library(bmclient STATIC
 src/bot_trailer.cpp src/bytes.cpp src/cache.cpp src/card.cpp src/chat_format.cpp src/client.cpp src/clock.cpp src/delivery.cpp src/group_book.cpp src/group_chan.cpp src/group_json.cpp src/group_keys.cpp src/group_lines.cpp src/group_message.cpp src/group_next.cpp src/group_rules.cpp src/group_seal.cpp src/group_server.cpp src/group_state.cpp src/group_store.cpp src/group_store_chat.cpp src/group_store_out.cpp src/group_store_people.cpp src/group_title.cpp src/group_undo.cpp src/groups.cpp src/groups_asking.cpp src/groups_later.cpp src/groups_people.cpp src/groups_reading.cpp src/groups_requests.cpp src/groups_restoring.cpp src/groups_running.cpp src/groups_saying.cpp src/groups_sending.cpp src/hash.cpp src/json.cpp src/mailbox.cpp src/mailbox_chats.cpp src/miniapp.cpp src/miniapp_store.cpp src/node_config.cpp src/nickbot.cpp src/node_status.cpp src/node_supervisor_posix.cpp src/node_supervisor_windows.cpp src/path.cpp src/phrase.cpp src/pow.cpp src/protocol.cpp src/pybitmessage.cpp src/pybm_import.cpp src/qtstream.cpp src/random.cpp src/reading_note.cpp src/records.cpp src/secret.cpp src/sqlite.cpp src/text.cpp src/updates.cpp src/vault.cpp src/wire.cpp)
target_include_directories(bmclient PUBLIC include)
target_compile_features(bmclient PUBLIC cxx_std_20)
target_link_libraries(bmclient PUBLIC notbit_codec secp256k1 OpenSSL::Crypto PkgConfig::SODIUM
 PkgConfig::SQLCIPHER Threads::Threads)
# Unicode's tables, for the form a group's title takes before it goes into the keys. The version
# stays (third_party/utf8proc/README.md says why).
add_library(utf8proc STATIC ${CMAKE_SOURCE_DIR}/third_party/utf8proc/utf8proc.c)
target_include_directories(utf8proc PUBLIC ${CMAKE_SOURCE_DIR}/third_party/utf8proc)
target_compile_definitions(utf8proc PUBLIC UTF8PROC_STATIC)
add_library(miniz STATIC ${CMAKE_SOURCE_DIR}/third_party/miniz/miniz.c)
target_include_directories(miniz PUBLIC ${CMAKE_SOURCE_DIR}/third_party/miniz)
target_link_libraries(bmclient PRIVATE utf8proc PUBLIC miniz)
# SQLCipher needs the codec switch at compile time, as the Qt storage did.
target_compile_definitions(bmclient PUBLIC SQLITE_HAS_CODEC)
if(MSVC)
 target_compile_options(bmclient PRIVATE /utf-8 /FI "${CMAKE_SOURCE_DIR}/src/msvc_ssize_t.h")
else()
 target_compile_options(bmclient PRIVATE -Wno-deprecated-declarations -include sys/types.h)
endif()
