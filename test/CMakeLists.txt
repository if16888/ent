get_property(ENT_ENABLE_SQLITE CACHE ENT_ENABLE_SQLITE PROPERTY VALUE)
get_property(ENT_ENABLE_MYSQL CACHE ENT_ENABLE_MYSQL PROPERTY VALUE)
get_property(ENT_ENABLE_PGSQL CACHE ENT_ENABLE_PGSQL PROPERTY VALUE)
get_property(ENT_SQLITE_FOUND CACHE ENT_SQLITE_FOUND PROPERTY VALUE)
get_property(ENT_MYSQL_FOUND CACHE ENT_MYSQL_FOUND PROPERTY VALUE)
get_property(ENT_PGSQL_FOUND CACHE ENT_PGSQL_FOUND PROPERTY VALUE)

add_compile_definitions(
  ENT_ENABLE_SQLITE=$<BOOL:${ENT_ENABLE_SQLITE}>
  ENT_ENABLE_MYSQL=$<BOOL:${ENT_ENABLE_MYSQL}>
  ENT_ENABLE_PGSQL=$<BOOL:${ENT_ENABLE_PGSQL}>
  ENT_SQLITE_FOUND=$<BOOL:${ENT_SQLITE_FOUND}>
  ENT_MYSQL_FOUND=$<BOOL:${ENT_MYSQL_FOUND}>
  ENT_PGSQL_FOUND=$<BOOL:${ENT_PGSQL_FOUND}>
)

function(ent_test_link_db_deps target)
  if(ENT_SQLITE_FOUND AND ENT_SQLITE_INCLUDE_DIR)
    target_include_directories(${target} PRIVATE ${ENT_SQLITE_INCLUDE_DIR})
  endif()
  if(ENT_MYSQL_FOUND AND ENT_MYSQL_INCLUDE_DIR)
    target_include_directories(${target} PRIVATE ${ENT_MYSQL_INCLUDE_DIR})
  endif()
  if(ENT_PGSQL_FOUND AND ENT_PGSQL_INCLUDE_DIR)
    target_include_directories(${target} PRIVATE ${ENT_PGSQL_INCLUDE_DIR})
  endif()

  get_target_property(target_type ${target} TYPE)
  if(target_type STREQUAL "OBJECT_LIBRARY")
    return()
  endif()

  if(ENT_SQLITE_FOUND AND ENT_SQLITE_LIBRARY)
    target_link_libraries(${target} PRIVATE ${ENT_SQLITE_LIBRARY})
  endif()
  if(ENT_MYSQL_FOUND AND ENT_MYSQL_LIBRARY)
    target_link_libraries(${target} PRIVATE ${ENT_MYSQL_LIBRARY})
  endif()
  if(ENT_PGSQL_FOUND AND ENT_PGSQL_LIBRARY)
    target_link_libraries(${target} PRIVATE ${ENT_PGSQL_LIBRARY})
  endif()

  foreach(runtime ${ENT_SQLITE_RUNTIME} ${ENT_MYSQL_RUNTIME} ${ENT_PGSQL_RUNTIME})
    if(runtime)
      add_custom_command(
        TARGET ${target}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
          ${runtime}
          $<TARGET_FILE_DIR:${target}>
      )
    endif()
  endforeach()
endfunction()

if(DEFINED ENT_MSG_GENERATED_DIR)
  include_directories(${ENT_MSG_GENERATED_DIR})
endif()

add_executable(
  test_ent_init
  test_ent_init.c
  ../comm/ent_init.c
)

target_compile_definitions(test_ent_init PRIVATE ENT_INIT_TEST_HOOKS=1)

