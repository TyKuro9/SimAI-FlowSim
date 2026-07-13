/* 
*Copyright (c) 2024, Alibaba Group;
*Licensed under the Apache License, Version 2.0 (the "License");
*you may not use this file except in compliance with the License.
*You may obtain a copy of the License at

*   http://www.apache.org/licenses/LICENSE-2.0

*Unless required by applicable law or agreed to in writing, software
*distributed under the License is distributed on an "AS IS" BASIS,
*WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
*See the License for the specific language governing permissions and
*limitations under the License.
*/

#include"FlowsimNetwork.h"
#include"FlowSim.h"
#include"FlowSimProfiler.h"
#include"astra-sim/system/SendPacketEventHandlerData.hh"
#include"astra-sim/system/RecvPacketEventHadndlerData.hh"
#include"astra-sim/system/MockNcclLog.h"
#include"astra-sim/system/SharedBusStat.hh"
#include <iomanip>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// Global variable definitions needed for receiver-side event handling (like NS3)
std::map<std::pair<std::pair<int, int>,int>, AstraSim::ncclFlowTag> receiver_pending_queue;
// NS3-style receiver bookkeeping keyed by (tag_id, (src,dst))
std::map<std::pair<int, std::pair<int, int>>, struct task1> expeRecvHash;
std::map<std::pair<int, std::pair<int, int>>, int> recvHash;
std::map<std::pair<int, int>, int64_t> nodeHash;
// NS3-style sender bookkeeping keyed by (tag_id, (src,dst))
std::map<std::pair<int, std::pair<int, int>>, struct task1> sentHash;
// Track flow start times with a unique identity per flow instance to avoid collisions across batches
// key: (tag_id, current_flow_id, src, dst)
static std::map<std::tuple<int,int,int,int>, uint64_t> flow_start_times;

// NS3-style dependency counters keyed by (current_flow_id, (src,dst))
std::map<std::pair<int,std::pair<int,int>>,int> waiting_to_sent_callback;  
std::map<std::pair<int,std::pair<int,int>>,int> waiting_to_notify_receiver;
// Minimal logging for debugging (controlled by FS_TRACE_DEPS)
static bool fs_trace_deps = [](){
    const char* v = std::getenv("FS_TRACE_DEPS");
    return v && std::strcmp(v, "0") != 0;
}();

static bool fs_verbose = [](){
    const char* v = std::getenv("FLOWSIM_VERBOSE");
    if (!v) {
        v = std::getenv("FS_VERBOSE");
    }
    return v && std::strcmp(v, "0") != 0;
}();

static bool fs_write_fct = [](){
    const char* v = std::getenv("FLOWSIM_WRITE_FCT");
    return !(v && std::strcmp(v, "0") == 0);
}();

// FCT summary counter
static uint64_t g_fct_lines_written = 0;
// File handle for FlowSim FCT output (created on first write)
static FILE* fct_output_file = nullptr;

// NS3-style: no batch-level gating, individual flow handlers trigger workload continuation


extern int local_rank;
extern uint32_t gpus_per_server;

// FlowSim callback data structure 
struct FlowSimCallbackData {
    FlowSimNetWork* network;
    int src;
    int dst; 
    uint64_t count;
    AstraSim::ncclFlowTag flowTag;
    uint64_t actual_completion_time;
    FlowSimCallbackData* receiver_data = nullptr; // For chaining receiver callback
    uint64_t start_time = 0;
    void (*msg_handler)(void* fun_arg) = nullptr;
    void* fun_arg = nullptr;
};

struct FlowSimPxnChainData {
    FlowSimCallbackData* original_data;
    std::vector<std::pair<int, int>> legs;
    size_t next_leg;
};

struct FlowSimPxnOverlapData {
    FlowSimCallbackData* original_data;
    size_t remaining_legs;
};

struct FlowSimPxnPipelineData {
    FlowSimCallbackData* original_data;
    std::vector<std::pair<int, int>> legs;
    size_t next_leg;
    size_t remaining_legs;
};

struct FlowSimPxnPlan {
    bool use_pxn = false;
    std::vector<std::pair<int, int>> legs;
};

enum class FlowSimPxnPolicy {
    Off,
    Force,
    Fallback,
    Aggregate,
};

enum class FlowSimPxnTiming {
    Serial,
    Overlap,
    LocalPipeline,
};

static uint64_t g_pxn_split_count = 0;
static uint64_t g_pxn_direct_cross_rail_count = 0;

