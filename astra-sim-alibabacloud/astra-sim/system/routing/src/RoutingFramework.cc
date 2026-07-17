/******************************************************************************
This source code is licensed under the MIT license found in the
LICENSE file in the root directory of this source tree.
*******************************************************************************/

#include "../include/RoutingFramework.h"
#include <iostream>
#include <map>
#include <algorithm>
#include <queue>
#include <set>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <functional>
#include <limits>
#include <string>

namespace AstraSim {

enum class FlowSimEcmpSeedMode {
    SrcIp,
    NodeId,
};

enum class FlowSimRoutingPolicy {
    Legacy,
    Candidate,
    Ns3PerHop,
    ResilientEcmp,
    Spray,
};

static std::string normalize_env_value(const char* value) {
    std::string normalized = value ? value : "";
    std::transform(
        normalized.begin(),
        normalized.end(),
        normalized.begin(),
        [](unsigned char c) { return std::tolower(c); });
    return normalized;
}

static FlowSimEcmpSeedMode flowsim_ecmp_seed_mode() {
    static FlowSimEcmpSeedMode mode = []() {
        const char* seed_env = std::getenv("FLOWSIM_ECMP_SEED");
        if (seed_env == nullptr || std::strlen(seed_env) == 0) {
            seed_env = std::getenv("AS_FLOWSIM_ECMP_SEED");
        }

        std::string seed_value = normalize_env_value(seed_env);
        if (seed_value.empty() || seed_value == "srcip" ||
            seed_value == "source_ip" || seed_value == "source-ip") {
            return FlowSimEcmpSeedMode::SrcIp;
        }
        if (seed_value == "node" || seed_value == "nodeid" ||
            seed_value == "node_id" || seed_value == "ns3") {
            return FlowSimEcmpSeedMode::NodeId;
        }

        std::cerr << "[ROUTING] Unknown FLOWSIM_ECMP_SEED=" << seed_value
                  << ", expected srcip/node" << std::endl;
        std::abort();
    }();
    return mode;
}

static const char* flowsim_ecmp_seed_mode_name() {
    switch (flowsim_ecmp_seed_mode()) {
        case FlowSimEcmpSeedMode::SrcIp:
            return "srcip";
        case FlowSimEcmpSeedMode::NodeId:
            return "node";
    }
    return "unknown";
}

static uint32_t flowsim_ecmp_seed(int current_node, uint32_t src_ip) {
    if (flowsim_ecmp_seed_mode() == FlowSimEcmpSeedMode::NodeId) {
        return static_cast<uint32_t>(current_node);
    }
    return src_ip;
}

static uint16_t flowsim_ecmp_src_port() {
    static uint16_t src_port = []() {
        const char* port_env = std::getenv("FLOWSIM_ECMP_SRC_PORT");
        if (port_env == nullptr || std::strlen(port_env) == 0) {
            port_env = std::getenv("AS_FLOWSIM_ECMP_SRC_PORT");
        }
        if (port_env == nullptr || std::strlen(port_env) == 0) {
            return static_cast<uint16_t>(10006);
        }
        long value = std::strtol(port_env, nullptr, 10);
        if (value < 0 || value > 65535) {
            std::cerr << "[ROUTING] Invalid FLOWSIM_ECMP_SRC_PORT=" << port_env
                      << ", expected [0,65535]" << std::endl;
            std::abort();
        }
        return static_cast<uint16_t>(value);
    }();
    return src_port;
}

static bool flowsim_ecmp_flow_hash_enabled() {
    static bool enabled = []() {
        const char* value = std::getenv("FLOWSIM_ECMP_FLOW_HASH");
        if (value == nullptr || std::strlen(value) == 0) {
            value = std::getenv("AS_FLOWSIM_ECMP_FLOW_HASH");
        }
        if (value == nullptr || std::strlen(value) == 0) {
            return false;
        }
        std::string normalized = normalize_env_value(value);
        return normalized == "1" || normalized == "true" ||
               normalized == "yes" || normalized == "on";
    }();
    return enabled;
}

static FlowSimRoutingPolicy flowsim_routing_policy() {
    static FlowSimRoutingPolicy policy = []() {
        const char* value = std::getenv("FLOWSIM_ROUTING_POLICY");
        if (value == nullptr || std::strlen(value) == 0) {
            value = std::getenv("AS_FLOWSIM_ROUTING_POLICY");
        }

        std::string normalized = normalize_env_value(value);
        if (normalized.empty()) {
            return flowsim_ecmp_flow_hash_enabled()
                ? FlowSimRoutingPolicy::Candidate
                : FlowSimRoutingPolicy::Legacy;
        }
        if (normalized == "legacy" || normalized == "fixed") {
            return FlowSimRoutingPolicy::Legacy;
        }
        if (normalized == "candidate" || normalized == "multi_hash" ||
            normalized == "multi-hash") {
            return FlowSimRoutingPolicy::Candidate;
        }
        if (normalized == "ns3_per_hop" || normalized == "ns3-per-hop" ||
            normalized == "per_hop" || normalized == "per-hop") {
            return FlowSimRoutingPolicy::Ns3PerHop;
        }
        if (normalized == "ecmp" || normalized == "resilient_ecmp" ||
            normalized == "resilient-ecmp" || normalized == "hrw") {
            return FlowSimRoutingPolicy::ResilientEcmp;
        }
        if (normalized == "spray" || normalized == "packet_spray" ||
            normalized == "packet-spray") {
            return FlowSimRoutingPolicy::Spray;
        }

        std::cerr << "[ROUTING] Unknown FLOWSIM_ROUTING_POLICY=" << normalized
                  << ", expected legacy/candidate/ns3_per_hop/ecmp/spray"
                  << std::endl;
        std::abort();
    }();
    return policy;
}

static const char* flowsim_routing_policy_name() {
    switch (flowsim_routing_policy()) {
        case FlowSimRoutingPolicy::Legacy:
            return "legacy";
        case FlowSimRoutingPolicy::Candidate:
            return "candidate";
        case FlowSimRoutingPolicy::Ns3PerHop:
            return "ns3_per_hop";
        case FlowSimRoutingPolicy::ResilientEcmp:
            return "ecmp";
        case FlowSimRoutingPolicy::Spray:
            return "spray";
    }
    return "unknown";
}

static size_t flowsim_ecmp_path_count() {
    static size_t count = []() {
        const char* value = std::getenv("FLOWSIM_ECMP_PATH_COUNT");
        if (value == nullptr || std::strlen(value) == 0) {
            value = std::getenv("AS_FLOWSIM_ECMP_PATH_COUNT");
        }
        if (value == nullptr || std::strlen(value) == 0) {
            return static_cast<size_t>(4);
        }
        long parsed = std::strtol(value, nullptr, 10);
        if (parsed < 1 || parsed > 16) {
            std::cerr << "[ROUTING] Invalid FLOWSIM_ECMP_PATH_COUNT=" << value
                      << ", expected [1,16]" << std::endl;
            std::abort();
        }
        return static_cast<size_t>(parsed);
    }();
    return count;
}

static size_t flowsim_spray_width() {
    static size_t width = []() {
        const char* value = std::getenv("FLOWSIM_SPRAY_WIDTH");
        if (value == nullptr || std::strlen(value) == 0) {
            value = std::getenv("AS_FLOWSIM_SPRAY_WIDTH");
        }
        if (value == nullptr || std::strlen(value) == 0) {
            return static_cast<size_t>(4);
        }
        long parsed = std::strtol(value, nullptr, 10);
        if (parsed < 1 || parsed > 16) {
            std::cerr << "[ROUTING] Invalid FLOWSIM_SPRAY_WIDTH=" << value
                      << ", expected [1,16]" << std::endl;
            std::abort();
        }
        return static_cast<size_t>(parsed);
    }();
    return width;
}

static uint64_t flowsim_mix64(uint64_t value) {
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

static uint16_t flowsim_ns3_src_port(uint64_t flow_hash) {
    constexpr uint32_t base_port = 10000;
    constexpr uint32_t port_count = 65536 - base_port;
    return static_cast<uint16_t>(
        base_port + (flowsim_mix64(flow_hash) % port_count));
}

static uint64_t flowsim_candidate_hash(int src_node, int dst_node, size_t index) {
    uint64_t pair = (static_cast<uint64_t>(static_cast<uint32_t>(src_node)) << 32) |
                    static_cast<uint32_t>(dst_node);
    return flowsim_mix64(pair ^ (0x9e3779b97f4a7c15ULL * (index + 1)));
}

static uint64_t flowsim_path_identity(const std::vector<int>& path) {
    uint64_t identity = 0x6a09e667f3bcc909ULL;
    for (int node : path) {
        identity = flowsim_mix64(
            identity ^ static_cast<uint64_t>(static_cast<uint32_t>(node)));
    }
    return identity;
}

static uint64_t flowsim_hrw_score(
    uint64_t flow_hash,
    int src_node,
    int dst_node,
    int current_node,
    int next_node) {
    uint64_t endpoint_key =
        (static_cast<uint64_t>(static_cast<uint32_t>(src_node)) << 32) |
        static_cast<uint32_t>(dst_node);
    uint64_t hop_key =
        (static_cast<uint64_t>(static_cast<uint32_t>(current_node)) << 32) |
        static_cast<uint32_t>(next_node);
    return flowsim_mix64(
        flowsim_mix64(flow_hash ^ endpoint_key) ^ flowsim_mix64(hop_key));
}

static uint32_t flowsim_ecmp_hash_seed(
    int current_node,
    uint32_t src_ip,
    uint64_t flow_hash,
    bool use_flow_hash) {
    uint32_t seed = flowsim_ecmp_seed(current_node, src_ip);
    if (!use_flow_hash) {
        return seed;
    }

    // Mix the flow identity into the ECMP seed. The route remains stable for
    // one flow, while different flow IDs can select different equal-cost hops.
    uint32_t low = static_cast<uint32_t>(flow_hash);
    uint32_t high = static_cast<uint32_t>(flow_hash >> 32);
    seed ^= low + 0x9e3779b9U + (seed << 6) + (seed >> 2);
    seed ^= high + 0x85ebca6bU + (seed << 6) + (seed >> 2);
    seed ^= seed >> 16;
    seed *= 0x7feb352dU;
    seed ^= seed >> 15;
    return seed;
}

RoutingFramework::RoutingFramework() : topology_() {
    ecmp_seed_ = 0;
}

bool RoutingFramework::ParseTopology(const std::string& topology_file) {
    flowsim_node_path_cache_.clear();
    flowsim_candidate_path_cache_.clear();
    flowsim_candidate_path_limits_.clear();
    flowsim_distance_to_destination_cache_.clear();
    flow_to_path_map_.clear();
    next_hop_tables_.clear();
    routing_tables_.clear();
    pair_rtt_.clear();
    pair_bandwidth_.clear();
    return topology_.ParseFile(topology_file);
}

int RoutingFramework::GetOutInterface(int src_node, int dst_node, uint32_t src_ip, uint32_t dst_ip, 
                                     uint8_t protocol, uint16_t src_port, uint16_t dst_port, uint32_t seed) {
    if (!IsTopologyLoaded()) {
        return -1;
    }
    
    int node_count = topology_.GetNodeCount();
    if (src_node < 0 || src_node >= node_count || dst_node < 0 || dst_node >= node_count) {
        return -1;
    }
    
    if (src_node == dst_node) {
        return -1;
    }
    
    auto next_hops = GetPrecalculatedNextHops(src_node, dst_node);
    if (next_hops.empty()) {
        return -1;
    }
    
    if (next_hops.size() == 1) {
        return next_hops[0];
    }
    
    union {
        uint8_t u8[4+4+2+2];
        uint32_t u32[3];
    } buf;
    
    buf.u32[0] = src_ip;
    buf.u32[1] = dst_ip;
    buf.u32[2] = src_port | ((uint32_t)dst_port << 16);
    
    uint32_t hash = EcmpHash(buf.u8, 12, seed);
    uint32_t interface_idx = hash % next_hops.size();
    
    return next_hops[interface_idx];
}

int RoutingFramework::GetOutInterface(const FlowKey& flow_key, uint32_t seed) {
    int src_node = -1, dst_node = -1;
    int node_count = topology_.GetNodeCount();
    
    for (int i = 0; i < node_count; i++) {
        if (topology_.NodeIdToIp(i) == flow_key.src_ip) {
            src_node = i;
        }
        if (topology_.NodeIdToIp(i) == flow_key.dst_ip) {
            dst_node = i;
        }
    }
    
    if (src_node == -1 || dst_node == -1) {
        return -1;
    }
    
    return GetOutInterface(src_node, dst_node, flow_key.src_ip, flow_key.dst_ip, 
                          flow_key.protocol, flow_key.src_port, flow_key.dst_port, seed);
}

std::vector<int> RoutingFramework::GetNextHopInterfaces(int src_node, int dst_node) {
    return GetPrecalculatedNextHops(src_node, dst_node);
}

void RoutingFramework::PrecalculateRoutingTables() {
    flowsim_node_path_cache_.clear();
    if (!IsTopologyLoaded()) {
        routing_tables_.clear();
        return;
    }
    
    int node_count = topology_.GetNodeCount();
    
    for (int src_id = 0; src_id < node_count; src_id++) {
        int ntype = topology_.GetNodeType(src_id);
        // Build routing table for any forwarding element: Host (0), Switch (1), NVSwitch (2)
        if (ntype == 0 || ntype == 1 || ntype == 2) {
            CalculateRouteNS3Style(src_id);
        }
    }
    
    BuildRoutingTablesFromNextHop();
    
    // Compute pair RTT and bandwidth tables (same logic as NS3)
    ComputePairRttAndBandwidth();
}

std::vector<int> RoutingFramework::GetPrecalculatedNextHops(int src_node, int dst_node) const {
    auto it = routing_tables_.find(src_node);
    if (it == routing_tables_.end()) {
        return {};
    }
    
    uint32_t dst_ip = topology_.NodeIdToIp(dst_node);
    auto dst_it = it->second.find(dst_ip);
    if (dst_it == it->second.end()) {
        return {};
    }
    
    return dst_it->second;
}

const std::unordered_map<uint32_t, std::vector<int>>& RoutingFramework::GetRoutingTable(int node_id) const {
    static std::unordered_map<uint32_t, std::vector<int>> empty_table;
    auto it = routing_tables_.find(node_id);
    if (it == routing_tables_.end()) {
        return empty_table;
    }
    return it->second;
}

void RoutingFramework::CalculateRouteNS3Style(int host_node) {
    std::map<int, int> dis;
    std::map<int, std::vector<int>> nextHop;
    std::vector<int> q;
    q.push_back(host_node);
    dis[host_node] = 0;

    // Prefer intra-chassis NVSwitch path for hosts sharing the same NVSwitch.
    // If host_node is connected to NVSwitch N, then for any host H also connected
    // to N, set the first-hop to N. BFS below will not overwrite because we only
    // set host nextHop entries when not already present.
    const auto& graph_pref = topology_.GetGraph();
    if (host_node >= 0 && host_node < (int)graph_pref.size()) {
        for (int neighbor_switch : graph_pref[host_node]) {
            if (topology_.GetNodeType(neighbor_switch) == 2) { // NVSwitch
                // For all neighbors of this NVSwitch, if they are hosts, prefer NVSwitch path
                if (neighbor_switch >= 0 && neighbor_switch < (int)graph_pref.size()) {
                    for (int maybe_host : graph_pref[neighbor_switch]) {
                        if (maybe_host != host_node && topology_.GetNodeType(maybe_host) == 0) {
                            nextHop[maybe_host].clear();
                            nextHop[maybe_host].push_back(neighbor_switch);
                        }
                    }
                }
            }
        }
    }

    for (int i = 0; i < (int)q.size(); i++) {
        int now = q[i];
        int d = dis[now];
        const auto& neighbors = topology_.GetGraph()[now];
        
        for (int next : neighbors) {
            if (dis.find(next) == dis.end()) {
                dis[next] = d + 1;
                if (topology_.GetNodeType(next) == 1 || topology_.GetNodeType(next) == 2) {
                    q.push_back(next);
                }
            }
            
            if (d + 1 == dis[next]) {
                bool via_nvswitch = false;
                
                if (nextHop.find(next) != nextHop.end()) {
                    for (int x : nextHop[next]) {
                        if (topology_.GetNodeType(x) == 2) {
                            via_nvswitch = true;
                            break;
                        }
                    }
                }
                
                if (via_nvswitch == false) {
                    if (topology_.GetNodeType(now) == 2) {
                        nextHop[next].clear();
                    }
                    nextHop[next].push_back(now);
                } else if (via_nvswitch == true && topology_.GetNodeType(now) == 2) {
                    nextHop[next].push_back(now);
                }
                
                if (topology_.GetNodeType(next) == 0 && nextHop.find(next) == nextHop.end()) {
                    nextHop[next].push_back(now);
                }
            }
        }
    }
    
    next_hop_tables_[host_node] = nextHop;
}

void RoutingFramework::BuildRoutingTablesFromNextHop() {
    int node_count = topology_.GetNodeCount();
    
    for (const auto& host_pair : next_hop_tables_) {
        int host_node = host_pair.first;
        const auto& nextHop = host_pair.second;
        
        for (const auto& dst_pair : nextHop) {
            int dst_node = dst_pair.first;
            const auto& nexts = dst_pair.second;
            
            uint32_t dst_ip = topology_.NodeIdToIp(dst_node);
            
            for (int next : nexts) {
                int interface = GetInterfaceIndex(host_node, next);
                if (interface >= 0) {
                    routing_tables_[host_node][dst_ip].push_back(interface);
                } else {
                    std::vector<int> path = FindPath(host_node, next);
                    if (!path.empty() && path.size() > 1) {
                        int first_hop = path[1];
                        int interface = GetInterfaceIndex(host_node, first_hop);
                        if (interface >= 0) {
                            routing_tables_[host_node][dst_ip].push_back(interface);
                        }
                    }
                }
            }
        }
    }
    
    for (int src_host = 0; src_host < node_count; src_host++) {
        for (int dst_host = 0; dst_host < node_count; dst_host++) {
            if (topology_.GetNodeType(dst_host) != 0) continue;
            if (src_host == dst_host) continue;
            
            uint32_t dst_ip = topology_.NodeIdToIp(dst_host);
            auto it = routing_tables_.find(src_host);
            if (it != routing_tables_.end() && it->second.find(dst_ip) != it->second.end()) {
                continue;
            }
            
            const auto& neighbors = topology_.GetGraph()[src_host];
            bool direct_connection = false;
            for (int neighbor : neighbors) {
                if (neighbor == dst_host) {
                    direct_connection = true;
                    break;
                }
            }
            
            if (direct_connection) {
                int interface = GetInterfaceIndex(src_host, dst_host);
                if (interface >= 0) {
                    routing_tables_[src_host][dst_ip].push_back(interface);
                }
            } else {
                auto host_it = next_hop_tables_.find(src_host);
                if (host_it != next_hop_tables_.end()) {
                    auto dst_it = host_it->second.find(dst_host);
                    if (dst_it != host_it->second.end()) {
                        const auto& next_hops = dst_it->second;
                        for (int next_hop : next_hops) {
                            int interface = GetInterfaceIndex(src_host, next_hop);
                            if (interface >= 0) {
                                routing_tables_[src_host][dst_ip].push_back(interface);
                            } else {
                                std::vector<int> path = FindPath(src_host, next_hop);
                                if (!path.empty() && path.size() > 1) {
                                    int first_hop = path[1];
                                    int interface = GetInterfaceIndex(src_host, first_hop);
                                    if (interface >= 0) {
                                        routing_tables_[src_host][dst_ip].push_back(interface);
                                    }
                                }
                            }
                        }
                    }
                }
                
                if (routing_tables_[src_host][dst_ip].empty()) {
                    std::vector<int> path = FindPath(src_host, dst_host);
                    if (!path.empty() && path.size() > 1) {
                        int first_hop = path[1];
                        int interface = GetInterfaceIndex(src_host, first_hop);
                        if (interface >= 0) {
                            routing_tables_[src_host][dst_ip].push_back(interface);
                        }
                    }
                }
            }
        }
    }
}

std::vector<int> RoutingFramework::FindPath(int src, int dst) const {
    const auto& graph = topology_.GetGraph();
    int node_count = graph.size();
    
    std::vector<bool> visited(node_count, false);
    std::vector<int> parent(node_count, -1);
    std::queue<int> q;
    
    q.push(src);
    visited[src] = true;
    
    while (!q.empty()) {
        int current = q.front();
        q.pop();
        
        if (current == dst) {
            std::vector<int> path;
            int node = dst;
            while (node != -1) {
                path.push_back(node);
                node = parent[node];
            }
            std::reverse(path.begin(), path.end());
            return path;
        }
        
        for (int neighbor : graph[current]) {
            if (!visited[neighbor]) {
                if (topology_.GetNodeType(neighbor) == 0 && neighbor != src && neighbor != dst) {
                    continue;
                }
                
                visited[neighbor] = true;
                parent[neighbor] = current;
                q.push(neighbor);
            }
        }
    }
    
    return {};
}

int RoutingFramework::GetInterfaceIndex(int from_node, int to_node) const {
    const auto& graph = topology_.GetGraph();
    if (from_node < 0 || from_node >= graph.size()) {
        return -1;
    }
    
    const auto& neighbors = graph[from_node];
    for (int neighbor : neighbors) {
        if (neighbor == to_node) {
            const auto& interface_map = topology_.GetInterfaceMap();
            auto it = interface_map.find(from_node);
            if (it != interface_map.end()) {
                auto dst_it = it->second.find(to_node);
                if (dst_it != it->second.end()) {
                    return dst_it->second;
                }
            }
            
            return to_node + 1;
        }
    }
    
    return -1;
}

int RoutingFramework::GetNextNodeFromInterface(int from_node, int interface) const {
    const auto& graph = topology_.GetGraph();
    if (from_node < 0 || from_node >= graph.size()) {
        return -1;
    }
    
    const auto& neighbors = graph[from_node];
    for (int neighbor : neighbors) {
        int neighbor_interface = GetInterfaceIndex(from_node, neighbor);
        if (neighbor_interface == interface) {
            return neighbor;
        }
    }
    
    return -1;
}

uint32_t RoutingFramework::EcmpHash(const uint8_t* key, size_t len, uint32_t seed) const {
    uint32_t h = seed;
    if (len > 3) {
        const uint32_t* key_x4 = (const uint32_t*) key;
        size_t i = len >> 2;
        do {
            uint32_t k = *key_x4++;
            k *= 0xcc9e2d51;
            k = (k << 15) | (k >> 17);
            k *= 0x1b873593;
            h ^= k;
            h = (h << 13) | (h >> 19);
            h += (h << 2) + 0xe6546b64;
        } while (--i);
        key = (const uint8_t*) key_x4;
    }
    if (len & 3) {
        size_t i = len & 3;
        uint32_t k = 0;
        key = &key[i - 1];
        do {
            k <<= 8;
            k |= *key--;
        } while (--i);
        k *= 0xcc9e2d51;
        k = (k << 15) | (k >> 17);
        k *= 0x1b873593;
        h ^= k;
    }
    h ^= len;
    h ^= h >> 16;
    h *= 0x85ebca6b;
    h ^= h >> 13;
    h *= 0xc2b2ae35;
    h ^= h >> 16;
    return h;
}

std::vector<std::pair<FlowKey, int>> RoutingFramework::PrecalculateFlowPathsWithTracing(
    int node_count, const std::function<uint32_t(int)>& node_id_to_ip,
    const std::function<int(int,int)>& get_node_type,
    uint16_t src_port, uint16_t dst_port, uint8_t protocol) {
    
    std::vector<std::pair<FlowKey, int>> flow_paths;
    
    if (!IsTopologyLoaded()) {
        return flow_paths;
    }
    
    for (int src_id = 0; src_id < node_count; src_id++) {
        if (get_node_type(src_id, 0) != 0) continue; // Only hosts
        
        for (int dst_id = 0; dst_id < node_count; dst_id++) {
            if (get_node_type(dst_id, 0) != 0) continue; // Only hosts
            if (src_id == dst_id) continue;
            
            uint32_t src_ip = node_id_to_ip(src_id);
            uint32_t dst_ip = node_id_to_ip(dst_id);
            
            int current = src_id;
            while (current != dst_id) {
                std::vector<int> interfaces = GetNextHopInterfaces(current, dst_id);
                if (interfaces.empty()) {
                    break;
                }
                
                // Select interface via ECMP hash seed = current node
                union { uint8_t u8[12]; uint32_t u32[3]; } buf;
                buf.u32[0] = src_ip;
                buf.u32[1] = dst_ip;
                buf.u32[2] = src_port | ((uint32_t)dst_port << 16);
                
                uint32_t hash =
                    EcmpHash(buf.u8, 12, flowsim_ecmp_seed(current, src_ip));
                int selected_interface = interfaces[ hash % interfaces.size() ];
                
                // Store mapping for this hop (host or switch)
                    FlowKey key;
                key.cur_node = current;
                    key.src_ip = src_ip;
                    key.dst_ip = dst_ip;
                    key.protocol = protocol;
                    key.src_port = src_port;
                    key.dst_port = dst_port;
                flow_paths.push_back({key, static_cast<uint32_t>(selected_interface)});
                
                int next_node = GetNextNodeFromInterface(current, selected_interface);
                if (next_node < 0 || next_node == current) {
                    break;
                }
                current = next_node;
            }
        }
    }
    
    return flow_paths;
}


std::vector<int> RoutingFramework::GetFlowSimEqualCostNextNodes(
    int current_node,
    int dst_node) const {
    const auto& graph = topology_.GetGraph();
    const int node_count = static_cast<int>(graph.size());
    if (current_node < 0 || current_node >= node_count ||
        dst_node < 0 || dst_node >= node_count ||
        current_node == dst_node) {
        return {};
    }

    // Keep intra-chassis traffic on NVSwitch when both an NVLink path and a
    // same-length fabric path exist.
    if (topology_.GetNodeType(current_node) == 0 &&
        topology_.GetNodeType(dst_node) == 0) {
        std::vector<int> local_nvswitches;
        for (int neighbor : graph[current_node]) {
            if (topology_.GetNodeType(neighbor) != 2) {
                continue;
            }
            const auto& nvswitch_neighbors = graph[neighbor];
            if (std::find(
                    nvswitch_neighbors.begin(),
                    nvswitch_neighbors.end(),
                    dst_node) != nvswitch_neighbors.end()) {
                local_nvswitches.push_back(neighbor);
            }
        }
        if (!local_nvswitches.empty()) {
            std::sort(local_nvswitches.begin(), local_nvswitches.end());
            local_nvswitches.erase(
                std::unique(local_nvswitches.begin(), local_nvswitches.end()),
                local_nvswitches.end());
            return local_nvswitches;
        }
    }

    auto distances_it = flowsim_distance_to_destination_cache_.find(dst_node);
    if (distances_it == flowsim_distance_to_destination_cache_.end()) {
        std::vector<int> distances(static_cast<size_t>(node_count), -1);
        std::queue<int> pending;
        distances[static_cast<size_t>(dst_node)] = 0;
        pending.push(dst_node);

        while (!pending.empty()) {
            int node = pending.front();
            pending.pop();
            for (int neighbor : graph[node]) {
                if (distances[static_cast<size_t>(neighbor)] >= 0) {
                    continue;
                }
                distances[static_cast<size_t>(neighbor)] =
                    distances[static_cast<size_t>(node)] + 1;
                // Hosts can be endpoints but must never become transit nodes.
                if (neighbor != dst_node && topology_.GetNodeType(neighbor) == 0) {
                    continue;
                }
                pending.push(neighbor);
            }
        }
        distances_it = flowsim_distance_to_destination_cache_.emplace(
            dst_node, std::move(distances)).first;
    }

    const auto& distances = distances_it->second;
    int current_distance = distances[static_cast<size_t>(current_node)];
    if (current_distance <= 0) {
        return {};
    }

    std::vector<int> next_nodes;
    for (int neighbor : graph[current_node]) {
        if (distances[static_cast<size_t>(neighbor)] == current_distance - 1) {
            next_nodes.push_back(neighbor);
        }
    }
    std::sort(next_nodes.begin(), next_nodes.end());
    next_nodes.erase(
        std::unique(next_nodes.begin(), next_nodes.end()), next_nodes.end());
    return next_nodes;
}

// FlowSim Integration Methods
std::vector<int> RoutingFramework::GetFlowSimPath(
    const FlowKey& flow_key,
    uint64_t flow_hash) const {
    // Find source and destination nodes
    int src_node = -1, dst_node = -1;
    int node_count = topology_.GetNodeCount();
    
    for (int i = 0; i < node_count; i++) {
        if (topology_.NodeIdToIp(i) == flow_key.src_ip) {
            src_node = i;
        }
        if (topology_.NodeIdToIp(i) == flow_key.dst_ip) {
            dst_node = i;
        }
    }
    
    if (src_node == -1 || dst_node == -1) {
        return {};
    }
    
    // If source and destination are the same, return just the source
    if (src_node == dst_node) {
        return {src_node};
    }
    
    const FlowSimRoutingPolicy routing_policy = flowsim_routing_policy();
    const bool use_flow_hash =
        routing_policy != FlowSimRoutingPolicy::Legacy && flow_hash != UINT64_MAX;
    const bool ns3_per_hop = routing_policy == FlowSimRoutingPolicy::Ns3PerHop;
    const bool resilient_ecmp =
        routing_policy == FlowSimRoutingPolicy::ResilientEcmp ||
        routing_policy == FlowSimRoutingPolicy::Spray;

    if (resilient_ecmp) {
        uint64_t route_hash = use_flow_hash
            ? flow_hash
            : flowsim_candidate_hash(src_node, dst_node, 0);
        std::vector<int> path = {src_node};
        std::vector<bool> visited(static_cast<size_t>(node_count), false);
        visited[static_cast<size_t>(src_node)] = true;
        int current_node = src_node;

        while (current_node != dst_node) {
            std::vector<int> next_nodes =
                GetFlowSimEqualCostNextNodes(current_node, dst_node);
            uint64_t best_score = 0;
            int best_next_node = -1;
            for (int next_node : next_nodes) {
                if (visited[static_cast<size_t>(next_node)]) {
                    continue;
                }
                uint64_t score = flowsim_hrw_score(
                    route_hash,
                    src_node,
                    dst_node,
                    current_node,
                    next_node);
                if (best_next_node < 0 || score > best_score ||
                    (score == best_score && next_node < best_next_node)) {
                    best_score = score;
                    best_next_node = next_node;
                }
            }
            if (best_next_node < 0) {
                return FindPath(src_node, dst_node);
            }
            path.push_back(best_next_node);
            visited[static_cast<size_t>(best_next_node)] = true;
            current_node = best_next_node;
        }
        return path;
    }

    // Use the routing framework to find the actual path. With flow hashing,
    // bypass the single pre-calculated interface for this pair and choose
    // from all equal-cost next hops using the flow-specific seed.
    // First, get the next hop interface for this flow
    auto it = flow_to_path_map_.find(flow_key);
    if (it == flow_to_path_map_.end() || use_flow_hash) {
        // No pre-calculated path, use routing tables
        auto next_hops = GetPrecalculatedNextHops(src_node, dst_node);
        if (next_hops.empty()) {
            return FindPath(src_node, dst_node);
        }
        
        // Use ECMP hash to select next hop (same as NS3)
        union {
            uint8_t u8[4+4+2+2];
            uint32_t u32[3];
        } buf;
        buf.u32[0] = flow_key.src_ip;
        buf.u32[1] = flow_key.dst_ip;
        buf.u32[2] = flow_key.src_port | ((uint32_t)flow_key.dst_port << 16);

        auto select_interface = [&](int current_node,
                                    const std::vector<int>& interfaces) -> int {
            if (interfaces.empty()) {
                return -1;
            }
            uint32_t hash = EcmpHash(
                buf.u8,
                12,
                ns3_per_hop
                    ? static_cast<uint32_t>(current_node)
                    : flowsim_ecmp_hash_seed(
                          current_node, flow_key.src_ip, flow_hash, use_flow_hash));
            return interfaces[hash % interfaces.size()];
        };

        int selected_interface = select_interface(src_node, next_hops);
        
        // Get the next node from the selected interface
        int next_node = GetNextNodeFromInterface(src_node, selected_interface);
        if (next_node == -1) {
            return FindPath(src_node, dst_node);
        }
        
        // Build the complete path
        std::vector<int> path = {src_node};
        
        // Trace the path through the network
        int current_node = next_node;
        std::set<int> visited = {src_node};
        
        while (current_node != dst_node && visited.find(current_node) == visited.end()) {
            path.push_back(current_node);
            visited.insert(current_node);
            
            // Get next hop from current node to destination
            auto current_next_hops = GetPrecalculatedNextHops(current_node, dst_node);
            if (current_next_hops.empty()) {
                return FindPath(src_node, dst_node);
            }
            
            int current_interface =
                select_interface(current_node, current_next_hops);
            
            int next_current_node = GetNextNodeFromInterface(current_node, current_interface);
            if (next_current_node == -1) {
                return FindPath(src_node, dst_node);
            }
            
            current_node = next_current_node;
        }
        
        if (current_node == dst_node) {
            path.push_back(dst_node);
            return path;
        }

        return FindPath(src_node, dst_node);
    } else {
        // Use pre-calculated path
        int selected_interface = it->second;
        int next_node = GetNextNodeFromInterface(src_node, selected_interface);
        
        if (next_node == -1) {
            return FindPath(src_node, dst_node);
        }
        
        // Build path similar to above but using the pre-calculated interface
        std::vector<int> path = {src_node};
        int current_node = next_node;
        std::set<int> visited = {src_node};
        
        while (current_node != dst_node && visited.find(current_node) == visited.end()) {
            path.push_back(current_node);
            visited.insert(current_node);
            
            auto current_next_hops = GetPrecalculatedNextHops(current_node, dst_node);
            if (current_next_hops.empty()) {
                return FindPath(src_node, dst_node);
            }
            
            // Use ECMP hash for consistency
            union {
                uint8_t u8[4+4+2+2];
                uint32_t u32[3];
            } buf;
            buf.u32[0] = flow_key.src_ip;
            buf.u32[1] = flow_key.dst_ip;
            buf.u32[2] = flow_key.src_port | ((uint32_t)flow_key.dst_port << 16);
            
            uint32_t current_hash = EcmpHash(
                buf.u8,
                12,
                flowsim_ecmp_seed(current_node, flow_key.src_ip));
            uint32_t current_path_idx = current_hash % current_next_hops.size();
            int current_interface = current_next_hops[current_path_idx];
            
            int next_current_node = GetNextNodeFromInterface(current_node, current_interface);
            if (next_current_node == -1) {
                return FindPath(src_node, dst_node);
            }
            
            current_node = next_current_node;
        }
        
        if (current_node == dst_node) {
            path.push_back(dst_node);
            return path;
        }

        return FindPath(src_node, dst_node);
    }
}

const std::vector<std::vector<int>>&
RoutingFramework::GetOrBuildFlowSimCandidatePaths(
    int src_node,
    int dst_node,
    size_t max_paths) const {
    const auto key = std::make_pair(src_node, dst_node);
    auto cached = flowsim_candidate_path_cache_.find(key);
    auto cached_limit = flowsim_candidate_path_limits_.find(key);
    if (cached != flowsim_candidate_path_cache_.end() &&
        cached_limit != flowsim_candidate_path_limits_.end() &&
        cached_limit->second >= max_paths) {
        return cached->second;
    }

    std::vector<std::vector<int>> paths;
    if (max_paths == 0) {
        max_paths = 1;
    }
    paths.reserve(max_paths);

    const int node_count = topology_.GetNodeCount();
    std::vector<bool> visited(static_cast<size_t>(node_count), false);
    std::vector<int> current_path;
    current_path.reserve(static_cast<size_t>(node_count));
    current_path.push_back(src_node);
    visited[static_cast<size_t>(src_node)] = true;

    const uint64_t ordering_hash =
        flowsim_candidate_hash(src_node, dst_node, 0);
    std::function<void(int)> enumerate = [&](int current_node) {
        if (paths.size() >= max_paths) {
            return;
        }
        if (current_node == dst_node) {
            paths.push_back(current_path);
            return;
        }

        std::vector<std::pair<uint64_t, int>> ordered_next_nodes;
        std::set<int> seen_next_nodes;
        for (int next_node :
             GetFlowSimEqualCostNextNodes(current_node, dst_node)) {
            if (next_node < 0 || next_node >= node_count ||
                visited[static_cast<size_t>(next_node)] ||
                !seen_next_nodes.insert(next_node).second) {
                continue;
            }
            ordered_next_nodes.emplace_back(
                flowsim_hrw_score(
                    ordering_hash,
                    src_node,
                    dst_node,
                    current_node,
                    next_node),
                next_node);
        }

        std::sort(
            ordered_next_nodes.begin(),
            ordered_next_nodes.end(),
            [](const std::pair<uint64_t, int>& lhs,
               const std::pair<uint64_t, int>& rhs) {
                if (lhs.first != rhs.first) {
                    return lhs.first > rhs.first;
                }
                return lhs.second < rhs.second;
            });

        for (const auto& scored_next_node : ordered_next_nodes) {
            int next_node = scored_next_node.second;
            visited[static_cast<size_t>(next_node)] = true;
            current_path.push_back(next_node);
            enumerate(next_node);
            current_path.pop_back();
            visited[static_cast<size_t>(next_node)] = false;
            if (paths.size() >= max_paths) {
                break;
            }
        }
    };
    enumerate(src_node);

    if (paths.empty()) {
        std::vector<int> fallback = FindPath(src_node, dst_node);
        if (!fallback.empty()) {
            paths.push_back(std::move(fallback));
        }
    }

    flowsim_candidate_path_cache_[key] = std::move(paths);
    flowsim_candidate_path_limits_[key] = max_paths;
    return flowsim_candidate_path_cache_.find(key)->second;
}

std::vector<int> RoutingFramework::GetFlowSimPathByNodeIds(
    int src_node,
    int dst_node,
    uint64_t flow_hash) const {
    int node_count = topology_.GetNodeCount();
    if (src_node < 0 || src_node >= node_count || dst_node < 0 || dst_node >= node_count) {
        return {};
    }

    const FlowSimRoutingPolicy routing_policy = flowsim_routing_policy();
    const bool use_flow_hash =
        routing_policy != FlowSimRoutingPolicy::Legacy && flow_hash != UINT64_MAX;
    const uint64_t cache_flow_hash = use_flow_hash ? flow_hash : UINT64_MAX;
    const auto cache_key = std::make_tuple(src_node, dst_node, cache_flow_hash);
    auto cached = flowsim_node_path_cache_.find(cache_key);
    if (cached != flowsim_node_path_cache_.end()) {
        return cached->second;
    }

    // Construct FlowKey consistent with pre-calculation (includes cur_node)
    FlowKey flow_key;
    
    // Set the current hop to the source node for the first lookup
    flow_key.cur_node = static_cast<uint16_t>(src_node);

    // Use the exact helper provided by the topology parser to avoid
    // diverging IP-encoding schemes between FlowSim and NS3 pre-calculation.
    flow_key.src_ip = topology_.NodeIdToIp(src_node);
    flow_key.dst_ip = topology_.NodeIdToIp(dst_node);
    
    flow_key.protocol = 17;        // UDP (fixed to match pre-calculation)
    flow_key.src_port =
        routing_policy == FlowSimRoutingPolicy::Ns3PerHop && flow_hash != UINT64_MAX
            ? flowsim_ns3_src_port(flow_hash)
            : flowsim_ecmp_src_port();
    flow_key.dst_port = 100;
    
    // With flow hashing, construct the candidate set once per endpoint pair.
    // Do not build the selected route before checking this cache: that would
    // reintroduce the per-flow path construction cost this cache avoids.
    std::vector<int> path;
    if (routing_policy == FlowSimRoutingPolicy::Ns3PerHop && use_flow_hash) {
        // Reproduce NS3-style forwarding semantics: at every hop hash the
        // source/destination IP and port tuple with the current node as the
        // seed and select from that node's complete equal-cost next-hop set.
        path = GetFlowSimPath(flow_key, flow_hash);
    } else if (routing_policy == FlowSimRoutingPolicy::Candidate && use_flow_hash) {
        const auto& candidate_paths = GetOrBuildFlowSimCandidatePaths(
            src_node, dst_node, flowsim_ecmp_path_count());
        if (!candidate_paths.empty()) {
            path = candidate_paths[
                static_cast<size_t>(flowsim_mix64(flow_hash) % candidate_paths.size())];
        }
    } else {
        // Legacy mode keeps the original one-route-per-(src,dst) behavior.
        path = GetFlowSimPath(flow_key, flow_hash);
    }

    flowsim_node_path_cache_[cache_key] = path;
    return path;
}

std::vector<std::vector<int>> RoutingFramework::GetFlowSimPathsByNodeIds(
    int src_node,
    int dst_node,
    uint64_t flow_hash) const {
    if (flowsim_routing_policy() != FlowSimRoutingPolicy::Spray) {
        std::vector<int> path =
            GetFlowSimPathByNodeIds(src_node, dst_node, flow_hash);
        if (path.empty()) {
            return {};
        }
        return {std::move(path)};
    }

    const size_t width = flowsim_spray_width();
    const size_t pool_size = std::max(width, flowsim_ecmp_path_count());
    const auto& candidate_paths =
        GetOrBuildFlowSimCandidatePaths(src_node, dst_node, pool_size);
    if (candidate_paths.empty()) {
        return {};
    }

    uint64_t effective_hash = flow_hash != UINT64_MAX
        ? flow_hash
        : flowsim_candidate_hash(src_node, dst_node, 0);
    std::vector<std::pair<uint64_t, size_t>> ranked_paths;
    ranked_paths.reserve(candidate_paths.size());
    for (size_t index = 0; index < candidate_paths.size(); index++) {
        uint64_t score = flowsim_mix64(
            effective_hash ^ flowsim_path_identity(candidate_paths[index]));
        ranked_paths.emplace_back(score, index);
    }
    std::sort(
        ranked_paths.begin(),
        ranked_paths.end(),
        [](const std::pair<uint64_t, size_t>& lhs,
           const std::pair<uint64_t, size_t>& rhs) {
            if (lhs.first != rhs.first) {
                return lhs.first > rhs.first;
            }
            return lhs.second < rhs.second;
        });

    const size_t selected_count = std::min(width, ranked_paths.size());
    std::vector<std::vector<int>> selected_paths;
    selected_paths.reserve(selected_count);
    for (size_t index = 0; index < selected_count; index++) {
        selected_paths.push_back(candidate_paths[ranked_paths[index].second]);
    }
    return selected_paths;
}

size_t RoutingFramework::GetFlowPathCount() const {
    return flow_to_path_map_.size();
}

bool RoutingFramework::IsTopologyLoaded() const {
    return topology_.GetNodeCount() > 0;
}

bool RoutingFramework::PrecalculateFlowPathsForFlowSim(const std::string& topology_file, 
                                                      const std::string& network_config_file) {
    // Parse topology first
    if (!ParseTopology(topology_file)) {
        std::cerr << "[ROUTING] Failed to parse topology file: " << topology_file << std::endl;
        return false;
    }
    
    // Pre-calculate routing tables
    PrecalculateRoutingTables();

    // Flow-hashed FlowSim routes select from the routing tables lazily and do
    // not use the legacy one-interface-per-flow map. Skipping this exhaustive
    // static pass avoids repeating millions of route records for every
    // fault-injected topology while preserving the same next-hop tables.
    const FlowSimRoutingPolicy routing_policy = flowsim_routing_policy();
    std::cout << "[ROUTING] FlowSim routing_policy="
              << flowsim_routing_policy_name();
    if (routing_policy == FlowSimRoutingPolicy::Candidate) {
        std::cout << " ecmp_seed=" << flowsim_ecmp_seed_mode_name()
                  << " src_port=" << flowsim_ecmp_src_port()
                  << " candidate_paths=" << flowsim_ecmp_path_count();
    } else if (routing_policy == FlowSimRoutingPolicy::Ns3PerHop) {
        std::cout << " ecmp_seed=node src_port=flow_derived";
    } else if (routing_policy == FlowSimRoutingPolicy::ResilientEcmp) {
        std::cout << " selection=per_hop_hrw";
    } else if (routing_policy == FlowSimRoutingPolicy::Spray) {
        std::cout << " selection=per_hop_hrw"
                  << " spray_width=" << flowsim_spray_width()
                  << " path_pool="
                  << std::max(flowsim_spray_width(), flowsim_ecmp_path_count());
    } else {
        std::cout << " ecmp_seed=" << flowsim_ecmp_seed_mode_name()
                  << " src_port=" << flowsim_ecmp_src_port();
    }
    std::cout << std::endl;

    if (routing_policy != FlowSimRoutingPolicy::Legacy) {
        flow_to_path_map_.clear();
        std::cout << "[ROUTING] FlowSim per-flow routing: skipped static path "
                  << "precalculation; routes will be calculated lazily"
                  << std::endl;
        return true;
    }
    
    // Generate flow paths using the existing method with proper parameters
    int node_count = topology_.GetNodeCount();
    
    // Create node_id_to_ip function
    auto node_id_to_ip = [this](int node_id) -> uint32_t {
        return topology_.NodeIdToIp(node_id);
    };
    
    // Create get_node_type function
    auto get_node_type = [this](int node_id, int unused) -> int {
        return topology_.GetNodeType(node_id);
    };
    
    std::cout << "[ROUTING] FlowSim ECMP seed=" << flowsim_ecmp_seed_mode_name()
              << " src_port=" << flowsim_ecmp_src_port()
              << " flow_hash=" << (flowsim_ecmp_flow_hash_enabled() ? "on" : "off")
              << " candidate_paths=" << flowsim_ecmp_path_count()
              << std::endl;

    // Pre-calculate flow paths (same as NS3)
    auto flow_paths = PrecalculateFlowPathsWithTracing(
        node_count,
        node_id_to_ip,
        get_node_type,
        flowsim_ecmp_src_port());
    
    // Store the results in flow_to_path_map_ (same as NS3)
    flow_to_path_map_.clear();
    for (const auto& pair : flow_paths) {
        flow_to_path_map_[pair.first] = pair.second;
    }
    
    return true;
}

void RoutingFramework::ComputePairRttAndBandwidth() {
    // Implement NS3's exact pairRtt and pairBw computation logic
    int node_count = topology_.GetNodeCount();
    
    pair_rtt_.clear();
    pair_bandwidth_.clear();
    
    // For each pair of host nodes (type 0), compute RTT and bottleneck bandwidth
    for (int src = 0; src < node_count; src++) {
        if (topology_.GetNodeType(src) != 0) continue;  // Only for host nodes
        
        for (int dst = 0; dst < node_count; dst++) {
            if (topology_.GetNodeType(dst) != 0) continue;  // Only for host nodes
            
            // Use BFS to compute delay, txDelay, and bottleneck bandwidth (same as NS3)
            uint64_t delay = 0, tx_delay = 0;
            uint64_t bottleneck_bw_bps = UINT64_MAX;
            
            // Get path from src to dst using our routing tables
            std::vector<int> path = FindPath(src, dst);
            
            if (path.size() < 2) {
                // No path found - set to 0 (will cause error when accessed)
                pair_rtt_[src][dst] = 0;
                pair_bandwidth_[src][dst] = 0;
                continue;
            }
            
            // Compute delay, tx_delay, and bottleneck bandwidth along the path
            const uint32_t packet_payload_size = 1000;  // Same as NS3
            
            const auto& link_info_map = topology_.GetLinkInfo();
            for (size_t i = 0; i + 1 < path.size(); ++i) {
                int u = path[i];
                int v = path[i + 1];
                
                // Get link properties from topology
                auto u_it = link_info_map.find(u);
                if (u_it == link_info_map.end()) {
                    throw std::runtime_error("[ROUTING ERROR] No link info for source node " + std::to_string(u));
                }
                auto v_it = u_it->second.find(v);
                if (v_it == u_it->second.end()) {
                    throw std::runtime_error("[ROUTING ERROR] No link info for link " + std::to_string(u) + " -> " + std::to_string(v));
                }
                
                uint64_t link_delay_ns = v_it->second.delay;
                uint64_t link_bw_bps = v_it->second.bandwidth;
                
                delay += link_delay_ns;
                tx_delay += (packet_payload_size * 1000000000ULL * 8) / link_bw_bps;  // Same as NS3
                bottleneck_bw_bps = std::min(bottleneck_bw_bps, link_bw_bps);
            }
            
            // Compute final RTT (same as NS3: delay * 2 + txDelay)
            uint64_t rtt = delay * 2 + tx_delay;
            
            pair_rtt_[src][dst] = rtt;
            pair_bandwidth_[src][dst] = bottleneck_bw_bps;
        }
    }
}

uint64_t RoutingFramework::GetPairRtt(int src_node, int dst_node) const {
    auto src_it = pair_rtt_.find(src_node);
    if (src_it == pair_rtt_.end()) {
        throw std::runtime_error("[ROUTING ERROR] No RTT data for source node " + std::to_string(src_node));
    }
    
    auto dst_it = src_it->second.find(dst_node);
    if (dst_it == src_it->second.end()) {
        throw std::runtime_error("[ROUTING ERROR] No RTT data for path " + std::to_string(src_node) + " -> " + std::to_string(dst_node));
    }
    
    return dst_it->second;
}

uint64_t RoutingFramework::GetPairBandwidth(int src_node, int dst_node) const {
    auto src_it = pair_bandwidth_.find(src_node);
    if (src_it == pair_bandwidth_.end()) {
        throw std::runtime_error("[ROUTING ERROR] No bandwidth data for source node " + std::to_string(src_node));
    }
    
    auto dst_it = src_it->second.find(dst_node);
    if (dst_it == src_it->second.end()) {
        throw std::runtime_error("[ROUTING ERROR] No bandwidth data for path " + std::to_string(src_node) + " -> " + std::to_string(dst_node));
    }
    
    return dst_it->second;
}

} // namespace AstraSim
