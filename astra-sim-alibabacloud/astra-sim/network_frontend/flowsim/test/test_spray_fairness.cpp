#include "../FlowSim.h"
#include "../TopologyBuilder.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

namespace {

struct CompletionState {
    int calls = 0;
    uint64_t completion_time = 0;
};

void record_completion(void* arg) {
    CompletionState* state = static_cast<CompletionState*>(arg);
    state->calls++;
    state->completion_time = static_cast<uint64_t>(FlowSim::Now());
}

int fail(const std::string& message) {
    std::cerr << "FlowSim spray fairness test failed: " << message << std::endl;
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        return fail("expected <topology_file>");
    }

    auto event_queue = std::make_shared<EventQueue>();
    auto topology = construct_fat_tree_topology(argv[1]);
    auto routing = std::make_unique<AstraSim::RoutingFramework>();
    if (!routing->PrecalculateFlowPathsForFlowSim(argv[1], "")) {
        return fail("could not initialize routing");
    }

    auto spray_paths = routing->GetFlowSimPathsByNodeIds(0, 1, 101);
    auto single_paths = routing->GetFlowSimPathsByNodeIds(2, 3, 202);
    if (spray_paths.size() != 2 || single_paths.size() != 1) {
        return fail(
            "test topology did not expose the expected 2-path/1-path pair");
    }

    FlowSim::Init(event_queue, topology);
    FlowSim::SetRoutingFramework(std::move(routing));

    CompletionState spray_completion;
    CompletionState single_completion;
    constexpr uint64_t flow_size = 1000000;
    FlowSim::Send(
        0, 1, flow_size, 1, record_completion, &spray_completion, false, 101);
    FlowSim::Send(
        2, 3, flow_size, 2, record_completion, &single_completion, false, 202);
    FlowSim::Run();

    if (spray_completion.calls != 1 || single_completion.calls != 1) {
        FlowSim::Destroy();
        return fail("a logical flow callback was not invoked exactly once");
    }

    uint64_t max_completion = std::max(
        spray_completion.completion_time, single_completion.completion_time);
    uint64_t min_completion = std::min(
        spray_completion.completion_time, single_completion.completion_time);
    uint64_t completion_gap = max_completion - min_completion;
    if (completion_gap > 1000) {
        FlowSim::Destroy();
        return fail(
            "sprayed flow received more than one flow's fair share; gap_ns=" +
            std::to_string(completion_gap));
    }

    std::cout << "FlowSim spray fairness test passed; spray_ns="
              << spray_completion.completion_time
              << " single_ns=" << single_completion.completion_time
              << " gap_ns=" << completion_gap << std::endl;
    FlowSim::Destroy();
    return 0;
}