static uint64_t flowsim_route_hash(const AstraSim::ncclFlowTag& flow_tag) {
    // Keep all fields that distinguish concurrent NCCL flows in the route
    // identity. The hash is stable for the lifetime of one flow, so packets
    // from that flow do not reorder across ECMP paths.
    uint64_t value = static_cast<uint32_t>(flow_tag.current_flow_id);
    value = (value << 32) ^ static_cast<uint32_t>(flow_tag.child_flow_id);
    value ^= static_cast<uint64_t>(static_cast<uint32_t>(flow_tag.channel_id))
             * 0x9e3779b97f4a7c15ULL;
    value ^= static_cast<uint64_t>(static_cast<uint32_t>(flow_tag.tag_id))
             * 0x94d049bb133111ebULL;

    // splitmix64 finalizer: deterministic and inexpensive for the simulator.
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

// DEPENDENCY CHECKING WITH SAFETY CHECKS AND CORRUPTION DETECTION
bool is_sending_finished(int src, int dst, AstraSim::ncclFlowTag flowTag) {
    // NS3-style: counters keyed by current_flow_id
    int cur_id = flowTag.current_flow_id;
    auto key = std::make_pair(cur_id, std::make_pair(src, dst));
    
    auto it = waiting_to_sent_callback.find(key);
    if (it != waiting_to_sent_callback.end()) {
        // SAFETY CHECK: Prevent underflow corruption
        if (it->second <= 0) {
            std::cerr << "[DEPENDENCY ERROR] Sender counter already at " << it->second 
                      << " for cur_id=" << cur_id << " src=" << src << " dst=" << dst 
                      << " at time=" << FlowSim::Now() << "ns" << std::endl;
            waiting_to_sent_callback.erase(it);
            return true; // Force completion to avoid deadlock
        }
        
        // Decrement counter
        it->second--;
        if (it->second == 0) {
            if (fs_trace_deps) {
                std::cout << "[DEP SEND-ZERO] cur_id=" << cur_id << " src=" << src << " dst=" << dst << std::endl;
            }
            waiting_to_sent_callback.erase(it);
            return true;
        }
    }
    return false;
}

bool is_receive_finished(int src, int dst, AstraSim::ncclFlowTag flowTag) {
    // NS3-style: counters keyed by current_flow_id
    int cur_id = flowTag.current_flow_id;
    auto key = std::make_pair(cur_id, std::make_pair(src, dst));
    
    auto it = waiting_to_notify_receiver.find(key);
    if (it != waiting_to_notify_receiver.end()) {
        // Prevent underflow corruption  
        if (it->second <= 0) {
            waiting_to_notify_receiver.erase(it);
            return true; // Force completion
        }
        
        // Decrement counter
        it->second--;
        if (it->second == 0) {
            if (fs_trace_deps) {
                std::cout << "[DEP RECV-ZERO] cur_id=" << cur_id << " src=" << src << " dst=" << dst << std::endl;
            }
            waiting_to_notify_receiver.erase(it);
            return true;
        }
    }
    return false;
}

// Global instance for callback access (simplified for single-node simulation)
static FlowSimNetWork* global_flowsim_network = nullptr;

static void write_fct_line(
    const std::string& result_dir,
    int sender_node,
    int receiver_node,
    uint64_t message_size,
    AstraSim::ncclFlowTag flowTag) {
    if (!fs_write_fct) {
        return;
    }
    if (fct_output_file == nullptr) {
        std::string fct_path = result_dir + "fct.txt";
        fct_output_file = std::fopen(fct_path.c_str(), "w");
        if (fct_output_file == nullptr) {
            std::perror(("[FLOWSIM] Unable to open FCT output: " + fct_path).c_str());
            return;
        }
    }

    uint64_t now = static_cast<uint64_t>(FlowSim::Now());
    uint64_t start_time = now;
    auto flow_key = std::make_tuple(
        flowTag.tag_id, flowTag.current_flow_id, sender_node, receiver_node);
    auto start_it = flow_start_times.find(flow_key);
    if (start_it != flow_start_times.end()) {
        start_time = start_it->second;
        flow_start_times.erase(start_it);
    }
    uint64_t fct = now >= start_time ? now - start_time : 0;
    uint64_t standalone_fct = std::max<uint64_t>(1, fct);

    std::fprintf(
        fct_output_file,
        "0b%04x01 0b%04x01 10000 100 %lu %lu %lu %lu\n",
        sender_node,
        receiver_node,
        message_size,
        start_time,
        fct,
        standalone_fct);
    g_fct_lines_written++;
}

// (FlowSimCallbackData struct already defined above with receiver_data field)

// Forward declarations of static callbacks
static void flowsim_completion_callback(void* arg);
static void flowsim_receiver_callback(void* arg);
static void flowsim_pxn_overlap_leg_completion_callback(void* arg);
static void flowsim_pxn_send_overlap(
    FlowSimCallbackData* original,
    const std::vector<std::pair<int, int>>& legs);
static void flowsim_pxn_pipeline_leg_completion_callback(void* arg);
static void flowsim_pxn_pipeline_launch_next(void* arg);
static void flowsim_pxn_send_pipeline(
    FlowSimCallbackData* original,
    const std::vector<std::pair<int, int>>& legs);
static void flowsim_pxn_local_completion_callback(void* arg);
static void flowsim_pxn_send_next(void* arg);

static uint64_t flowsim_send_latency_ns() {
    int send_lat = 0;
    const char* send_lat_env = std::getenv("AS_SEND_LAT");
    if (send_lat_env) {
        try {
            send_lat = std::stoi(send_lat_env);
        } catch (const std::invalid_argument& e) {
            std::cerr << "[FLOWSIM] AS_SEND_LAT parse error" << std::endl;
        }
    }
    return static_cast<uint64_t>(send_lat) * 1000;
}

static uint64_t flowsim_pxn_pipeline_delay_ns() {
    const char* delay_env = std::getenv("FLOWSIM_PXN_LOCAL_PIPELINE_DELAY_NS");
    if (delay_env == nullptr || std::strlen(delay_env) == 0) {
        delay_env = std::getenv("AS_PXN_LOCAL_PIPELINE_DELAY_NS");
    }
    if (delay_env == nullptr || std::strlen(delay_env) == 0) {
        return flowsim_send_latency_ns();
    }

    try {
        return std::stoull(delay_env);
    } catch (const std::exception&) {
        std::cerr << "[FLOWSIM] FLOWSIM_PXN_LOCAL_PIPELINE_DELAY_NS parse error" << std::endl;
        std::abort();
    }
}

static std::string flowsim_normalize_env_value(const char* value) {
    std::string normalized = value ? value : "";
    std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return normalized;
}

static FlowSimPxnPolicy flowsim_pxn_policy() {
    static FlowSimPxnPolicy policy = []() {
        std::string policy_env = flowsim_normalize_env_value(std::getenv("AS_PXN_POLICY"));
        if (!policy_env.empty()) {
            if (policy_env == "off" || policy_env == "0" ||
                policy_env == "disable" || policy_env == "disabled" ||
                policy_env == "none") {
                return FlowSimPxnPolicy::Off;
            }
            if (policy_env == "force" || policy_env == "on" ||
                policy_env == "1" || policy_env == "enable" ||
                policy_env == "enabled") {
                return FlowSimPxnPolicy::Force;
            }
            if (policy_env == "fallback") {
                return FlowSimPxnPolicy::Fallback;
            }
            if (policy_env == "aggregate") {
                return FlowSimPxnPolicy::Aggregate;
            }
            std::cerr << "[FLOWSIM] Unknown AS_PXN_POLICY=" << policy_env
                      << ", expected off/force/fallback/aggregate" << std::endl;
            std::abort();
        }

        const char* enable_env = std::getenv("AS_PXN_ENABLE");
        if (enable_env && std::strcmp(enable_env, "1") == 0) {
            return FlowSimPxnPolicy::Force;
        }
        return FlowSimPxnPolicy::Off;
    }();
    return policy;
}

static FlowSimPxnTiming flowsim_pxn_timing() {
    static FlowSimPxnTiming timing = []() {
        const char* timing_env = std::getenv("FLOWSIM_PXN_TIMING");
        if (timing_env == nullptr || std::strlen(timing_env) == 0) {
            timing_env = std::getenv("AS_PXN_TIMING");
        }

        std::string timing_value = flowsim_normalize_env_value(timing_env);
        if (timing_value.empty() || timing_value == "serial" ||
            timing_value == "store_and_forward" ||
            timing_value == "store-forward") {
            return FlowSimPxnTiming::Serial;
        }
        if (timing_value == "overlap" || timing_value == "pipeline" ||
            timing_value == "pipelined" || timing_value == "parallel") {
            return FlowSimPxnTiming::Overlap;
        }
        if (timing_value == "local_pipeline" ||
            timing_value == "local-pipeline" ||
            timing_value == "localpipeline" ||
            timing_value == "staggered" ||
            timing_value == "staggered_pipeline" ||
            timing_value == "staggered-pipeline") {
            return FlowSimPxnTiming::LocalPipeline;
        }

        std::cerr << "[FLOWSIM] Unknown PXN timing=" << timing_value
                  << ", expected serial/overlap/local_pipeline" << std::endl;
        std::abort();
    }();
    return timing;
}

static bool flowsim_needs_pxn(int src, int dst) {
    return gpus_per_server > 0 &&
           src / static_cast<int>(gpus_per_server) != dst / static_cast<int>(gpus_per_server) &&
           src % static_cast<int>(gpus_per_server) != dst % static_cast<int>(gpus_per_server);
}

static bool flowsim_has_route(int src, int dst) {
    if (src == dst) {
        return true;
    }

    const AstraSim::RoutingFramework* routing = FlowSim::GetRoutingFramework();
    if (routing == nullptr) {
        return false;
    }

    try {
        return routing->GetPairBandwidth(src, dst) > 0;
    } catch (const std::exception&) {
        return false;
    }
}

static bool flowsim_has_direct_route(int src, int dst) {
    return flowsim_has_route(src, dst);
}

static bool flowsim_should_use_pxn(int src, int dst) {
    if (!flowsim_needs_pxn(src, dst)) {
        return false;
    }

    switch (flowsim_pxn_policy()) {
        case FlowSimPxnPolicy::Off:
            return false;
        case FlowSimPxnPolicy::Force:
        case FlowSimPxnPolicy::Aggregate:
            return true;
        case FlowSimPxnPolicy::Fallback:
            return !flowsim_has_direct_route(src, dst);
    }
    return false;
}

static const char* flowsim_pxn_policy_name(FlowSimPxnPolicy policy) {
    switch (policy) {
        case FlowSimPxnPolicy::Off:
            return "off";
        case FlowSimPxnPolicy::Force:
            return "force";
        case FlowSimPxnPolicy::Fallback:
            return "fallback";
        case FlowSimPxnPolicy::Aggregate:
            return "aggregate";
    }
    return "unknown";
}

static const char* flowsim_pxn_timing_name(FlowSimPxnTiming timing) {
    switch (timing) {
        case FlowSimPxnTiming::Serial:
            return "serial";
        case FlowSimPxnTiming::Overlap:
            return "overlap";
        case FlowSimPxnTiming::LocalPipeline:
            return "local_pipeline";
    }
    return "unknown";
}

static int flowsim_pxn_proxy(int src, int dst) {
    int gpus = static_cast<int>(gpus_per_server);
    return (src / gpus) * gpus + (dst % gpus);
}

static std::vector<int> flowsim_local_gpu_candidates(int gpu) {
    std::vector<int> candidates;
    int gpus = static_cast<int>(gpus_per_server);
    if (gpus <= 0) {
        candidates.push_back(gpu);
        return candidates;
    }

    int base = (gpu / gpus) * gpus;
    candidates.push_back(gpu);
    for (int offset = 0; offset < gpus; ++offset) {
        int candidate = base + offset;
        if (candidate != gpu) {
            candidates.push_back(candidate);
        }
    }
    return candidates;
}

static FlowSimPxnPlan flowsim_make_plan_from_proxies(
    int src,
    int dst,
    int src_proxy,
    int dst_proxy) {
    FlowSimPxnPlan plan;

    if (!flowsim_has_route(src, src_proxy) ||
        !flowsim_has_route(src_proxy, dst_proxy) ||
        !flowsim_has_route(dst_proxy, dst)) {
        return plan;
    }

    if (src != src_proxy) {
        plan.legs.emplace_back(src, src_proxy);
    }
    if (src_proxy != dst_proxy) {
        plan.legs.emplace_back(src_proxy, dst_proxy);
    }
    if (dst_proxy != dst) {
        plan.legs.emplace_back(dst_proxy, dst);
    }

    plan.use_pxn = !plan.legs.empty();
    return plan;
}

static FlowSimPxnPlan flowsim_find_generic_pxn_plan(int src, int dst) {
    FlowSimPxnPlan plan;
    std::vector<int> src_candidates = flowsim_local_gpu_candidates(src);
    std::vector<int> dst_candidates = flowsim_local_gpu_candidates(dst);

    for (int src_proxy : src_candidates) {
        for (int dst_proxy : dst_candidates) {
            if (src_proxy == src && dst_proxy == dst) {
                continue;
            }
            plan = flowsim_make_plan_from_proxies(src, dst, src_proxy, dst_proxy);
            if (plan.use_pxn) {
                return plan;
            }
        }
    }

    return plan;
}

static FlowSimPxnPlan flowsim_build_pxn_plan(int src, int dst) {
    FlowSimPxnPlan plan;
    bool direct_available = flowsim_has_direct_route(src, dst);
    bool cross_rail = flowsim_needs_pxn(src, dst);
    FlowSimPxnPolicy policy = flowsim_pxn_policy();

    if (policy == FlowSimPxnPolicy::Off) {
        return plan;
    }

    if (policy == FlowSimPxnPolicy::Fallback && direct_available) {
        return plan;
    }

    if ((policy == FlowSimPxnPolicy::Force ||
         policy == FlowSimPxnPolicy::Aggregate) &&
        cross_rail) {
        int src_proxy = flowsim_pxn_proxy(src, dst);
        plan = flowsim_make_plan_from_proxies(src, dst, src_proxy, dst);
        if (plan.use_pxn) {
            return plan;
        }
    }

    if (!direct_available) {
        return flowsim_find_generic_pxn_plan(src, dst);
    }

    return plan;
}

FlowSimNetWork::FlowSimNetWork(int _local_rank, const std::string& result_dir) : AstraNetworkAPI(_local_rank) {
    this->npu_offset = 0;
    this->result_dir = result_dir;
    
    // Set global instance for callback access
    global_flowsim_network = this;
}

FlowSimNetWork::~FlowSimNetWork() {
}

int FlowSimNetWork::sim_finish() {
    if (fs_verbose) {
        for (auto it = nodeHash.begin(); it != nodeHash.end(); it++) {
            std::pair<int, int> p = it->first;
            if (p.second == 0) {
                std::cout << "All data sent from node " << p.first << " is " << it->second << "\n";
            } else {
                std::cout << "All data received by node " << p.first << " is " << it->second << "\n";
            }
        }
    }
    std::cout << "[FCT SUMMARY] lines=" << g_fct_lines_written << std::endl;
    std::cout << "[PXN SUMMARY] policy=" << flowsim_pxn_policy_name(flowsim_pxn_policy())
              << " timing=" << flowsim_pxn_timing_name(flowsim_pxn_timing())
              << " split=" << g_pxn_split_count
              << " direct_cross_rail=" << g_pxn_direct_cross_rail_count
              << std::endl;
    if (fct_output_file != nullptr) {
        std::fflush(fct_output_file);
    }
    return 0;
}

AstraSim::timespec_t FlowSimNetWork::sim_get_time() {
  AstraSim::timespec_t timeSpec;
  timeSpec.time_val = FlowSim::Now();
  return timeSpec;
}

void FlowSimNetWork::sim_schedule(
    AstraSim::timespec_t delta,
    void (*fun_ptr)(void* fun_arg),
    void* fun_arg) {
    
    // Use FlowSim::Schedule (same logic as NS3 but with FlowSim backend)
    FlowSim::Schedule(delta.time_val, fun_ptr, fun_arg);
    return;
}

int FlowSimNetWork::sim_send(
    void* buffer, uint64_t count, int type, int dst, int tag,
    AstraSim::sim_request* request, void (*msg_handler)(void* fun_arg), void* fun_arg) {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::SimSend);
    
    static int send_count = 0;
    send_count++;
    if (fs_verbose && (send_count <= 5 || send_count % 10000 == 0)) {
        // CRITICAL FIX: Log at current time (before delay) to match NS3 exactly
        uint64_t current_time = FlowSim::Now();
        std::cout << "[FLOWSIM] SEND #" << send_count << " at time=" << current_time << "ns: "
                  << "src=" << rank << " (group=" << (rank / 16) << ") -> "
                  << "dst=" << dst << " (group=" << (dst / 16) << "), "
                  << "size=" << count << ", tag=" << request->flowTag.tag_id << std::endl;
    }
    // Store callback using NS3's pattern
    dst += npu_offset;
    task1 t;
    t.src = rank;
    t.dest = dst;
    t.count = count;
    t.type = 0;
    t.fun_arg = fun_arg;
    t.msg_handler = msg_handler;
    
    // Store using NS3 key (tag_id, (src,dst))
    auto sh_key = make_pair(request->flowTag.tag_id, make_pair(t.src, t.dest));
    sentHash[sh_key] = t;
    // Store for callback lookup (no logging needed)
    
    // Track initial request time (will be updated to actual start time after delay)
    uint64_t start = FlowSim::Now();
    
    // IMPLEMENT NS-3's EXACT DEPENDENCY LOGIC: Use completion counters and realistic transmission delays
    
    // Prepare callback data for sender completion  
    FlowSimCallbackData* completion_data = new FlowSimCallbackData{this, rank, dst, count, request->flowTag, 0};

    // Prepare callback data for receiver event
    FlowSimCallbackData* receiver_data = new FlowSimCallbackData{this, rank, dst, count, request->flowTag, 0};

    // NS3-STYLE GATING: dependency counters keyed by current_flow_id
    int dep_cur_id = request->flowTag.current_flow_id;
    auto dep_key = std::make_pair(dep_cur_id, std::make_pair(rank, dst));
    waiting_to_sent_callback[dep_key]++;
    waiting_to_notify_receiver[dep_key]++;

    // Apply send latency delay like NS3 does when AS_SEND_LAT is set.
    uint64_t send_lat = flowsim_send_latency_ns();

    // CRITICAL FIX: Match NS3's exact logging timing
    // NS3 logs SEND time BEFORE applying send_lat delay, then schedules the actual flow
    // Note: send_count is already declared at the top of this function
    
    // Schedule the send with delay, matching NS3's appCon.Start(Time(send_lat))
    completion_data->receiver_data = receiver_data; // receiver gated on completion
    completion_data->start_time = start + send_lat;  // Record actual start time after delay
    completion_data->msg_handler = msg_handler;
    completion_data->fun_arg = fun_arg;
    
    // Schedule FlowSim::Send with the same delay as NS3
    FlowSim::Schedule(send_lat, [](void* arg) {
        FlowSimCallbackData* data = static_cast<FlowSimCallbackData*>(arg);
        // Update flow start time to actual send time (after delay)
        uint64_t actual_start = FlowSim::Now();
        auto flow_key = std::make_tuple(data->flowTag.tag_id, data->flowTag.current_flow_id, data->src, data->dst);
        flow_start_times[flow_key] = actual_start;  // Update with actual start time
        
        bool cross_rail = flowsim_needs_pxn(data->src, data->dst);
        FlowSimPxnPlan pxn_plan = flowsim_build_pxn_plan(data->src, data->dst);
        bool use_pxn = pxn_plan.use_pxn;
        if (cross_rail) {
            if (use_pxn) {
                g_pxn_split_count++;
            } else {
                g_pxn_direct_cross_rail_count++;
            }
        }

        if (use_pxn) {
            switch (flowsim_pxn_timing()) {
                case FlowSimPxnTiming::Overlap:
                    flowsim_pxn_send_overlap(data, pxn_plan.legs);
                    break;
                case FlowSimPxnTiming::LocalPipeline:
                    flowsim_pxn_send_pipeline(data, pxn_plan.legs);
                    break;
                case FlowSimPxnTiming::Serial:
                    FlowSimPxnChainData* chain = new FlowSimPxnChainData{data, pxn_plan.legs, 0};
                    flowsim_pxn_send_next(chain);
                    break;
            }
        } else {
            FlowSim::Send(
                data->src,
                data->dst,
                data->count,
                data->flowTag.tag_id,
                flowsim_completion_callback,
                data,
                false,
                flowsim_route_hash(data->flowTag));
        }
    }, completion_data);
    
    return 0;
}



