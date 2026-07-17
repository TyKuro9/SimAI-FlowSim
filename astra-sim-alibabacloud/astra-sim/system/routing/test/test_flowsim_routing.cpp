#include "../include/RoutingFramework.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <set>
#include <string>
#include <vector>

using AstraSim::RoutingFramework;

namespace {

bool contains_edge(const std::vector<int>& path, int lhs, int rhs) {
    for (size_t index = 1; index < path.size(); index++) {
        if ((path[index - 1] == lhs && path[index] == rhs) ||
            (path[index - 1] == rhs && path[index] == lhs)) {
            return true;
        }
    }
    return false;
}

bool valid_path(const std::vector<int>& path, int src, int dst) {
    return path.size() >= 2 && path.front() == src && path.back() == dst;
}

std::string path_string(const std::vector<int>& path) {
    std::ostringstream output;
    for (size_t index = 0; index < path.size(); index++) {
        if (index > 0) {
            output << "->";
        }
        output << path[index];
    }
    return output.str();
}

int fail(const std::string& message) {
    std::cerr << "FlowSim routing test failed: " << message << std::endl;
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        return fail("expected <ecmp|spray> <full_topology> <failed_topology>");
    }

    const std::string mode = argv[1];
    RoutingFramework full_routing;
    RoutingFramework failed_routing;
    if (!full_routing.ParseTopology(argv[2]) ||
        !failed_routing.ParseTopology(argv[3])) {
        return fail("could not parse test topology");
    }
    full_routing.PrecalculateRoutingTables();
    failed_routing.PrecalculateRoutingTables();

    constexpr int src = 0;
    constexpr int dst = 1;
    std::set<std::vector<int>> observed_paths;
    size_t unchanged_unaffected_paths = 0;
    size_t affected_paths = 0;
    for (uint64_t flow_hash = 1; flow_hash <= 1024; flow_hash++) {
        std::vector<int> path =
            full_routing.GetFlowSimPathByNodeIds(src, dst, flow_hash);
        std::vector<int> repeated =
            full_routing.GetFlowSimPathByNodeIds(src, dst, flow_hash);
        if (!valid_path(path, src, dst) || path != repeated) {
            return fail("single-path routing is invalid or unstable");
        }
        observed_paths.insert(path);

        if (mode == "ecmp") {
            std::vector<int> failed_path =
                failed_routing.GetFlowSimPathByNodeIds(src, dst, flow_hash);
            if (!valid_path(failed_path, src, dst) || contains_edge(failed_path, 2, 4)) {
                return fail("failed topology selected the removed link");
            }
            if (contains_edge(path, 2, 4)) {
                affected_paths++;
            } else {
                if (failed_path != path) {
                    return fail(
                        "HRW remapped unaffected hash=" +
                        std::to_string(flow_hash) + " full=" +
                        path_string(path) + " failed=" +
                        path_string(failed_path));
                }
                unchanged_unaffected_paths++;
            }
        }
    }

    if (observed_paths.size() != 4) {
        std::ostringstream paths;
        for (const auto& path : observed_paths) {
            paths << " [" << path_string(path) << "]";
        }
        return fail(
            "expected all four equal-cost paths to be selected; observed=" +
            std::to_string(observed_paths.size()) + paths.str());
    }

    if (mode == "ecmp") {
        if (affected_paths == 0 || unchanged_unaffected_paths == 0) {
            return fail("resilience check did not exercise both path classes");
        }
    } else if (mode == "spray") {
        std::vector<std::vector<int>> paths =
            full_routing.GetFlowSimPathsByNodeIds(src, dst, 123456789ULL);
        std::set<std::vector<int>> unique_paths(paths.begin(), paths.end());
        if (paths.size() != 4 || unique_paths.size() != 4) {
            return fail("spray did not return four distinct paths");
        }
        for (const auto& path : paths) {
            if (!valid_path(path, src, dst)) {
                return fail("spray returned an invalid path");
            }
        }
    } else {
        return fail("unknown mode: " + mode);
    }

    std::cout << "FlowSim " << mode << " routing test passed; unique_paths="
              << observed_paths.size() << std::endl;
    return 0;
}
