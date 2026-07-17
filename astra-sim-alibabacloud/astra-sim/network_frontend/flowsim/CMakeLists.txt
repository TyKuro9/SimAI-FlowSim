# CMake requirement
cmake_minimum_required(VERSION 3.15)

# Project name and settings
project(SimAI_flowsim)

# Find source files
file(GLOB SOURCES "*.cc")
file(GLOB HEADERS "*.h")

# Include directories
include_directories("${PROJECT_SOURCE_DIR}/../../../")
include_directories("${PROJECT_SOURCE_DIR}/../../system/")
include_directories("${PROJECT_SOURCE_DIR}/../../")

# Create executable
add_executable(SimAI_flowsim ${SOURCES} ${HEADERS})

# Link libraries
target_link_libraries(SimAI_flowsim AstraSim)

# Set C++ standard
set_property(TARGET SimAI_flowsim PROPERTY CXX_STANDARD 17)

if(BUILD_TESTING)
    add_executable(
        test_flowsim_spray_fairness
        test/test_spray_fairness.cpp
        Chunk.cc
        Device.cc
        Event.cc
        EventList.cc
        EventQueue.cc
        FlowSim.cc
        FlowSimProfiler.cc
        Topology.cc
        TopologyBuilder.cc)
    target_link_libraries(test_flowsim_spray_fairness AstraSim)
    set_property(TARGET test_flowsim_spray_fairness PROPERTY CXX_STANDARD 17)

    add_test(
        NAME FlowSimSprayFairnessTest
        COMMAND ${CMAKE_COMMAND} -E env
                FLOWSIM_ROUTING_POLICY=spray
                FLOWSIM_SPRAY_WIDTH=2
                FLOWSIM_ECMP_PATH_COUNT=4
                $<TARGET_FILE:test_flowsim_spray_fairness>
                ${CMAKE_CURRENT_SOURCE_DIR}/test/spray_fairness.topo)
endif()
