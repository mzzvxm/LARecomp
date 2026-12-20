cmake_minimum_required(VERSION 3.25)
project(larecomp_servers LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(LARECOMP_SERVER_VERSION "unknown" CACHE STRING
    "Version string compiled into the servers (for example the git commit)")
set(LARECOMP_TEST_SERVER_VERSION "${LARECOMP_SERVER_VERSION}" CACHE STRING
    "Version string the server host tests expect in /status")

find_package(Threads QUIET)

set(LARECOMP_ONLINE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../src/mc_engine/online")
set(LARECOMP_MONOCYPHER "${CMAKE_CURRENT_SOURCE_DIR}/../thirdparty/monocypher/monocypher.c")
# Monocypher is C99 that also compiles as C++, so the servers-only build needs
# just one C++ compiler.
set_source_files_properties("${LARECOMP_MONOCYPHER}" PROPERTIES LANGUAGE CXX)

function(larecomp_servers_target name)
  add_executable(${name} ${ARGN})
  target_compile_definitions(${name} PRIVATE
      LARECOMP_SERVER_VERSION="${LARECOMP_SERVER_VERSION}")
  if(name MATCHES "_test$")
    target_compile_definitions(${name} PRIVATE
        LARECOMP_TEST_SERVER_VERSION="${LARECOMP_TEST_SERVER_VERSION}")
  endif()
  if(Threads_FOUND)
    target_link_libraries(${name} PRIVATE Threads::Threads)
  endif()
  if(WIN32)
    target_compile_definitions(${name} PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(${name} PRIVATE ws2_32)
  elseif(UNIX AND NOT APPLE)
    target_compile_options(${name} PRIVATE
        -D_FORTIFY_SOURCE=2 -fstack-protector-strong -fPIE)
    target_link_options(${name} PRIVATE -pie -Wl,-z,relro,-z,now)
  endif()
endfunction()

# The three servers.
larecomp_servers_target(larecomp_relay_server
    "${LARECOMP_ONLINE_DIR}/relay_server/relay_server.cpp"
    "${LARECOMP_MONOCYPHER}"
)
larecomp_servers_target(larecomp_master_server
    "${LARECOMP_ONLINE_DIR}/master_server/master_server_main.cpp"
    "${LARECOMP_ONLINE_DIR}/master_server/identity_registry.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_net.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_protocol.cpp"
    "${LARECOMP_MONOCYPHER}"
)
larecomp_servers_target(larecomp_master_server_test
    "${LARECOMP_ONLINE_DIR}/master_server/master_server_test.cpp"
    "${LARECOMP_ONLINE_DIR}/master_server/identity_registry.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_net.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_protocol.cpp"
    "${LARECOMP_MONOCYPHER}"
)
larecomp_servers_target(larecomp_rmr_server
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_server_main.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_store.cpp"
    "${LARECOMP_ONLINE_DIR}/tournament_schedule.cpp"
    "${LARECOMP_ONLINE_DIR}/tournament_awards.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_net.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_store.cpp"
)
larecomp_servers_target(larecomp_rmr_server_test
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_server_test.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_store.cpp"
    "${LARECOMP_ONLINE_DIR}/tournament_schedule.cpp"
    "${LARECOMP_ONLINE_DIR}/tournament_awards.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_net.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_store.cpp"
)

# Their host tests (no game, no SDK, no GPU).
larecomp_servers_target(larecomp_bind_address_test
    "${LARECOMP_ONLINE_DIR}/bind_address_test.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_net.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_protocol.cpp"
)
larecomp_servers_target(larecomp_durable_file_test
    "${LARECOMP_ONLINE_DIR}/durable_file_test.cpp"
)
larecomp_servers_target(larecomp_identity_registry_limits_test
    "${LARECOMP_ONLINE_DIR}/master_server/identity_registry_limits_test.cpp"
    "${LARECOMP_ONLINE_DIR}/master_server/identity_registry.cpp"
    "${LARECOMP_MONOCYPHER}"
)
larecomp_servers_target(larecomp_identity_registry_startup_test
    "${LARECOMP_ONLINE_DIR}/master_server/identity_registry_startup_test.cpp"
    "${LARECOMP_ONLINE_DIR}/master_server/identity_registry.cpp"
    "${LARECOMP_MONOCYPHER}"
)
larecomp_servers_target(larecomp_http_server_test
    "${LARECOMP_ONLINE_DIR}/http_server_test.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_net.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_protocol.cpp"
)
larecomp_servers_target(larecomp_lb_store_limits_test
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_store_limits_test.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_store.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_protocol.cpp"
)
larecomp_servers_target(larecomp_online_server_compat_test
    "${LARECOMP_ONLINE_DIR}/online_server_compat_test.cpp"
    "${LARECOMP_ONLINE_DIR}/master_server/identity_registry.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_net.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_store.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_store.cpp"
    "${LARECOMP_ONLINE_DIR}/tournament_schedule.cpp"
    "${LARECOMP_ONLINE_DIR}/tournament_awards.cpp"
    "${LARECOMP_MONOCYPHER}"
)
larecomp_servers_target(larecomp_relay_http_test
    "${LARECOMP_ONLINE_DIR}/relay_server/relay_http_test.cpp"
    "${LARECOMP_MONOCYPHER}"
)
larecomp_servers_target(larecomp_relay_privacy_test
    "${LARECOMP_ONLINE_DIR}/relay_server/relay_privacy_test.cpp"
)
larecomp_servers_target(larecomp_relay_state_test
    "${LARECOMP_ONLINE_DIR}/relay_server/relay_state_test.cpp"
    "${LARECOMP_MONOCYPHER}"
)
larecomp_servers_target(larecomp_rmr_log_test
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_log_test.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_net.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_store.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_store.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/tournament_schedule.cpp"
    "${LARECOMP_ONLINE_DIR}/tournament_awards.cpp"
)
larecomp_servers_target(larecomp_server_store_durability_test
    "${LARECOMP_ONLINE_DIR}/server_store_durability_test.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_store.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_store.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/tournament_schedule.cpp"
    "${LARECOMP_ONLINE_DIR}/tournament_awards.cpp"
)
larecomp_servers_target(larecomp_tournament_awards_test
    "${LARECOMP_ONLINE_DIR}/tournament_awards_test.cpp"
    "${LARECOMP_ONLINE_DIR}/tournament_schedule.cpp"
    "${LARECOMP_ONLINE_DIR}/tournament_awards.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_store.cpp"
)
larecomp_servers_target(larecomp_online_tool_identity_test
    "${LARECOMP_ONLINE_DIR}/online_tool/identity_commands_test.cpp"
    "${LARECOMP_ONLINE_DIR}/online_tool/identity_commands.cpp"
    "${LARECOMP_ONLINE_DIR}/online_tool/game_guard.cpp"
    "${LARECOMP_ONLINE_DIR}/online_tool/profile_ref.cpp"
    "${LARECOMP_ONLINE_DIR}/online_tool/online_tool.cpp"
    "${LARECOMP_ONLINE_DIR}/online_tool/online_tool_remote.cpp"
    "${LARECOMP_ONLINE_DIR}/server_browser/browser_query.cpp"
    "${LARECOMP_ONLINE_DIR}/relay_info.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_net.cpp"
    "${LARECOMP_ONLINE_DIR}/rate_my_ride/rmr_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/leaderboards/lb_protocol.cpp"
    "${LARECOMP_ONLINE_DIR}/tournament_schedule.cpp"
    "${LARECOMP_ONLINE_DIR}/identity/identity_core.cpp"
    "${LARECOMP_ONLINE_DIR}/identity/identity_net.cpp"
    "${LARECOMP_ONLINE_DIR}/identity/identity_rename.cpp"
    "${LARECOMP_ONLINE_DIR}/master_server/identity_registry.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/profile/larecomp_profile_store.cpp"
    "${LARECOMP_MONOCYPHER}"
)
if(WIN32)
  target_link_libraries(larecomp_online_tool_identity_test PRIVATE shell32 crypt32)
endif()

enable_testing()
foreach(test_target
    larecomp_bind_address_test
    larecomp_durable_file_test
    larecomp_http_server_test
    larecomp_identity_registry_limits_test
    larecomp_identity_registry_startup_test
    larecomp_lb_store_limits_test
    larecomp_master_server_test
    larecomp_online_server_compat_test
    larecomp_online_tool_identity_test
    larecomp_relay_http_test
    larecomp_relay_privacy_test
    larecomp_relay_state_test
    larecomp_rmr_log_test
    larecomp_rmr_server_test
    larecomp_server_store_durability_test
    larecomp_tournament_awards_test)
  add_test(NAME ${test_target} COMMAND ${test_target})
endforeach()