// Static callback function for FlowSim completion
static void flowsim_completion_callback(void* arg) {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::CompletionCallback);
    FlowSimCallbackData* data = static_cast<FlowSimCallbackData*>(arg);
    
    // Record the actual completion time when callback is triggered
    data->actual_completion_time = FlowSim::Now();
    
    // CRITICAL FIX: Handle both sender and receiver notifications in proper sequence
    // 1. Check if sending is finished and notify sender
    bool sender_done = is_sending_finished(data->src, data->dst, data->flowTag);
    if (sender_done) {
        // Write FCT and sender-side accounting, trigger workload continuation per flow (NS3-style)
        data->network->notify_sender_sending_finished(data->src, data->dst, data->count, data->flowTag);
    }
    
    // 2. Check if receiving is finished and notify receiver (triggers NCCL dependency chain)
    bool receiver_done = is_receive_finished(data->src, data->dst, data->flowTag);
    if (receiver_done) {
        // FCT logging removed
        data->network->notify_receiver_packet_arrived(data->src, data->dst, data->count, data->flowTag);
        if (data->receiver_data) {
            delete data->receiver_data;  // Clean up receiver data
        }
    }

    // 3. No NI-level batch queue: gating is solely via dependency counters (NS3-style)
    
    delete data;
}

static void flowsim_pxn_send_next(void* arg) {
    FlowSimPxnChainData* chain = static_cast<FlowSimPxnChainData*>(arg);
    FlowSimCallbackData* original = chain->original_data;
    if (chain->next_leg >= chain->legs.size()) {
        delete chain;
        flowsim_completion_callback(original);
        return;
    }

    std::pair<int, int> leg = chain->legs[chain->next_leg++];
    bool is_last_leg = chain->next_leg == chain->legs.size();

    FlowSim::Send(
        leg.first,
        leg.second,
        original->count,
        original->flowTag.tag_id,
        is_last_leg ? flowsim_completion_callback : flowsim_pxn_local_completion_callback,
        is_last_leg ? static_cast<void*>(original) : static_cast<void*>(chain),
        true,
        flowsim_route_hash(original->flowTag));

    if (is_last_leg) {
        delete chain;
    }
}

