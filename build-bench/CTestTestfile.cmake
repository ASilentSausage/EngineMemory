# CMake generated Testfile for 
# Source directory: D:/Workspace/EngineMemory-dev
# Build directory: D:/Workspace/EngineMemory-dev/build-bench
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
if(CTEST_CONFIGURATION_TYPE MATCHES "^([Dd][Ee][Bb][Uu][Gg])$")
  add_test("engine_memory_tests" "D:/Workspace/EngineMemory-dev/build-bench/Debug/engine_memory_tests.exe")
  set_tests_properties("engine_memory_tests" PROPERTIES  _BACKTRACE_TRIPLES "D:/Workspace/EngineMemory-dev/CMakeLists.txt;88;add_test;D:/Workspace/EngineMemory-dev/CMakeLists.txt;0;")
elseif(CTEST_CONFIGURATION_TYPE MATCHES "^([Rr][Ee][Ll][Ee][Aa][Ss][Ee])$")
  add_test("engine_memory_tests" "D:/Workspace/EngineMemory-dev/build-bench/Release/engine_memory_tests.exe")
  set_tests_properties("engine_memory_tests" PROPERTIES  _BACKTRACE_TRIPLES "D:/Workspace/EngineMemory-dev/CMakeLists.txt;88;add_test;D:/Workspace/EngineMemory-dev/CMakeLists.txt;0;")
elseif(CTEST_CONFIGURATION_TYPE MATCHES "^([Mm][Ii][Nn][Ss][Ii][Zz][Ee][Rr][Ee][Ll])$")
  add_test("engine_memory_tests" "D:/Workspace/EngineMemory-dev/build-bench/MinSizeRel/engine_memory_tests.exe")
  set_tests_properties("engine_memory_tests" PROPERTIES  _BACKTRACE_TRIPLES "D:/Workspace/EngineMemory-dev/CMakeLists.txt;88;add_test;D:/Workspace/EngineMemory-dev/CMakeLists.txt;0;")
elseif(CTEST_CONFIGURATION_TYPE MATCHES "^([Rr][Ee][Ll][Ww][Ii][Tt][Hh][Dd][Ee][Bb][Ii][Nn][Ff][Oo])$")
  add_test("engine_memory_tests" "D:/Workspace/EngineMemory-dev/build-bench/RelWithDebInfo/engine_memory_tests.exe")
  set_tests_properties("engine_memory_tests" PROPERTIES  _BACKTRACE_TRIPLES "D:/Workspace/EngineMemory-dev/CMakeLists.txt;88;add_test;D:/Workspace/EngineMemory-dev/CMakeLists.txt;0;")
else()
  add_test("engine_memory_tests" NOT_AVAILABLE)
endif()
