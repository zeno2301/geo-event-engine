cmake_minimum_required(VERSION 3.16)
project(geo_event_engine CXX)

# The engine requires C++20 for std::jthread / std::stop_token.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(GEO_WERROR "Treat warnings as errors" OFF)
option(GEO_SANITIZE "Build with ASan+UBSan" OFF)
option(GEO_BUILD_AUTH_CORE "Also build the auth-core prototype" OFF)

add_library(geo_core
  src/geometry.cpp
  src/event.cpp
  src/spatial_index.cpp
  src/geo_engine.cpp
  src/http_server.cpp
  src/api.cpp
)
target_include_directories(geo_core PUBLIC include)
target_compile_options(geo_core PRIVATE -Wall -Wextra -Wpedantic)

find_package(Threads REQUIRED)
target_link_libraries(geo_core PUBLIC Threads::Threads)

if(GEO_WERROR)
  target_compile_options(geo_core PRIVATE -Werror)
endif()

if(GEO_SANITIZE)
  target_compile_options(geo_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(geo_core PUBLIC -fsanitize=address,undefined)
endif()

add_executable(geod src/main.cpp)
target_link_libraries(geod PRIVATE geo_core)
target_compile_options(geod PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_executable(geo_tests tests/test_geo.cpp)
target_link_libraries(geo_tests PRIVATE geo_core)
target_compile_options(geo_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME geo_tests COMMAND geo_tests)
set_tests_properties(geo_tests PROPERTIES TIMEOUT 120)

# The auth core prototype is a separate, self-contained mini-project.
# It is off by default: it shares the `auth` namespace and has its own
# CMakeLists, so it is added only when explicitly requested.
if(GEO_BUILD_AUTH_CORE)
  add_subdirectory(prototypes/auth-core)
endif()