static void flowsim_pxn_local_completion_callback(void* arg) {
    uint64_t send_lat = flowsim_send_latency_ns();
    if (send_lat > 0) {
        FlowSim::Schedule(send_lat, flowsim_pxn_send_next, arg);
    } else {
        flowsim_pxn_send_next(arg);
    }
}

static void flowsim_pxn_send_overlap(
    FlowSimCallbackData* original,
    const std::vector<std::pair<int, int>>& legs) {
    if (legs.empty()) {
        flowsim_completion_callback(original);
        return;
    }

    FlowSimPxnOverlapData* overlap =
        new FlowSimPxnOverlapData{original, legs.size()};
    for (const auto& leg : legs) {
        FlowSim::Send(
            leg.first,
            leg.second,
            original->count,
            original->flowTag.tag_id,
            flowsim_pxn_overlap_leg_completion_callback,
            overlap,
            true,
            flowsim_route_hash(original->flowTag));
    }
}

static void flowsim_pxn_overlap_leg_completion_callback(void* arg) {
    FlowSimPxnOverlapData* overlap = static_cast<FlowSimPxnOverlapData*>(arg);
    if (overlap->remaining_legs == 0) {
        return;
    }

    overlap->remaining_legs--;
    if (overlap->remaining_legs == 0) {
        FlowSimCallbackData* original = overlap->original_data;
        delete overlap;
        flowsim_completion_callback(original);
    }
}

