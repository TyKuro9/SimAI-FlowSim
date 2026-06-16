#ifndef _FLOWSIM_PROFILER_H_
#define _FLOWSIM_PROFILER_H_

#include <chrono>
#include <cstdint>

enum class FlowSimProfileStage {
  Run,
  EventProceed,
  EventSchedule,
  EventCancel,
  SendTotal,
  RouteLookup,
  RouteBuild,
  TopologySendWithBatching,
  ProcessBatch,
  UpdateLinkStates,
  ScheduleCompletion,
  AssociateLinks,
  RemoveLinks,
  ChunkCompletionCallback,
  PostBatchCompletion,
  SimSend,
  SimRecv,
  CompletionCallback,
  NotifySender,
  NotifyReceiver,
  Count
};

namespace FlowSimProfiler {
bool Enabled();
void Add(FlowSimProfileStage stage, uint64_t ns);
void PrintSummary();

class ScopedTimer {
 public:
  explicit ScopedTimer(FlowSimProfileStage stage)
      : stage_(stage), enabled_(Enabled()) {
    if (enabled_) {
      start_ = std::chrono::steady_clock::now();
    }
  }

  ~ScopedTimer() {
    if (!enabled_) {
      return;
    }
    auto end = std::chrono::steady_clock::now();
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                  end - start_)
                  .count();
    Add(stage_, static_cast<uint64_t>(ns));
  }

 private:
  FlowSimProfileStage stage_;
  bool enabled_;
  std::chrono::steady_clock::time_point start_;
};
}  // namespace FlowSimProfiler

#endif  // _FLOWSIM_PROFILER_H_
