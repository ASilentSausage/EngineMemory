#----------------------------------------------------------------
# Generated CMake target import file for configuration "RelWithDebInfo".
#----------------------------------------------------------------

# Commands may need to know the format version.
set(CMAKE_IMPORT_FILE_VERSION 1)

# Import target "engine_memory::engine_memory" for configuration "RelWithDebInfo"
set_property(TARGET engine_memory::engine_memory APPEND PROPERTY IMPORTED_CONFIGURATIONS RELWITHDEBINFO)
set_target_properties(engine_memory::engine_memory PROPERTIES
  IMPORTED_LINK_INTERFACE_LANGUAGES_RELWITHDEBINFO "CXX"
  IMPORTED_LOCATION_RELWITHDEBINFO "${_IMPORT_PREFIX}/lib/engine_memory.lib"
  )

list(APPEND _cmake_import_check_targets engine_memory::engine_memory )
list(APPEND _cmake_import_check_files_for_engine_memory::engine_memory "${_IMPORT_PREFIX}/lib/engine_memory.lib" )

# Commands beyond this point should not need to know the version.
set(CMAKE_IMPORT_FILE_VERSION)
