cmake_minimum_required(VERSION 3.16)
project(geo-event-engine CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_library(auth_core
  src/session_cache.cpp
  src/permission_engine.cpp
  src/auth_gateway.cpp
  src/sync_client.cpp
)
target_include_directories(auth_core PUBLIC include)
target_compile_options(auth_core PRIVATE -Wall -Wextra -Wpedantic)

find_package(Threads REQUIRED)
target_link_libraries(auth_core PUBLIC Threads::Threads)

# Optional integrations: -DWITH_INTEGRATIONS=ON
#   PostgreSQL (libpq), libcurl (REST transport), protobuf/gRPC (sync.proto)
option(WITH_INTEGRATIONS "Enable PostgreSQL / curl / gRPC integrations" OFF)
if(WITH_INTEGRATIONS)
  find_package(PostgreSQL REQUIRED)
  find_package(CURL REQUIRED)
  find_package(Protobuf REQUIRED)
  find_package(gRPC REQUIRED)
  protobuf_generate_cpp(PROTO_SRCS PROTO_HDRS proto/sync.proto)
  target_sources(auth_core PRIVATE
    src/postgres_repository.cpp src/curl_transport.cpp ${PROTO_SRCS})
  target_link_libraries(auth_core PRIVATE
    PostgreSQL::PostgreSQL CURL::libcurl gRPC::grpc++)
endif()

add_executable(authd src/main.cpp)
target_link_libraries(authd PRIVATE auth_core)

enable_testing()
add_executable(auth_core_tests tests/test_core.cpp)
target_link_libraries(auth_core_tests PRIVATE auth_core)
add_test(NAME auth_core_tests COMMAND auth_core_tests)
