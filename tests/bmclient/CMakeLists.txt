# Tests of bmclient with no Qt (the harness is bmc/test.h).
add_executable(bmclient_tests main.cpp foundation_test.cpp text_test.cpp json_test.cpp
    chat_format_test.cpp updates_test.cpp protocol_test.cpp wire_test.cpp pow_test.cpp
    qtstream_test.cpp vault_test.cpp vault_edit_test.cpp vault_import_test.cpp mailbox_test.cpp mailbox_query_test.cpp
    mailbox_delivery_test.cpp mailbox_import_test.cpp mailbox_chat_test.cpp pybitmessage_test.cpp pybm_import_test.cpp sqlite_test.cpp path_test.cpp cache_test.cpp
    delivery_test.cpp mined_again_test.cpp client_test.cpp scenario_test.cpp golden_test.cpp
    node_config_test.cpp node_status_test.cpp node_supervisor_test.cpp node_watch_test.cpp nickbot_test.cpp
    bot_trailer_test.cpp group_book_test.cpp group_chan_test.cpp group_keys_test.cpp group_lines_test.cpp group_message_test.cpp group_next_test.cpp group_order_test.cpp group_rules_test.cpp group_state_test.cpp group_store_test.cpp group_title_test.cpp groups_chat_test.cpp groups_inviting_test.cpp groups_kinds_test.cpp groups_letters_test.cpp groups_requests_test.cpp groups_running_test.cpp groups_saying_test.cpp groups_sending_test.cpp groups_test.cpp groups_together_test.cpp key_rounds.cpp reading_note_test.cpp)
target_link_libraries(bmclient_tests PRIVATE bmclient ntb_object_db)
target_compile_definitions(bmclient_tests PRIVATE BMC_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tests/golden"
    BMC_NICKBOT_TESTDATA="${CMAKE_SOURCE_DIR}/nickbot/testdata")
# The supervisor's tests start the real node (bmnode, defined after this directory) on every system,
# and on Windows, which has no shell scripts, a child of their own.
add_dependencies(bmclient_tests bmnode)
target_compile_definitions(bmclient_tests PRIVATE BMC_TEST_NODE="$<TARGET_FILE:bmnode>")
if(WIN32)
 add_executable(node_child node_child.cpp)
 add_dependencies(bmclient_tests node_child)
 target_compile_definitions(bmclient_tests PRIVATE BMC_TEST_CHILD="$<TARGET_FILE:node_child>")
endif()
if(MSVC)
 # The legacy preprocessor reads \u and \/ inside raw strings passed to CHECK macros as escapes.
 target_compile_options(bmclient_tests PRIVATE /Zc:preprocessor)
endif()
# One program, four ctest entries: each has a time limit of its own, and all of them together came near
# it on Windows.
foreach(part RANGE 1 4)
 add_test(NAME bmclient-${part} COMMAND bmclient_tests --part ${part}/4)
endforeach()
# The Qt-free half of scripts/compat-check.sh: it writes a vault and a mailbox for the previous
# release to open, and prints a report of what it reads for the two to be compared.
add_executable(storage_gen storage_gen.cpp)
target_link_libraries(storage_gen PRIVATE bmclient)
