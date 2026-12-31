cmake_minimum_required(VERSION 3.16)
project(objectforest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_compile_options(-Wall -Wextra)

find_package(SQLite3 REQUIRED)
find_package(Threads REQUIRED)

# Core library (Task 3a): lexicon index + user dictionary + JSON protocol.
# jni_bridge.cpp is empty on desktop (guarded by __ANDROID__).
add_library(objectforest_core STATIC
  src/lexicon.cpp
  src/followers.cpp
  src/punc_habit.cpp
  src/jni_bridge.cpp
)
target_include_directories(objectforest_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(objectforest_core PUBLIC SQLite::SQLite3 Threads::Threads)

# Task 3b: objectforest-daemon serves the SPEC.md section 6 line-delimited JSON
# protocol on a unix socket. It links objectforest_core plus the pre-built
# llama.cpp shared libs; BUILD_RPATH makes engine/build/objectforest-daemon run
# directly without LD_LIBRARY_PATH.
find_library(LLAMA_LIBRARY NAMES llama
  PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/llama.cpp/build/bin NO_DEFAULT_PATH REQUIRED)
find_library(GGML_LIBRARY NAMES ggml
  PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/llama.cpp/build/bin NO_DEFAULT_PATH REQUIRED)

add_executable(objectforest-daemon src/main.cpp src/inference.cpp)
target_include_directories(objectforest-daemon SYSTEM PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/llama.cpp/include
  ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/llama.cpp/ggml/include)
target_link_libraries(objectforest-daemon PRIVATE
  objectforest_core ${LLAMA_LIBRARY} ${GGML_LIBRARY})
set_target_properties(objectforest-daemon PROPERTIES
  BUILD_RPATH "$ORIGIN/../../third_party/llama.cpp/build/bin")

enable_testing()
add_executable(test_lexicon tests/test_lexicon.cpp)
target_link_libraries(test_lexicon PRIVATE objectforest_core)
add_test(NAME test_lexicon COMMAND test_lexicon)
