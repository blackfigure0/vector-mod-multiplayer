cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(VectorSimulation LANGUAGES CXX)
    include(CTest)
    set(CMAKE_CXX_EXTENSIONS OFF)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_library(vector-simulation STATIC
    animation/animation_clip.cpp
    animation/animation_player.cpp
    animation/presentation_rig.cpp
    animation/skeleton.cpp
    assets/assets.cpp
    assets/level_data.cpp
    assets/rules_loader.cpp
    assets/script_value.cpp
    authority/authority.cpp
    authority/authority_wire.cpp
    authority/checkpoint.cpp
    movement/actor_movement.cpp
    movement/movement_rules.cpp
    world/geometry.cpp
    world/world.cpp
    world/world_actions.cpp
    world/world_checkpoint.cpp
    world/world_control.cpp
    world/world_primitives.cpp
    world/world_transformations.cpp
    world/world_triggers.cpp
    world/world_validation.cpp)
target_include_directories(vector-simulation PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(vector-simulation SYSTEM PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/json")
target_compile_features(vector-simulation PUBLIC cxx_std_20)
if(MSVC)
    target_compile_options(vector-simulation PRIVATE /W4 /permissive- /utf-8 /fp:strict)
else()
    target_compile_options(vector-simulation PRIVATE -Wall -Wextra -Wpedantic -ffp-contract=off -fno-fast-math)
endif()

add_executable(vector-simulation-lab labs/lab.cpp)
target_include_directories(vector-simulation-lab SYSTEM PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/json")
target_link_libraries(vector-simulation-lab PRIVATE vector-simulation)

add_executable(vector-movement-lab labs/movement_lab.cpp)
target_include_directories(vector-movement-lab SYSTEM PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/json")
target_link_libraries(vector-movement-lab PRIVATE vector-simulation)

add_executable(vector-world-lab labs/world_lab.cpp)
target_include_directories(vector-world-lab SYSTEM PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/json")
target_link_libraries(vector-world-lab PRIVATE vector-simulation)

add_executable(vector-prediction-lab labs/prediction_lab.cpp)
target_include_directories(vector-prediction-lab SYSTEM PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/json")
target_link_libraries(vector-prediction-lab PRIVATE vector-simulation)

if(BUILD_TESTING)
    add_executable(vector-simulation-tests ../tests/simulation/world_tests.cpp)
    target_link_libraries(vector-simulation-tests PRIVATE vector-simulation)
    add_test(NAME multiplayer.simulation COMMAND vector-simulation-tests)
endif()