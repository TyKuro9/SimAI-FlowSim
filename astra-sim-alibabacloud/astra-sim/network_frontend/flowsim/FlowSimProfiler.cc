#include "FlowSimProfiler.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <vector>

namespace {
constexpr size_t kStageCount =
    static_cast<size_t>(FlowSimProfileStage::Count);

std::array<uint64_t, kStageCount> totals_ns{};
std::array<uint64_t, kStageCount> calls{};
bool printed = false;

const char* StageName(FlowSimProfileStage stage) {
  switch (stage) {
    case FlowSimProfileStage::Run:
      return "FlowSim::Run";
    case FlowSimProfileStage::EventProceed:
      return "EventQueue::proceed";
    case FlowSimProfileStage::EventSchedule:
      return "EventQueue::schedule_event";
    case FlowSimProfileStage::EventCancel:
      return "EventQueue::cancel_event";
    case FlowSimProfileStage::SendTotal:
      return "FlowSim::Send total";
    case FlowSimProfileStage::RouteLookup:
      return "FlowSim route lookup";
    case FlowSimProfileStage::RouteBuild:
      return "FlowSim route build";
    case FlowSimProfileStage::TopologySendWithBatching:
      return "Topology::send_with_batching";
    case FlowSimProfileStage::ProcessBatch:
      return "Topology::process_batch_of_chunks";
    case FlowSimProfileStage::UpdateLinkStates:
      return "Topology::update_link_states";
    case FlowSimProfileStage::ScheduleCompletion:
      return "Topology::schedule_next_min_completion_set";
    case FlowSimProfileStage::AssociateLinks:
      return "Topology::associate_chunk_with_links";
    case FlowSimProfileStage::RemoveLinks:
      return "Topology::remove_chunk_from_links";
    case FlowSimProfileStage::ChunkCompletionCallback:
      return "Topology::chunk_completion_callback";
    case FlowSimProfileStage::PostBatchCompletion:
      return "Topology::post_batch_completion_callback";
    case FlowSimProfileStage::SimSend:
      return "FlowSimNetWork::sim_send";
    case FlowSimProfileStage::SimRecv:
      return "FlowSimNetWork::sim_recv";
    case FlowSimProfileStage::CompletionCallback:
      return "flowsim_completion_callback";
    case FlowSimProfileStage::NotifySender:
      return "notify_sender_sending_finished";
    case FlowSimProfileStage::NotifyReceiver:
      return "notify_receiver_packet_arrived";
    case FlowSimProfileStage::Count:
      return "Count";
  }
  return "unknown";
}
}  // namespace

namespace FlowSimProfiler {
bool Enabled() {
  static bool enabled = []() {
    const char* v = std::getenv("FLOWSIM_PROFILE");
    return v && std::strcmp(v, "0") != 0;
  }();
  return enabled;
}

void Add(FlowSimProfileStage stage, uint64_t ns) {
  if (!Enabled()) {
    return;
  }
  size_t idx = static_cast<size_t>(stage);
  if (idx >= kStageCount) {
    return;
  }
  totals_ns[idx] += ns;
  calls[idx] += 1;
}

void PrintSummary() {
  if (!Enabled()) {
    return;
  }
  if (printed) {
    return;
  }
  printed = true;

  std::vector<size_t> order;
  for (size_t i = 0; i < kStageCount; ++i) {
    if (calls[i] > 0) {
      order.push_back(i);
    }
  }
  std::sort(order.begin(), order.end(), [](size_t a, size_t b) {
    return totals_ns[a] > totals_ns[b];
  });

  std::cout << "[FLOWSIM PROFILE] stage,total_ms,calls,avg_us" << std::endl;
  for (size_t idx : order) {
    double total_ms = static_cast<double>(totals_ns[idx]) / 1.0e6;
    double avg_us =
        calls[idx] == 0 ? 0.0
                        : static_cast<double>(totals_ns[idx]) /
                              static_cast<double>(calls[idx]) / 1.0e3;
    std::cout << "[FLOWSIM PROFILE] " << StageName(static_cast<FlowSimProfileStage>(idx))
              << "," << std::fixed << std::setprecision(3) << total_ms
              << "," << calls[idx]
              << "," << std::fixed << std::setprecision(3) << avg_us
              << std::endl;
  }
}
}  // namespace FlowSimProfiler