static void flowsim_pxn_send_pipeline(
    FlowSimCallbackData* original,
    const std::vector<std::pair<int, int>>& legs) {
    if (legs.empty()) {
        flowsim_completion_callback(original);
        return;
    }

    FlowSimPxnPipelineData* pipeline =
        new FlowSimPxnPipelineData{original, legs, 0, legs.size()};
    flowsim_pxn_pipeline_launch_next(pipeline);
}

static void flowsim_pxn_pipeline_launch_next(void* arg) {
    FlowSimPxnPipelineData* pipeline = static_cast<FlowSimPxnPipelineData*>(arg);
    if (pipeline->next_leg >= pipeline->legs.size()) {
        return;
    }

    std::pair<int, int> leg = pipeline->legs[pipeline->next_leg++];
    FlowSim::Send(
        leg.first,
        leg.second,
        pipeline->original_data->count,
        pipeline->original_data->flowTag.tag_id,
        flowsim_pxn_pipeline_leg_completion_callback,
        pipeline,
        true,
        flowsim_route_hash(pipeline->original_data->flowTag));

    if (pipeline->next_leg < pipeline->legs.size()) {
        uint64_t delay = flowsim_pxn_pipeline_delay_ns();
        if (delay > 0) {
            FlowSim::Schedule(delay, flowsim_pxn_pipeline_launch_next, pipeline);
        } else {
            flowsim_pxn_pipeline_launch_next(pipeline);
        }
    }
}

