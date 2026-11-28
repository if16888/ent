# Lua 5.4 headers and the matching shared link library, used by both the
# build tree and the installed package.
find_path(EntLua_INCLUDE_DIR lua.h PATH_SUFFIXES lua5.4 lua54 lua)

function(_ent_lua_find_library)
  if(UNIX)
    set(CMAKE_FIND_LIBRARY_SUFFIXES "${CMAKE_SHARED_LIBRARY_SUFFIX}")
  endif()
  find_library(EntLua_LIBRARY NAMES lua5.4 lua54 lua NAMES_PER_DIR)
endfunction()
_ent_lua_find_library()

function(_ent_lua_check)
  set(EntLua_COMPATIBLE FALSE PARENT_SCOPE)
  if(NOT EXISTS "${EntLua_INCLUDE_DIR}/lua.h" OR
     NOT EXISTS "${EntLua_LIBRARY}" OR
     (UNIX AND EntLua_LIBRARY MATCHES "\\.a$"))
    return()
  endif()

  set(CMAKE_REQUIRED_INCLUDES "${EntLua_INCLUDE_DIR}")
  set(CMAKE_REQUIRED_LIBRARIES "${EntLua_LIBRARY}")
  if(WIN32)
    set(CMAKE_REQUIRED_DEFINITIONS -DLUA_BUILD_AS_DLL)
  endif()
  # Require a real link, including for toolchains that default to a static
  # try-compile. A header version check alone cannot identify the library ABI.
  set(CMAKE_TRY_COMPILE_TARGET_TYPE EXECUTABLE)
  unset(EntLua_LINKS_54 CACHE)
  set(probe "
    #ifdef __cplusplus
    extern \"C\" {
    #endif
    #include <lua.h>
    #include <lauxlib.h>
    #ifdef __cplusplus
    }
    #endif
    #if LUA_VERSION_NUM != 504
    #error Lua 5.4 is required
    #endif
    int main(void) {
      lua_State *state = luaL_newstate();
      if (state) {
        lua_newuserdatauv(state, 1, 0);
        lua_close(state);
      }
      return 0;
    }")
  if(CMAKE_C_COMPILER_LOADED)
    include(CheckCSourceCompiles)
    check_c_source_compiles("${probe}" EntLua_LINKS_54)
  elseif(CMAKE_CXX_COMPILER_LOADED)
    include(CheckCXXSourceCompiles)
    check_cxx_source_compiles("${probe}" EntLua_LINKS_54)
  else()
    # A metadata-only project cannot link a probe. Still check the API version.
    file(STRINGS "${EntLua_INCLUDE_DIR}/lua.h" version
      REGEX "^#[ 	]*define[ 	]+LUA_VERSION_NUM[ 	]+504([ 	]|$)")
    if(version AND EXISTS "${EntLua_LIBRARY}")
      set(EntLua_LINKS_54 TRUE)
    endif()
  endif()
  set(EntLua_COMPATIBLE "${EntLua_LINKS_54}" PARENT_SCOPE)
endfunction()
_ent_lua_check()

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(EntLua
  REQUIRED_VARS EntLua_LIBRARY EntLua_INCLUDE_DIR EntLua_COMPATIBLE)

if(EntLua_FOUND AND NOT TARGET EntLua::Lua)
  # comm and test are siblings; both must see the same provider target.
  add_library(EntLua::Lua UNKNOWN IMPORTED GLOBAL)
  set_target_properties(EntLua::Lua PROPERTIES
    IMPORTED_LOCATION "${EntLua_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${EntLua_INCLUDE_DIR}")
  if(WIN32)
    target_compile_definitions(EntLua::Lua INTERFACE LUA_BUILD_AS_DLL)
  endif()
endif()

mark_as_advanced(EntLua_INCLUDE_DIR EntLua_LIBRARY)
