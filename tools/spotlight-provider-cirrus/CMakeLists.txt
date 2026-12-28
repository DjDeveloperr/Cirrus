cmake_minimum_required(VERSION 3.16)
project(spotlight-provider-cirrus LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(SQLite3 REQUIRED)

add_executable(spotlight-provider-cirrus main.cpp)
if(TARGET SQLite3::SQLite3)
    target_link_libraries(spotlight-provider-cirrus PRIVATE SQLite3::SQLite3)
else()
    target_link_libraries(spotlight-provider-cirrus PRIVATE SQLite::SQLite3)
endif()
target_compile_options(spotlight-provider-cirrus PRIVATE
    -Wall -Wextra -Wpedantic
    $<$<CONFIG:Release>:-O2>
)

include(GNUInstallDirs)
install(TARGETS spotlight-provider-cirrus
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