static void flowsim_pxn_pipeline_leg_completion_callback(void* arg) {
    FlowSimPxnPipelineData* pipeline = static_cast<FlowSimPxnPipelineData*>(arg);
    if (pipeline->remaining_legs == 0) {
        return;
    }

    pipeline->remaining_legs--;
    if (pipeline->remaining_legs == 0) {
        FlowSimCallbackData* original = pipeline->original_data;
        delete pipeline;
        flowsim_completion_callback(original);
    }
}

// Static callback function for FlowSim receiver events
static void flowsim_receiver_callback(void* arg) {
    FlowSimCallbackData* data = static_cast<FlowSimCallbackData*>(arg);
    
    // COPY NS-3's EXACT DEPENDENCY LOGIC: Only notify receiver if all flows in batch are ready
    if (is_receive_finished(data->src, data->dst, data->flowTag)) {
        data->network->notify_receiver_packet_arrived(data->src, data->dst, data->count, data->flowTag);
    }
    delete data;
}

void FlowSimNetWork::notify_receiver_packet_arrived(int sender_node, int receiver_node, uint64_t message_size, AstraSim::ncclFlowTag flowTag) {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::NotifyReceiver);
    MockNcclLog* NcclLog = MockNcclLog::getInstance();
    
    int tag = flowTag.tag_id;
    
    // Check if receiver is registered
    auto recv_key = make_pair(tag, make_pair(sender_node, receiver_node));
    // Check if receiver is registered (no logging needed)
    if (expeRecvHash.find(recv_key) != expeRecvHash.end()) {
        task1 t = expeRecvHash[recv_key];
        
        if (t.count == message_size) {
            // Remove from receiver hash
            expeRecvHash.erase(recv_key);
            
            // Update nodeHash
            if (nodeHash.find(make_pair(receiver_node, 1)) == nodeHash.end()) {
                nodeHash[make_pair(receiver_node, 1)] = message_size;
            } else {
                nodeHash[make_pair(receiver_node, 1)] += message_size;
            }
            
            // Set the flowTag in the event handler data - CRITICAL for flow continuity
            AstraSim::RecvPacketEventHadndlerData* ehd = (AstraSim::RecvPacketEventHadndlerData*) t.fun_arg;
            // MATCH NS3: Check for pending flowTag and restore it
            assert(ehd->flowTag.current_flow_id == -1 && ehd->flowTag.child_flow_id == -1);
            if(receiver_pending_queue.count(std::make_pair(std::make_pair(receiver_node, sender_node),tag))!= 0) {
                AstraSim::ncclFlowTag pending_tag = receiver_pending_queue[std::make_pair(std::make_pair(receiver_node, sender_node),tag)];
                receiver_pending_queue.erase(std::make_pair(std::make_pair(receiver_node,sender_node),tag));
                ehd->flowTag = pending_tag;
            } else {
                ehd->flowTag = flowTag;
            }
            
            NcclLog->writeLog(NcclLogLevel::DEBUG,"FlowSim triggering PacketReceived event for receiver cur_id=%d", ehd->flowTag.current_flow_id);
            
            // Call receiver handler directly (NS3-style) to continue AstraSim chain
            t.msg_handler(t.fun_arg);
            
        } else {
            NcclLog->writeLog(NcclLogLevel::ERROR,"FlowSim receiver size mismatch: expected=%lu actual=%lu", t.count, message_size);
        }
    } else {
        // Mirror NS3: queue flowTag and accumulate received size until receiver registers
        receiver_pending_queue[std::make_pair(std::make_pair(receiver_node, sender_node), tag)] = flowTag;
        auto rkey = make_pair(tag, make_pair(sender_node, receiver_node));
        if (recvHash.find(rkey) == recvHash.end()) {
            recvHash[rkey] = message_size;
        } else {
            recvHash[rkey] += message_size;
        }
        NcclLog->writeLog(NcclLogLevel::DEBUG,"FlowSim receiver not found yet; queued pending tag=%d src=%d dst=%d size=%lu", tag, sender_node, receiver_node, message_size);
    }
}

