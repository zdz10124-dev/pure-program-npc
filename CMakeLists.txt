cmake_minimum_required(VERSION 3.20)
project(pure_npc LANGUAGES CXX)

add_library(npc_core
    src/engine.cpp
    src/json.cpp
)
target_include_directories(npc_core PUBLIC include)
target_compile_features(npc_core PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(npc_core PRIVATE /W4 /permissive- /utf-8 /EHsc)
else()
    target_compile_options(npc_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(npc_cli src/main.cpp)
target_link_libraries(npc_cli PRIVATE npc_core)
target_compile_features(npc_cli PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(npc_cli PRIVATE /W4 /permissive- /utf-8 /EHsc)
else()
    target_compile_options(npc_cli PRIVATE -Wall -Wextra -Wpedantic)
endif()
