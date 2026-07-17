/******************************************************************************
This source code is licensed under the MIT license found in the
LICENSE file in the root directory of this source tree.
*******************************************************************************/

#ifndef __ROUTINGFRAMEWORK_H__
#define __ROUTINGFRAMEWORK_H__

#include "TopologyParser.h"
#include "FlowKey.h"
#include <cstdint>
#include <vector>
#include <unordered_map>
#include <map>
#include <tuple>

namespace AstraSim {

class RoutingFramework {
public:
    RoutingFramework();
    
    bool ParseTopology(const std::string& topology_file);
    
    int GetOutInterface(int src_node, int dst_node, uint32_t src_ip, uint32_t dst_ip, 
                       uint8_t protocol, uint16_t src_port, uint16_t dst_port, uint32_t seed = 0);
    
    int GetOutInterface(const FlowKey& flow_key, uint32_t seed = 0);
    
    std::vector<int> GetNextHopInterfaces(int src_node, int dst_node);
    
    void PrecalculateRoutingTables();
    
    std::vector<int> GetPrecalculatedNextHops(int src_node, int dst_node) const;
    
    const TopologyParser& GetTopology() const { return topology_; }
    
    /**
     * Get the number of pre-calculated flow paths
     * @return Number of flow paths in the map
     */
    size_t GetFlowPathCount() const;

    /**
     * Check if topology is loaded
     * @return True if topology is loaded
     */
    bool IsTopologyLoaded() const;
    
    // Get routing table for a specific node
    const std::unordered_map<uint32_t, std::vector<int>>& GetRoutingTable(int node_id) const;
    
    // Pre-calculate flow paths with path tracing and ECMP selection (used by NS3)
    std::vector<std::pair<FlowKey, int>> PrecalculateFlowPathsWithTracing(int node_count,
                                                                          const std::function<uint32_t(int)>& node_id_to_ip,
                                                                          const std::function<int(int,int)>& get_node_type,
                                                                          uint16_t src_port = 10006,
                                                                          uint16_t dst_port = 100,
                                                                          uint8_t protocol = 0x11);
    
    /**
     * Get pre-calculated path for FlowSim (returns list of node IDs)
     * @param flow_key The flow key identifying the flow
     * @return List of node IDs representing the path from source to destination
     */
    std::vector<int> GetFlowSimPath(
        const FlowKey& flow_key,
        uint64_t flow_hash = UINT64_MAX) const;
    
    /**
     * Get pre-calculated path for FlowSim using node IDs directly
     * @param src_node Source node ID
     * @param dst_node Destination node ID
     * @return List of node IDs representing the path from source to destination
     */
    std::vector<int> GetFlowSimPathByNodeIds(
        int src_node,
        int dst_node,
        uint64_t flow_hash = UINT64_MAX) const;

    /**
     * Get one or more paths for a FlowSim transmission. Non-spray policies
     * return a single path; spray returns up to FLOWSIM_SPRAY_WIDTH distinct
     * equal-cost paths.
     */
    std::vector<std::vector<int>> GetFlowSimPathsByNodeIds(
        int src_node,
        int dst_node,
        uint64_t flow_hash = UINT64_MAX) const;
    
    /**
     * Pre-calculate flow paths for FlowSim backend
     * @param topology_file Path to topology file
     * @param network_config_file Path to network configuration file
     * @return True if successful, false otherwise
     */
    bool PrecalculateFlowPathsForFlowSim(const std::string& topology_file, 
                                        const std::string& network_config_file);
    
    /**
     * Get pre-computed RTT between two nodes (same as NS3's pairRtt)
     * @param src_node Source node ID
     * @param dst_node Destination node ID
     * @return RTT in nanoseconds, or throws if not found
     */
    uint64_t GetPairRtt(int src_node, int dst_node) const;
    
    /**
     * Get pre-computed bandwidth between two nodes (same as NS3's pairBw)
     * @param src_node Source node ID
     * @param dst_node Destination node ID
     * @return Bandwidth in bits per second, or throws if not found
     */
    uint64_t GetPairBandwidth(int src_node, int dst_node) const;

private:
    TopologyParser topology_;
    std::unordered_map<FlowKey, uint32_t, FlowKeyHash> flow_to_path_map_;
    // The legacy cache is keyed only by (src,dst). Flow-hashed routes also
    // include a flow identity so different flows can select different ECMP
    // paths without changing the route of an active flow.
    mutable std::map<std::tuple<int, int, uint64_t>, std::vector<int>>
        flowsim_node_path_cache_;
    mutable std::map<std::pair<int, int>, std::vector<std::vector<int>>>
        flowsim_candidate_path_cache_;
    mutable std::map<std::pair<int, int>, size_t>
        flowsim_candidate_path_limits_;
    mutable std::map<int, std::vector<int>>
        flowsim_distance_to_destination_cache_;
    std::map<int, std::map<int, std::vector<int>>> next_hop_tables_;
    std::map<int, std::unordered_map<uint32_t, std::vector<int>>> routing_tables_;
    uint32_t ecmp_seed_;
    
    // Pre-computed RTT and bandwidth tables (same as NS3's pairRtt and pairBw)
    std::map<int, std::map<int, uint64_t>> pair_rtt_;
    std::map<int, std::map<int, uint64_t>> pair_bandwidth_;
    
    void CalculateRouteNS3Style(int host_node);
    void BuildRoutingTablesFromNextHop();
    void ComputePairRttAndBandwidth();
    int GetInterfaceIndex(int from_node, int to_node) const;
    std::vector<int> FindPath(int src, int dst) const;
    const std::vector<std::vector<int>>& GetOrBuildFlowSimCandidatePaths(
        int src_node,
        int dst_node,
        size_t max_paths) const;
    std::vector<int> GetFlowSimEqualCostNextNodes(
        int current_node,
        int dst_node) const;
    
    // Get next node from interface index (used by NS3)
    int GetNextNodeFromInterface(int from_node, int interface) const;
    
    uint32_t EcmpHash(const uint8_t* key, size_t len, uint32_t seed) const;
};

} // namespace AstraSim

#endif // __ROUTINGFRAMEWORK_H__