target_include_directories(
  test_ent_init
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(TARGET ent_msg_codegen)
  add_dependencies(test_ent_init ent_msg_codegen)
endif()

add_test(NAME test_ent_init COMMAND test_ent_init)

add_executable(
  test_ent_init_concurrency
  test_ent_init_concurrency.c
)

target_include_directories(
  test_ent_init_concurrency
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

target_link_libraries(test_ent_init_concurrency PRIVATE ${ENT_TEST_PUBLIC_TARGET})

if(APPLE OR UNIX)
  target_link_libraries(test_ent_init_concurrency PRIVATE pthread)
endif()

add_test(NAME test_ent_init_concurrency COMMAND test_ent_init_concurrency)

add_executable(test_ent_msg test_ent_msg.c)
target_link_libraries(test_ent_msg PRIVATE ${ENT_TEST_PUBLIC_TARGET})
# Windows does not export the raw legacy data table from the DLL. Keep
# the complete catalog ABI assertion in the existing static test gate.
if(TARGET ent_s)
  target_compile_definitions(test_ent_msg PRIVATE ENT_TEST_LEGACY_MSG_CATALOG=1)
endif()
add_test(NAME test_ent_msg COMMAND test_ent_msg)

add_executable(test_ent_script test_ent_script.c)
target_include_directories(test_ent_script PRIVATE ../comm)
target_link_libraries(test_ent_script PRIVATE ${ENT_TEST_PUBLIC_TARGET})
if(APPLE OR UNIX)
  target_link_libraries(test_ent_script PRIVATE pthread)
endif()
add_test(NAME test_ent_script COMMAND test_ent_script)

add_executable(test_ent_script_lifecycle test_ent_script_lifecycle.c)
target_link_libraries(test_ent_script_lifecycle PRIVATE ${ENT_TEST_PUBLIC_TARGET})
set(ENT_SCRIPT_FIXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/lua")
add_test(NAME test_ent_script_lifecycle
  COMMAND test_ent_script_lifecycle "${ENT_SCRIPT_FIXTURE_DIR}")
set_tests_properties(test_ent_script_lifecycle PROPERTIES TIMEOUT 30)

if(ENT_ENABLE_LUA)
  # Do not add test hooks to the shipping library or its public headers.
  add_executable(test_ent_script_init_failure test_ent_script_lifecycle.c ../comm/ent_script.c)
  target_compile_definitions(test_ent_script_init_failure PRIVATE
    ENT_ENABLE_LUA=1 ENT_SCRIPT_INIT_TEST_HOOKS=1)
  target_include_directories(test_ent_script_init_failure PRIVATE ../inc)
  if(ENT_LUA_TARGET)
    target_link_libraries(test_ent_script_init_failure PRIVATE ${ENT_LUA_TARGET})
  else()
    target_link_libraries(test_ent_script_init_failure PRIVATE ${ENT_LUA_DEP_TARGET})
  endif()
  if(APPLE OR UNIX)
    target_link_libraries(test_ent_script_init_failure PRIVATE pthread)
  endif()
  add_test(NAME test_ent_script_init_failure
    COMMAND test_ent_script_init_failure "${ENT_SCRIPT_FIXTURE_DIR}")
  set_tests_properties(test_ent_script_init_failure PROPERTIES TIMEOUT 30)
endif()

# Preserve the existing upstream gate for either selected Lua provider.
# Its usage requirements come from the selected target, never mixed headers.
if(ENT_ENABLE_LUA AND (ENT_LUA_TARGET OR ENT_LUA_DEP_TARGET))
  add_executable(test_lua_upstream test_lua_upstream.c)
  if(ENT_LUA_TARGET)
    target_link_libraries(test_lua_upstream PRIVATE ${ENT_LUA_TARGET})
  else()
    target_link_libraries(test_lua_upstream PRIVATE ${ENT_LUA_DEP_TARGET})
  endif()
  if(APPLE OR UNIX)
    target_link_libraries(test_lua_upstream PRIVATE m)
  endif()
  add_test(NAME test_lua_upstream COMMAND test_lua_upstream)
endif()

add_executable(
  test_utl_dll
  test_utl_dll.c
  test_runtime_stub.c
  ../comm/utl_dll.c
)

target_include_directories(
  test_utl_dll
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

add_test(NAME test_utl_dll COMMAND test_utl_dll)

add_executable(
  test_utl_thread
  test_utl_thread.c
  test_runtime_stub.c
  ../comm/utl_thread.c
)

target_compile_definitions(test_utl_thread PRIVATE ENT_UTL_THREAD_TEST_HOOKS=1)

target_include_directories(
  test_utl_thread
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(test_utl_thread PRIVATE pthread)
endif()

add_test(NAME test_utl_thread COMMAND test_utl_thread)

add_executable(
  test_utl_lock_cv
  test_utl_lock_cv.c
  test_runtime_stub.c
  ../comm/utl_thread.c
)

target_include_directories(
  test_utl_lock_cv
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(test_utl_lock_cv PRIVATE pthread)
endif()

add_test(NAME test_utl_lock_cv COMMAND test_utl_lock_cv)

add_executable(
  test_ent_thread
  test_ent_thread.c
  test_runtime_stub.c
  ../comm/ent_thread.c
  ../comm/utl_thread.c
  ../comm/utl_dll.c
  ../comm/utl_timer.c
)

target_compile_definitions(test_ent_thread PRIVATE ENT_THREAD_TEST_HOOKS=1)

target_include_directories(
  test_ent_thread
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(test_ent_thread PRIVATE pthread)
endif()

if(WIN32)
  target_link_libraries(test_ent_thread PRIVATE Winmm)
endif()

if(UNIX AND NOT APPLE)
  target_link_libraries(test_ent_thread PRIVATE rt)
endif()

add_test(NAME test_ent_thread COMMAND test_ent_thread)
add_test(NAME test_ent_thread_exit COMMAND test_ent_thread --exit-lifecycle)
set_tests_properties(test_ent_thread_exit PROPERTIES TIMEOUT 20)

add_executable(
  test_ent_thread_failures
  test_ent_thread_failures.c
  test_runtime_stub.c
)

target_include_directories(
  test_ent_thread_failures
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(test_ent_thread_failures PRIVATE pthread)
endif()

add_test(NAME test_ent_thread_failures COMMAND test_ent_thread_failures)

add_executable(
  test_utl_tpool
  test_utl_tpool.c
  test_runtime_stub.c
  ../comm/utl_tpool.c
  ../comm/utl_thread.c
  ../comm/utl_dll.c
)

target_compile_definitions(test_utl_tpool PRIVATE ENT_TPOOL_TEST_HOOKS=1)

target_include_directories(
  test_utl_tpool
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(test_utl_tpool PRIVATE pthread)
endif()

add_test(NAME test_utl_tpool COMMAND test_utl_tpool)

add_executable(
  test_utl_tpool_lifecycle
  test_utl_tpool_lifecycle.c
  test_runtime_stub.c
  ../comm/utl_tpool.c
  ../comm/utl_thread.c
  ../comm/utl_dll.c
)

target_include_directories(
  test_utl_tpool_lifecycle
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(test_utl_tpool_lifecycle PRIVATE pthread)
endif()

add_test(NAME test_utl_tpool_lifecycle COMMAND test_utl_tpool_lifecycle)

add_executable(
  test_utl_tpool_integration
  test_utl_tpool_integration.c
  test_runtime_stub.c
  ../comm/utl_tpool.c
  ../comm/ent_thread.c
  ../comm/utl_thread.c
  ../comm/utl_dll.c
  ../comm/utl_timer.c
)

target_include_directories(
  test_utl_tpool_integration
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(test_utl_tpool_integration PRIVATE pthread)
endif()

if(WIN32)
  target_link_libraries(test_utl_tpool_integration PRIVATE Winmm)
endif()

if(UNIX AND NOT APPLE)
  target_link_libraries(test_utl_tpool_integration PRIVATE rt)
endif()

add_test(NAME test_utl_tpool_integration COMMAND test_utl_tpool_integration)

add_executable(
  test_utl_timer
  test_utl_timer.c
  test_runtime_stub.c
  ../comm/utl_timer.c
  ../comm/utl_thread.c
  ../comm/utl_dll.c
)

target_compile_definitions(test_utl_timer PRIVATE ENT_TIMER_TEST_HOOKS=1)

target_include_directories(
  test_utl_timer
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(test_utl_timer PRIVATE pthread)
endif()

if(WIN32)
  target_link_libraries(test_utl_timer PRIVATE Winmm)
endif()

if(UNIX AND NOT APPLE)
  target_link_libraries(test_utl_timer PRIVATE rt)
endif()

add_test(NAME test_utl_timer COMMAND test_utl_timer)

if(UNIX AND NOT APPLE)
  add_executable(
    test_utl_timer_thread_safety
    test_utl_timer_thread_safety.c
    test_runtime_stub.c
    ../comm/utl_timer.c
    ../comm/utl_thread.c
    ../comm/utl_dll.c
  )

  target_compile_definitions(test_utl_timer_thread_safety PRIVATE ENT_TIMER_TEST_HOOKS=1)

  target_include_directories(
    test_utl_timer_thread_safety
    PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/../inc
      ${CMAKE_CURRENT_SOURCE_DIR}/../comm
  )

  target_link_libraries(test_utl_timer_thread_safety PRIVATE pthread)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(test_utl_timer_thread_safety PRIVATE rt)
  endif()

  add_test(NAME test_utl_timer_thread_safety COMMAND test_utl_timer_thread_safety)
endif()

add_executable(
  test_utl_socket
  test_utl_socket.c
  test_runtime_stub.c
  ../comm/utl_socket.c
)

target_include_directories(
  test_utl_socket
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(WIN32)
  target_link_libraries(test_utl_socket PRIVATE Ws2_32)
endif()

add_test(NAME test_utl_socket COMMAND test_utl_socket)

if(ENT_SQLITE_FOUND)
  # Share the DB wrapper and other backends between the two SQLite budgets.
  add_library(test_ent_db_common OBJECT
    test_runtime_stub.c
    ../comm/ent_db.c
    ../comm/ent_db_mysql.c
    ../comm/ent_db_pgsql.c
    ../comm/utl_thread.c)
  target_compile_definitions(test_ent_db_common PRIVATE LINKING_LIBENT ENT_DB_TEST_HOOKS=1)
  target_include_directories(test_ent_db_common PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm)
  ent_test_link_db_deps(test_ent_db_common)
  add_dependencies(test_ent_db_common ent_msg_codegen)

  add_executable(
    test_ent_db
    test_ent_db.c
    ../comm/ent_db_sqlite.c
    $<TARGET_OBJECTS:test_ent_db_common>
  )

  target_compile_definitions(test_ent_db PRIVATE ENT_DB_TEST_HOOKS=1)
  target_include_directories(
    test_ent_db
    PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/../inc
      ${CMAKE_CURRENT_SOURCE_DIR}/../comm
  )

  ent_test_link_db_deps(test_ent_db)
  if(APPLE OR UNIX)
    target_link_libraries(test_ent_db PRIVATE pthread)
  endif()
  add_test(NAME test_ent_db COMMAND test_ent_db)

  add_executable(
    test_ent_db_sqlite_partial_row
    test_ent_db_sqlite_partial_row.c
    test_runtime_stub.c
    ../comm/ent_db_sqlite.c
  )

  target_compile_definitions(
    test_ent_db_sqlite_partial_row
    PRIVATE
      ENT_DB_MAX_RESULT_BYTES=8
  )

  target_include_directories(
    test_ent_db_sqlite_partial_row
    PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/../inc
      ${CMAKE_CURRENT_SOURCE_DIR}/../comm
  )

  ent_test_link_db_deps(test_ent_db_sqlite_partial_row)
  add_test(NAME test_ent_db_sqlite_partial_row COMMAND test_ent_db_sqlite_partial_row)

  add_executable(
    test_ent_db_sqlite_cells
    test_ent_db_sqlite_cells.c
    ../comm/ent_db_sqlite.c
    $<TARGET_OBJECTS:test_ent_db_common>
  )
  # Exercise ordinary small results with a target-local cell budget.
  target_compile_definitions(test_ent_db_sqlite_cells PRIVATE ENT_DB_MAX_RESULT_CELLS=45)
  target_include_directories(test_ent_db_sqlite_cells PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm)
  ent_test_link_db_deps(test_ent_db_sqlite_cells)
  if(APPLE OR UNIX)
    target_link_libraries(test_ent_db_sqlite_cells PRIVATE pthread)
  endif()
  add_test(NAME test_ent_db_sqlite_cells COMMAND test_ent_db_sqlite_cells)
endif()

add_executable(
  test_ent_log
  test_ent_log.c
  ../comm/ent_log_core.c
  ../comm/ent_log_writer.c
  ../comm/ent_log_options.c
  ../comm/ent_log_compat.c
  ../comm/utl_thread.c
  ../comm/utl_dll.c
)

target_include_directories(
  test_ent_log
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(test_ent_log PRIVATE pthread)
endif()

target_compile_definitions(test_ent_log PRIVATE ENT_LOG_TEST_HOOKS=1)
add_test(NAME test_ent_log COMMAND test_ent_log)

add_executable(
  test_ent_log_flush_deadline
  test_ent_log_flush_deadline.c
  ../comm/ent_log_core.c
  ../comm/ent_log_writer.c
  ../comm/ent_log_options.c
  ../comm/ent_log_compat.c
  ../comm/utl_thread.c
  ../comm/utl_dll.c
)

target_include_directories(
  test_ent_log_flush_deadline
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(test_ent_log_flush_deadline PRIVATE pthread)
endif()

target_compile_definitions(test_ent_log_flush_deadline PRIVATE ENT_LOG_FLUSH_TEST_HOOKS=1)
add_test(NAME test_ent_log_flush_deadline COMMAND test_ent_log_flush_deadline)
set_tests_properties(test_ent_log_flush_deadline PROPERTIES TIMEOUT 30)

add_executable(
  test_ent_shm
  test_ent_shm.c
)

target_compile_definitions(test_utl_socket PRIVATE ENT_SOCKET_TEST_HOOKS=1)

target_include_directories(
  test_ent_shm
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

target_link_libraries(test_ent_shm PRIVATE ${ENT_TEST_PUBLIC_TARGET})

add_test(NAME test_ent_shm COMMAND test_ent_shm)

if(ENT_ENABLE_SQLITE AND (NOT WIN32 OR ENT_SQLITE_LIBRARY))
  add_executable(
  test_security
  test_security.c
  ../comm/ent_init.c
  ../comm/ent_log_core.c
  ../comm/ent_log_writer.c
  ../comm/ent_log_options.c
  ../comm/ent_log_compat.c
  ../comm/ent_db.c
  ../comm/ent_db_sqlite.c
  ../comm/ent_db_mysql.c
    ../comm/ent_db_pgsql.c
    ../comm/utl_thread.c
    ../comm/utl_dll.c
  )

  target_include_directories(
    test_security
    PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/../inc
      ${CMAKE_CURRENT_SOURCE_DIR}/../comm
  )

  if(TARGET ent_msg_codegen)
    add_dependencies(test_security ent_msg_codegen)
  endif()

  target_compile_definitions(
    test_security
    PRIVATE
      ENT_ENABLE_SQLITE=1
      ENT_ENABLE_MYSQL=$<BOOL:${ENT_ENABLE_MYSQL}>
      ENT_ENABLE_PGSQL=$<BOOL:${ENT_PGSQL_FOUND}>
  )

  if(WIN32)
    if(ENT_SQLITE_INCLUDE_DIR)
      target_include_directories(test_security PRIVATE ${ENT_SQLITE_INCLUDE_DIR})
    endif()
    if(ENT_MYSQL_INCLUDE_DIR)
      target_include_directories(test_security PRIVATE ${ENT_MYSQL_INCLUDE_DIR})
    endif()
    if(ENT_PGSQL_INCLUDE_DIR)
      target_include_directories(test_security PRIVATE ${ENT_PGSQL_INCLUDE_DIR})
    endif()
    target_link_libraries(test_security PRIVATE ${ENT_SQLITE_LIBRARY})
    if(ENT_SQLITE_RUNTIME)
      add_custom_command(
        TARGET test_security
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
          ${ENT_SQLITE_RUNTIME}
          $<TARGET_FILE_DIR:test_security>
      )
    endif()
    if(ENT_MYSQL_INCLUDE_DIR)
      target_include_directories(test_security PRIVATE ${ENT_MYSQL_INCLUDE_DIR})
    endif()
    if(ENT_MYSQL_LIBRARY)
      target_link_libraries(test_security PRIVATE ${ENT_MYSQL_LIBRARY})
    endif()
    if(ENT_MYSQL_RUNTIME)
      add_custom_command(
        TARGET test_security
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
          ${ENT_MYSQL_RUNTIME}
          $<TARGET_FILE_DIR:test_security>
      )
    endif()
  else()
    target_link_libraries(test_security PRIVATE pthread sqlite3)
    if(ENT_MYSQL_LIBRARY)
      target_link_libraries(test_security PRIVATE ${ENT_MYSQL_LIBRARY})
    endif()
  endif()

  if(ENT_PGSQL_FOUND AND ENT_PGSQL_LIBRARY)
      target_include_directories(test_security PRIVATE ${ENT_PGSQL_INCLUDE_DIR})
      target_link_libraries(test_security PRIVATE ${ENT_PGSQL_LIBRARY})
  endif()
  if(ENT_MYSQL_INCLUDE_DIR)
    target_include_directories(test_security PRIVATE ${ENT_MYSQL_INCLUDE_DIR})
  endif()
  add_test(NAME test_security COMMAND test_security)
endif()

add_executable(
  perf_utl_socket
  perf_utl_socket.c
  test_runtime_stub.c
  ../comm/utl_socket.c
)

target_include_directories(
  perf_utl_socket
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(perf_utl_socket PRIVATE pthread)
endif()

if(WIN32)
  target_link_libraries(perf_utl_socket PRIVATE Ws2_32)
endif()

add_executable(
  perf_utl_timer
  perf_utl_timer.c
  test_runtime_stub.c
  ../comm/utl_timer.c
  ../comm/utl_thread.c
  ../comm/utl_dll.c
)

target_include_directories(
  perf_utl_timer
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(perf_utl_timer PRIVATE pthread)
endif()

if(WIN32)
  target_link_libraries(perf_utl_timer PRIVATE Winmm)
endif()

if(UNIX AND NOT APPLE)
  target_link_libraries(perf_utl_timer PRIVATE rt)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Experimental benchmark only: independent of ent timer runtime/API.
  add_executable(perf_timerfd_scale perf_timerfd_scale.c)
  target_link_libraries(perf_timerfd_scale PRIVATE pthread)
  # Intentional diagnostic: a blocked callback in one dispatcher delays
  # unrelated timers. It does not validate lifecycle/API equivalence.
  add_test(NAME test_timerfd_dispatch_hol COMMAND perf_timerfd_scale --selftest-hol)
  set_tests_properties(test_timerfd_dispatch_hol PROPERTIES TIMEOUT 10)
  # Separate test-only bounded callback-worker contract model.
  # Not a production timerfd integration or public API.
  add_executable(test_timerfd_executor_model test_timerfd_executor_model.c)
  target_link_libraries(test_timerfd_executor_model PRIVATE pthread)
  add_test(NAME test_timerfd_executor_model COMMAND test_timerfd_executor_model)
  set_tests_properties(test_timerfd_executor_model PROPERTIES TIMEOUT 15)
  # Experimental real timerfd/epoll expiry with bounded callback workers.
  # Isolated fixture: not linked into ent and not a public Timer backend.
  add_executable(test_timerfd_dispatch_executor test_timerfd_dispatch_executor.c)
  target_link_libraries(test_timerfd_dispatch_executor PRIVATE pthread)
  add_test(NAME test_timerfd_dispatch_executor COMMAND test_timerfd_dispatch_executor)
  set_tests_properties(test_timerfd_dispatch_executor PROPERTIES TIMEOUT 15)
endif()

if(UNIX AND NOT APPLE)
  add_executable(
    perf_timer_scale
    perf_timer_scale.c
    test_runtime_stub.c
    ../comm/utl_timer.c
    ../comm/utl_thread.c
    ../comm/utl_dll.c
  )
  target_include_directories(perf_timer_scale PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
  )
  target_link_libraries(perf_timer_scale PRIVATE pthread rt)
  # Private test-only deadline tracing; does not alter the shipping library.
  target_compile_definitions(perf_timer_scale PRIVATE ENT_TIMER_TEST_HOOKS=1)

  add_executable(
    perf_utl_timer_rt
    perf_utl_timer_rt.c
    test_runtime_stub.c
    ../comm/utl_timer.c
    ../comm/utl_thread.c
    ../comm/utl_dll.c
  )

  target_include_directories(
    perf_utl_timer_rt
    PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/../inc
      ${CMAKE_CURRENT_SOURCE_DIR}/../comm
  )

  target_link_libraries(perf_utl_timer_rt PRIVATE pthread)
  target_link_libraries(perf_utl_timer_rt PRIVATE rt)
endif()

add_executable(
  perf_utl_tpool
  perf_utl_tpool.c
  test_runtime_stub.c
  ../comm/utl_tpool.c
  ../comm/utl_thread.c
  ../comm/utl_dll.c
  ../comm/ent_thread.c
  ../comm/utl_timer.c
)

target_include_directories(
  perf_utl_tpool
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(perf_utl_tpool PRIVATE pthread)
endif()

if(WIN32)
  target_link_libraries(perf_utl_tpool PRIVATE Winmm)
endif()

# Verify that an interrupted benchmark producer drains accepted tasks and closes
add_test(NAME test_perf_utl_tpool_submit_failure COMMAND perf_utl_tpool --test-submit-failure)
set_tests_properties(test_perf_utl_tpool_submit_failure PROPERTIES TIMEOUT 20)

add_executable(
  perf_ent_log
  perf_ent_log.c
  test_runtime_stub.c
  ../comm/ent_log_core.c
  ../comm/ent_log_writer.c
  ../comm/ent_log_options.c
  ../comm/ent_log_compat.c
  ../comm/utl_thread.c
  ../comm/utl_dll.c
)

target_include_directories(
  perf_ent_log
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm
)

if(APPLE OR UNIX)
  target_link_libraries(perf_ent_log PRIVATE pthread)
endif()

# A failed partial worker launch must never free contexts while writers still run.
add_test(NAME test_perf_ent_log_partial_start COMMAND perf_ent_log --test-partial-start)
set_tests_properties(test_perf_ent_log_partial_start PROPERTIES TIMEOUT 20)
add_test(NAME test_perf_ent_log_accounting COMMAND perf_ent_log --test-accounting)
set_tests_properties(test_perf_ent_log_accounting PROPERTIES TIMEOUT 30)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME test_log_baseline_collector
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/test_log_baseline.py")
set_tests_properties(test_log_baseline_collector PROPERTIES TIMEOUT 20)


add_executable(test_ent_db_limits test_ent_db_limits.c)
target_include_directories(test_ent_db_limits PRIVATE ../inc)
target_link_libraries(test_ent_db_limits PRIVATE ${ENT_TEST_PUBLIC_TARGET})
add_test(NAME test_ent_db_limits COMMAND test_ent_db_limits)

if(ENT_MYSQL_FOUND AND ENT_PGSQL_FOUND)
  add_executable(test_ent_db_limits_live test_ent_db_limits_live.c)
  target_include_directories(test_ent_db_limits_live PRIVATE ../inc)
  target_link_libraries(test_ent_db_limits_live PRIVATE ${ENT_TEST_PUBLIC_TARGET})
  add_test(NAME test_ent_db_limits_live COMMAND test_ent_db_limits_live)
  set_tests_properties(test_ent_db_limits_live PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
endif()

if(TARGET ent_s AND ENT_ENABLE_MYSQL AND ENT_MYSQL_FOUND)
  add_executable(test_ent_db_mysql_results test_ent_db_mysql_results.c)
  target_include_directories(test_ent_db_mysql_results PRIVATE ../inc ../comm ${ENT_MYSQL_INCLUDE_DIR})
  target_link_libraries(test_ent_db_mysql_results PRIVATE ent_s)
  ent_test_link_db_deps(test_ent_db_mysql_results)
  add_test(NAME test_ent_db_mysql_results COMMAND test_ent_db_mysql_results)
endif()

# Private allocation helper contract: deterministic failure/overflow coverage.
if(TARGET ent_s)
  add_executable(test_utl_malloc test_utl_malloc.c)
  target_include_directories(test_utl_malloc PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm)
  target_link_libraries(test_utl_malloc PRIVATE ent_s)
  add_test(NAME test_utl_malloc COMMAND test_utl_malloc)
endif()

if(TARGET ent_s AND ENT_ENABLE_PGSQL AND ENT_PGSQL_FOUND)
  add_executable(test_ent_pgsql_rewrite
    test_ent_pgsql_rewrite.c
    ../comm/ent_db_pgsql.c)
  target_compile_definitions(test_ent_pgsql_rewrite PRIVATE ENT_DB_PGSQL_LEX_TEST_HOOKS=1)
  target_include_directories(test_ent_pgsql_rewrite PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm)
  ent_test_link_db_deps(test_ent_pgsql_rewrite)
  target_link_libraries(test_ent_pgsql_rewrite PRIVATE ent_s)
  add_test(NAME test_ent_pgsql_rewrite COMMAND test_ent_pgsql_rewrite)
endif()

if(TARGET ent_s AND ENT_ENABLE_PGSQL AND ENT_PGSQL_FOUND)
  add_executable(test_ent_db_pgsql_results
    test_ent_db_pgsql_results.c
    ../comm/ent_db_pgsql.c)
  target_compile_definitions(test_ent_db_pgsql_results PRIVATE ENT_DB_PGSQL_RESULT_TEST_HOOKS=1)
  if(TARGET ent_msg_codegen)
    add_dependencies(test_ent_db_pgsql_results ent_msg_codegen)
  endif()
  target_include_directories(test_ent_db_pgsql_results PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm)
  ent_test_link_db_deps(test_ent_db_pgsql_results)
  target_link_libraries(test_ent_db_pgsql_results PRIVATE ent_s)
  add_test(NAME test_ent_db_pgsql_results COMMAND test_ent_db_pgsql_results)
endif()

if(TARGET ent_s AND ENT_ENABLE_SQLITE AND ENT_SQLITE_FOUND)
  add_executable(test_sqlite_write_callback test_sqlite_write_callback.c)
  target_include_directories(test_sqlite_write_callback PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../comm)
  ent_test_link_db_deps(test_sqlite_write_callback)
  target_link_libraries(test_sqlite_write_callback PRIVATE ent_s)
  add_test(NAME test_sqlite_write_callback COMMAND test_sqlite_write_callback)
endif()

if(ENT_ENABLE_SQLITE AND ENT_SQLITE_FOUND)
  add_executable(test_ent_db_sqlite_contract test_ent_db_sqlite_contract.c)
  if(TARGET ent_msg_codegen)
    add_dependencies(test_ent_db_sqlite_contract ent_msg_codegen)
  endif()
  target_include_directories(test_ent_db_sqlite_contract PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../inc)
  ent_test_link_db_deps(test_ent_db_sqlite_contract)
  target_link_libraries(test_ent_db_sqlite_contract PRIVATE ${ENT_TEST_PUBLIC_TARGET})
  add_test(NAME test_ent_db_sqlite_contract COMMAND test_ent_db_sqlite_contract)
endif()

add_executable(test_utl_time test_utl_time.c ../comm/utl_time.c)
add_dependencies(test_utl_time ent_msg_codegen)
target_include_directories(test_utl_time PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../inc)
add_test(NAME test_utl_time COMMAND test_utl_time)
if(UNIX)
  add_executable(test_utl_time_faults test_utl_time_faults.c ../comm/utl_time.c)
  add_dependencies(test_utl_time_faults ent_msg_codegen)
  target_include_directories(test_utl_time_faults PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../inc)
  target_compile_definitions(test_utl_time_faults PRIVATE clock_gettime=iUTL_TestClockGettime)
  add_test(NAME test_utl_time_faults COMMAND test_utl_time_faults)
endif()

# Source-level fixtures use ordinary extern declarations. Public shared
# consumers must retain DLL import declarations on Windows.
get_property(_ent_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_ent_target IN LISTS _ent_test_targets)
  get_target_property(_ent_target_type ${_ent_target} TYPE)
  if(_ent_target_type STREQUAL "EXECUTABLE")
    get_target_property(_ent_test_links ${_ent_target} LINK_LIBRARIES)
    if(NOT "ent" IN_LIST _ent_test_links)
      target_compile_definitions(${_ent_target} PRIVATE LINKING_LIBENT)
    endif()
    add_dependencies(${_ent_target} ent_msg_codegen)
  endif()
endforeach()
