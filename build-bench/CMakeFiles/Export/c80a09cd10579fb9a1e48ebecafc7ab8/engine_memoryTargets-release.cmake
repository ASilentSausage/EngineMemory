#----------------------------------------------------------------
# Generated CMake target import file for configuration "Release".
#----------------------------------------------------------------

# Commands may need to know the format version.
set(CMAKE_IMPORT_FILE_VERSION 1)

# Import target "engine_memory::engine_memory" for configuration "Release"
set_property(TARGET engine_memory::engine_memory APPEND PROPERTY IMPORTED_CONFIGURATIONS RELEASE)
set_target_properties(engine_memory::engine_memory PROPERTIES
  IMPORTED_LINK_INTERFACE_LANGUAGES_RELEASE "CXX"
  IMPORTED_LOCATION_RELEASE "${_IMPORT_PREFIX}/lib/engine_memory.lib"
  )

list(APPEND _cmake_import_check_targets engine_memory::engine_memory )
list(APPEND _cmake_import_check_files_for_engine_memory::engine_memory "${_IMPORT_PREFIX}/lib/engine_memory.lib" )

# Commands beyond this point should not need to know the version.
set(CMAKE_IMPORT_FILE_VERSION)