void FlowSimNetWork::notify_sender_sending_finished(int sender_node, int receiver_node, uint64_t message_size, AstraSim::ncclFlowTag flowTag) {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::NotifySender);
    static int callback_count = 0;
    callback_count++;
    
    // Add CALLBACK logging to match NS3 pattern (first 5 + every 10000th)
    if (fs_verbose && (callback_count <= 5 || callback_count % 10000 == 0)) {
        std::cout << "[FLOWSIM] CALLBACK #" << callback_count << " at time=" << FlowSim::Now() << "ns: "
                  << "src=" << sender_node << " -> dst=" << receiver_node << ", "
                  << "size=" << message_size << ", tag=" << flowTag.tag_id << std::endl;
    }
    

    
    int tag = flowTag.tag_id;        
    auto skey = make_pair(tag, make_pair(sender_node, receiver_node));
    
    if (sentHash.find(skey) != sentHash.end()) {
      task1 t2 = sentHash[skey];
      AstraSim::SendPacketEventHandlerData* ehd = (AstraSim::SendPacketEventHandlerData*) t2.fun_arg;
      ehd->flowTag = flowTag;   
      
      if (t2.count == message_size) {
        write_fct_line(result_dir, sender_node, receiver_node, message_size, flowTag);
        sentHash.erase(skey);
        if (nodeHash.find(make_pair(sender_node, 0)) == nodeHash.end()) {
          nodeHash[make_pair(sender_node, 0)] = message_size;
        } else {
          nodeHash[make_pair(sender_node, 0)] += message_size;
        }
        
        // Call sender handler directly (NS3-style) to continue AstraSim chain
        t2.msg_handler(t2.fun_arg);
        
        goto sender_end_1st_section;
      } else {
        MockNcclLog* NcclLog = MockNcclLog::getInstance();
        NcclLog->writeLog(NcclLogLevel::ERROR,"sentHash msg size != sender_node %d receiver_node %d message_size %lu flow_id ",sender_node,receiver_node,message_size);
      }
    } else {
      MockNcclLog* NcclLog = MockNcclLog::getInstance();
      NcclLog->writeLog(NcclLogLevel::ERROR,"sentHash cann't find sender_node %d receiver_node %d message_size %lu",sender_node,receiver_node,message_size);
    }       

