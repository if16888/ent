cmake_minimum_required(VERSION 3.15)
project(ent_lua_shared_provider C)

# A real external Lua installation for the build/SDK tests. Use the public
# vendored sources, without downloading a package or building a Lua CLI.
set(lua_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../3rd/lua/src")
file(GLOB lua_sources "${lua_dir}/*.c")
list(REMOVE_ITEM lua_sources "${lua_dir}/lua.c" "${lua_dir}/luac.c")
add_library(lua54 SHARED ${lua_sources})
target_include_directories(lua54 PRIVATE "${lua_dir}")
if(WIN32)
  target_compile_definitions(lua54 PRIVATE LUA_BUILD_AS_DLL)
else()
  target_link_libraries(lua54 PRIVATE m)
  set_target_properties(lua54 PROPERTIES OUTPUT_NAME lua5.4)
endif()
set_target_properties(lua54 PROPERTIES SOVERSION 5.4)

install(TARGETS lua54 RUNTIME DESTINATION bin LIBRARY DESTINATION lib ARCHIVE DESTINATION lib)
install(FILES "${lua_dir}/lua.h" "${lua_dir}/luaconf.h"
  "${lua_dir}/lauxlib.h" "${lua_dir}/lualib.h" DESTINATION include/lua5.4)
