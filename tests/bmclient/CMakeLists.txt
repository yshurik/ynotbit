# Tests of bmclient with no Qt (the harness is bmc/test.h). A suite is the tests of one file, NAME_test.cpp,
# and each suite is an entry of ctest: bmclient-NAME. An area is the suites that are about one part of
# the library, and ctest knows it as a label. So one works with what one changes, and leaves the rest:
#   ctest --test-dir build -j 4 -L groups                only the area `groups`
#   ctest --test-dir build -j 4 -LE groups               all but it
#   ctest --test-dir build -R bmclient-groups_chat       one suite
#   bmclient_tests --suite groups_chat --stop            the same, up to the first test that fails
# `core` is the label of all suites here. CMakeLists.txt gives the other tests theirs: node, bots, app,
# tools and checks.
set(BMC_AREA_basics bot_trailer card chat_format foundation json pow protocol qtstream text updates
    wire)
set(BMC_AREA_mail cache client delivery golden mailbox mailbox_chat mailbox_delivery
    mailbox_import mailbox_query mined_again miniapp nickbot path pybitmessage pybm_import scenario
    sqlite vault vault_edit vault_import)
set(BMC_AREA_node node_config node_status node_supervisor node_watch)
set(BMC_AREA_groups group_book group_chan group_door group_keys group_lines group_message group_next
    group_order group_rules group_server group_state group_store group_title groups groups_asking
    groups_chat
    groups_giving groups_going_on groups_inviting groups_kinds groups_later groups_letters
    groups_requests
    groups_restoring groups_running groups_saying groups_sending groups_together groups_together_in
    reading_note)
add_executable(bmclient_tests main.cpp mailbox_cost.cpp)
foreach(area basics mail node groups)
 foreach(suite IN LISTS BMC_AREA_${area})
  target_sources(bmclient_tests PRIVATE ${suite}_test.cpp)
  add_test(NAME bmclient-${suite} COMMAND bmclient_tests --suite ${suite})
  set_tests_properties(bmclient-${suite} PROPERTIES LABELS "core;${area}")
 endforeach()
endforeach()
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
# The Qt-free half of scripts/compat-check.sh: it writes a vault and a mailbox for the previous
# release to open, and prints a report of what it reads for the two to be compared.
add_executable(storage_gen storage_gen.cpp)
target_link_libraries(storage_gen PRIVATE bmclient)
