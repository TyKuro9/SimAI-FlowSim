#ifndef _CHUNK_
#define _CHUNK_

#include <memory>
#include <vector>
#include <list>
#include "Type.h"
#include "EventQueue.h"

// Forward declarations
using DeviceId = int;
class Link;

/**
 * Chunk class represents a chunk.
 * Chunk is a basic unit of transmission.
 */
class Chunk {
 public:
  /**
   * Constructor.
   *
   * @param chunk_size: size of the chunk
   * @param route: route of the chunk from its source to destination
   * @param callback: callback to be invoked when the chunk arrives destination
   * @param callback_arg: argument of the callback
   */
  Chunk(
      ChunkSize chunk_size,
      Route route,
      Callback callback,
      CallbackArg callback_arg) noexcept;

  [[nodiscard]] std::shared_ptr<Device> current_device() const noexcept;
  [[nodiscard]] std::shared_ptr<Device> next_device() const noexcept;
  void mark_arrived_next_device() noexcept;
  [[nodiscard]] bool arrived_dest() const noexcept;
  [[nodiscard]] ChunkSize get_size() const noexcept;
  [[nodiscard]] ChunkSize get_remaining_size() const noexcept;
  void set_remaining_size(ChunkSize transmitted_size) noexcept;
  void update_remaining_size(ChunkSize transmitted_size) noexcept;
  [[nodiscard]] double get_rate() const noexcept;
  void set_rate(double rate) noexcept;
  void invoke_callback() noexcept;
  void set_transmission_start_time(EventTime start_time) noexcept;
  [[nodiscard]] EventTime get_transmission_start_time() const noexcept;
  [[nodiscard]] EventId get_completion_event_id() const noexcept;
  void set_completion_event_id(EventId event_id) noexcept;
  void set_topology(Topology* topology) noexcept;
  Topology* get_topology() const noexcept;
  [[nodiscard]] const Route& get_route() const noexcept;
  [[nodiscard]] std::shared_ptr<Device> get_dest_device() const noexcept; // New method
  
  // Methods for efficient link management
  void add_active_link_key(const std::pair<DeviceId, DeviceId>& link_key) noexcept;
  void add_active_link(Link* link) noexcept;
  [[nodiscard]] const std::vector<std::pair<DeviceId, DeviceId>>& get_active_link_keys() const noexcept;
  [[nodiscard]] const std::vector<Link*>& get_active_links() const noexcept;
  [[nodiscard]] bool is_rate_fixed(uint64_t epoch) const noexcept;
  void mark_rate_fixed(uint64_t epoch) noexcept;
  void set_bottleneck(
      uint64_t epoch,
      const std::pair<DeviceId, DeviceId>& link_key,
      double rate) noexcept;
  [[nodiscard]] uint64_t get_bottleneck_epoch() const noexcept;
  [[nodiscard]] const std::pair<DeviceId, DeviceId>& get_bottleneck_link_key() const noexcept;
  [[nodiscard]] double get_bottleneck_rate() const noexcept;
  void set_pxn_generated(bool pxn_generated) noexcept;
  [[nodiscard]] bool is_pxn_generated() const noexcept;
  void set_traffic_fraction(double traffic_fraction) noexcept;
  [[nodiscard]] double get_traffic_fraction() const noexcept;
  


 private:
  ChunkSize chunk_size;
  ChunkSize remaining_size;
  Route route;
  std::vector<std::pair<DeviceId, DeviceId>> active_link_keys; // Track which links this chunk is active on
  std::vector<Link*> active_links;
  Callback callback;
  CallbackArg callback_arg;
  EventTime transmission_start_time;
  double rate;
  EventId completion_event_id_;
  Topology* topology;
  uint64_t rate_fixed_epoch_;
  uint64_t bottleneck_epoch_;
  std::pair<DeviceId, DeviceId> bottleneck_link_key_;
  double bottleneck_rate_;
  bool pxn_generated_;
  double traffic_fraction_;
};

#endif // _CHUNK_
