/******************************************************************************
This source code is licensed under the MIT license found in the
LICENSE file in the root directory of this source tree.
*******************************************************************************/

#include <unistd.h>
#include "FlowSim.h"
#include <cstdlib>
#include <functional>
#include <iostream>
#include "FlowSimProfiler.h"

using namespace std;

// Static members
std::shared_ptr<EventQueue> FlowSim::event_queue = nullptr;
std::shared_ptr<Topology> FlowSim::topology = nullptr;
std::unique_ptr<AstraSim::RoutingFramework> FlowSim::routing_framework_ = nullptr;

void FlowSim::Init(std::shared_ptr<EventQueue> event_queue, std::shared_ptr<Topology> topo) {
    FlowSim::event_queue = event_queue;
    FlowSim::topology = topo;
    FlowSim::topology->set_event_queue(event_queue);
}

void FlowSim::SetRoutingFramework(std::unique_ptr<AstraSim::RoutingFramework> routing_framework) {
    routing_framework_ = std::move(routing_framework);
}

void FlowSim::Run() {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::Run);
    int iteration = 0;
    
    while (true) {
        // Process FlowSim events if available
        if (!event_queue->finished()) {
            event_queue->proceed();
            iteration++;
        } else {
            // Queue is empty - simulation is complete
            break;
        }
        
        // Safety limit
        if (iteration > 100000000) {
            std::cout << "[FLOWSIM] Reached maximum iterations - stopping" << std::endl;
            break;
        }
    }
}

void FlowSim::Schedule(
    uint64_t delay,
    void (*fun_ptr)(void* fun_arg),
    void* fun_arg) {
    // Use FlowSim's event queue
    uint64_t time = event_queue->get_current_time() + delay;
    event_queue->schedule_event(time, fun_ptr, fun_arg);
}

double FlowSim::Now(){
    // Use FlowSim's event queue time
    return event_queue->get_current_time();
}

void FlowSim::Send(
    int src,
    int dst,
    uint64_t size,
    int tag,
    Callback callback,
    CallbackArg callbackArg,
    bool pxn_generated,
    uint64_t flow_hash) {
    FlowSimProfiler::ScopedTimer send_timer(FlowSimProfileStage::SendTotal);
    // Send latency is now handled at FlowsimNetwork.cc level for consistency with NS3
    
    // Check AS_NVLS_ENABLE for hardware acceleration simulation
    bool nvls_enabled = false;
    const char* nvls_env = std::getenv("AS_NVLS_ENABLE");
    if (nvls_env && std::stoi(nvls_env) == 1) {
        nvls_enabled = true;
        // NVLS reduces effective chunk size for better pipelining
        if (size < 4096 && size > 0) {
            size = 4096; // Minimum chunk size with NVLS
        }
    }
    
    // Get pre-calculated path from routing framework
    std::vector<int> node_path;
    {
        FlowSimProfiler::ScopedTimer route_timer(FlowSimProfileStage::RouteLookup);
        node_path = routing_framework_->GetFlowSimPathByNodeIds(src, dst, flow_hash);
    }
    if (node_path.empty()) {
        std::cerr << "[FLOWSIM FATAL] Empty route"
                  << " send_src=" << src
                  << " send_dst=" << dst
                  << " size=" << size
                  << " tag=" << tag
                  << std::endl;
        std::abort();
    }
    for (size_t i = 1; i < node_path.size(); i++) {
        int hop_src = node_path[i - 1];
        int hop_dst = node_path[i];
        if (!topology->has_link(hop_src, hop_dst)) {
            std::cerr << "[FLOWSIM FATAL] Missing link in route"
                      << " send_src=" << src
                      << " send_dst=" << dst
                      << " missing=" << hop_src << "->" << hop_dst
                      << " path=";
            for (size_t j = 0; j < node_path.size(); j++) {
                if (j) std::cerr << "->";
                std::cerr << node_path[j];
            }
            std::cerr << std::endl;
            std::abort();
        }
    }
    
    // Convert to device route
    Route route;
    {
        FlowSimProfiler::ScopedTimer build_timer(FlowSimProfileStage::RouteBuild);
        for (int node_id : node_path) {
            if (node_id >= 0 && node_id < topology->get_devices_count()) {
                route.push_back(topology->get_device(node_id));
            }
        }
    }
    
    if (route.size() >= 2) {
        // Create chunk
        auto chunk = std::make_unique<Chunk>(size, route, callback, callbackArg);
        chunk->set_pxn_generated(pxn_generated);
        
        // Send immediately - latency handled at higher level
        topology->send_with_batching(std::move(chunk));
    }
}

bool FlowSim::IsRoutingFrameworkLoaded() {
    return routing_framework_ != nullptr;
}

const AstraSim::RoutingFramework* FlowSim::GetRoutingFramework() {
    return routing_framework_.get();
}

void FlowSim::Stop() {
    // Clear all remaining events without processing them to prevent callbacks during cleanup
    // Processing events during cleanup can cause infinite loops or segfaults
    if (event_queue) {
        event_queue->clear_all_events();
    }
}

void FlowSim::Destroy() {
    // Clear static resources in proper order
    routing_framework_.reset();
    topology.reset();
    event_queue.reset();
}