sender_end_1st_section:
    return;
}

int FlowSimNetWork::sim_recv(
    void* buffer,
    uint64_t count,
    int /*type*/,
    int src,
    int tag,
    AstraSim::sim_request* request,
    void (*msg_handler)(void* fun_arg),
    void* fun_arg) {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::SimRecv);
    
    // Implement proper receiver-side event handling like NS3
    MockNcclLog* NcclLog = MockNcclLog::getInstance();
    AstraSim::ncclFlowTag flowTag = request->flowTag;
    src += npu_offset;
    
    // Store receiver task
    task1 t;
    t.src = src;
    t.dest = rank;
    t.count = count;
    t.type = 1;  // receiver type
    t.fun_arg = fun_arg;
    t.msg_handler = msg_handler;
    
    AstraSim::RecvPacketEventHadndlerData* ehd = (AstraSim::RecvPacketEventHadndlerData*) t.fun_arg;
    AstraSim::EventType event = ehd->event;
    tag = ehd->flowTag.tag_id;
    
    NcclLog->writeLog(NcclLogLevel::DEBUG,"FlowSim sim_recv on rank %d tag_id %d channel_id %d",rank,tag,ehd->flowTag.channel_id);
    
    // EXACTLY MATCH NS3's sim_recv logic
    auto key = make_pair(tag, make_pair(t.src, t.dest));
    if (recvHash.find(key) != recvHash.end()) {
        // Data already arrived - immediate callback like NS3
        uint64_t existing_count = recvHash[key];
        if (existing_count == t.count) {
            recvHash.erase(key);
            // Restore pending flowTag like NS3
            if(receiver_pending_queue.count(std::make_pair(std::make_pair(rank, src),tag))!= 0) {
                AstraSim::ncclFlowTag pending_tag = receiver_pending_queue[std::make_pair(std::make_pair(rank, src),tag)];
                receiver_pending_queue.erase(std::make_pair(std::make_pair(rank,src),tag));
                ehd->flowTag = pending_tag;
            }
            // Immediate callback
            t.msg_handler(t.fun_arg);
            NcclLog->writeLog(NcclLogLevel::DEBUG,"FlowSim sim_recv immediate callback - data already arrived");
            return 0;
        } else if (existing_count > t.count) {
            recvHash[key] = existing_count - t.count;
            // Restore pending flowTag like NS3
            if(receiver_pending_queue.count(std::make_pair(std::make_pair(rank, src),tag))!= 0) {
                AstraSim::ncclFlowTag pending_tag = receiver_pending_queue[std::make_pair(std::make_pair(rank, src),tag)];
                receiver_pending_queue.erase(std::make_pair(std::make_pair(rank,src),tag));
                ehd->flowTag = pending_tag;
            }
            // Immediate callback
            t.msg_handler(t.fun_arg);
            NcclLog->writeLog(NcclLogLevel::DEBUG,"FlowSim sim_recv partial immediate callback");
            return 0;
        } else {
            recvHash.erase(key);
            t.count -= existing_count;
            expeRecvHash[key] = t;
        }
    } else {
        // Register expected receive like NS3
        if (expeRecvHash.find(key) == expeRecvHash.end()) {
            expeRecvHash[key] = t;
            NcclLog->writeLog(NcclLogLevel::DEBUG,"FlowSim sim_recv registered new receiver src=%d dst=%d tag=%d count=%lu",
                             t.src, t.dest, tag, count);
        } else {
            // Multiple recv calls for same key - should not happen in normal flow
            NcclLog->writeLog(NcclLogLevel::ERROR,"FlowSim sim_recv duplicate registration src=%d dst=%d tag=%d",
                             t.src, t.dest, tag);
        }
    }
    
    return 0;
}
