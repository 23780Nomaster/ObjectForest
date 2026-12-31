cmake_minimum_required(VERSION 3.22.1)
project(objectforest_jni C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

# frontend/android/app/src/main/cpp -> repo root (../../../../..)
set(OF_ANDROID_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../..")
get_filename_component(OF_ROOT "${OF_ANDROID_DIR}/../.." ABSOLUTE)
set(OF_ENGINE_SRC "${OF_ROOT}/engine/src")
set(OF_LLAMA_DIR "${OF_ROOT}/third_party/llama.cpp")

if(NOT EXISTS "${OF_LLAMA_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "llama.cpp not found at ${OF_LLAMA_DIR}")
endif()
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/sqlite3/sqlite3.c")
  message(FATAL_ERROR "SQLite amalgamation missing: run frontend/android/prepare_assets.sh")
endif()
if(NOT EXISTS "${OF_ENGINE_SRC}/lexicon.cpp" OR NOT EXISTS "${OF_ENGINE_SRC}/inference.cpp")
  message(FATAL_ERROR "engine sources not found at ${OF_ENGINE_SRC}")
endif()

# --- llama.cpp: CPU-only, static, no examples/tools/server/common/network ---
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_COMMON OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_SERVER OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_APP OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_UI OFF CACHE BOOL "" FORCE)
set(LLAMA_USE_PREBUILT_UI OFF CACHE BOOL "" FORCE)
set(LLAMA_CONNECT OFF CACHE BOOL "" FORCE)
set(LLAMA_CURL OFF CACHE BOOL "" FORCE)
set(LLAMA_OPENSSL OFF CACHE BOOL "" FORCE)
set(LLAMA_SUBPROCESS OFF CACHE BOOL "" FORCE)
set(LLAMA_LLGUIDANCE OFF CACHE BOOL "" FORCE)
set(GGML_OPENMP OFF CACHE BOOL "" FORCE)
set(GGML_NATIVE OFF CACHE BOOL "" FORCE)
set(GGML_CCACHE OFF CACHE BOOL "" FORCE)
set(GGML_LLAMAFILE OFF CACHE BOOL "" FORCE)
set(GGML_CPU_KLEIDIAI OFF CACHE BOOL "" FORCE)
set(GGML_BACKEND_DL OFF CACHE BOOL "" FORCE)
set(GGML_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GGML_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)

add_subdirectory("${OF_LLAMA_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/llama.cpp" EXCLUDE_FROM_ALL)

# --- SQLite amalgamation (Android NDK does not ship libsqlite3) ------------
add_library(of_sqlite STATIC "${CMAKE_CURRENT_SOURCE_DIR}/sqlite3/sqlite3.c")
target_include_directories(of_sqlite PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/sqlite3")
target_compile_definitions(of_sqlite PRIVATE
  SQLITE_THREADSAFE=1
  SQLITE_OMIT_LOAD_EXTENSION=1
  SQLITE_DQS=0
  SQLITE_DEFAULT_MEMSTATUS=0
)
target_compile_options(of_sqlite PRIVATE -w)

# --- JNI bridge + shared ObjectForest engine sources ------------------------
add_library(objectforest_jni SHARED
  jni_bridge.cpp
  "${OF_ENGINE_SRC}/lexicon.cpp"
  "${OF_ENGINE_SRC}/inference.cpp"
  "${OF_ENGINE_SRC}/followers.cpp"
  "${OF_ENGINE_SRC}/punc_habit.cpp"
)
target_include_directories(objectforest_jni PRIVATE
  "${OF_ENGINE_SRC}"
  "${CMAKE_CURRENT_SOURCE_DIR}/sqlite3"
  "${OF_LLAMA_DIR}/include"
  "${OF_LLAMA_DIR}/ggml/include"
)
target_compile_features(objectforest_jni PRIVATE cxx_std_17)
target_compile_options(objectforest_jni PRIVATE -fexceptions -frtti)
target_link_libraries(objectforest_jni PRIVATE llama of_sqlite log)
target_link_options(objectforest_jni PRIVATE
  "-Wl,--exclude-libs,ALL"
  "-Wl,-z,max-page-size=16384"
  "-Wl,-z,common-page-size=16384"
)
