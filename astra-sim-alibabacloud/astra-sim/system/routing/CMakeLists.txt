# Routing Framework CMakeLists.txt

# Set minimum CMake version
cmake_minimum_required(VERSION 3.10)

# Set project name
project(RoutingFramework)

# Set C++ standard
set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Include directories
include_directories(include)

# Source files
set(ROUTING_SOURCES
    src/TopologyParser.cc
    src/RoutingFramework.cc
)

# Create routing library
add_library(routing STATIC ${ROUTING_SOURCES})

# Set library properties
set_target_properties(routing PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

# Topology routing test executable
add_executable(test_topology_routing test/test_spectrum_x.cpp)
target_link_libraries(test_topology_routing routing)

add_executable(test_flowsim_routing test/test_flowsim_routing.cpp)
target_link_libraries(test_flowsim_routing routing)

# Enable testing
enable_testing()
add_test(
    NAME TopologyRoutingTest
    COMMAND test_topology_routing
            ${CMAKE_CURRENT_SOURCE_DIR}/Spectrum-X_128g_8gps_100Gbps_A100)
add_test(
    NAME FlowSimResilientEcmpTest
    COMMAND ${CMAKE_COMMAND} -E env
            FLOWSIM_ROUTING_POLICY=ecmp
            $<TARGET_FILE:test_flowsim_routing>
            ecmp
            ${CMAKE_CURRENT_SOURCE_DIR}/test/flowsim_ecmp.topo
            ${CMAKE_CURRENT_SOURCE_DIR}/test/flowsim_ecmp_failed.topo)
add_test(
    NAME FlowSimSprayPathTest
    COMMAND ${CMAKE_COMMAND} -E env
            FLOWSIM_ROUTING_POLICY=spray
            FLOWSIM_SPRAY_WIDTH=4
            FLOWSIM_ECMP_PATH_COUNT=8
            $<TARGET_FILE:test_flowsim_routing>
            spray
            ${CMAKE_CURRENT_SOURCE_DIR}/test/flowsim_ecmp.topo
            ${CMAKE_CURRENT_SOURCE_DIR}/test/flowsim_ecmp_failed.topo)

# Installation (optional)
install(TARGETS routing
    LIBRARY DESTINATION lib
    ARCHIVE DESTINATION lib
)

install(DIRECTORY include/
    DESTINATION include/routing
    FILES_MATCHING PATTERN "*.h"
)
