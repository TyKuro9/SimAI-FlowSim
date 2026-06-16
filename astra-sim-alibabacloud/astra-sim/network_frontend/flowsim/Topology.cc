#include "Topology.h"
#include <cassert>
#include <iostream>
#include <limits>
#include <set>
#include <cmath> // Required for std::isfinite
#include <algorithm> // Required for std::find
#include <iomanip> // Required for std::fixed and std::setprecision
#include <cstdlib>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <queue>
#include "FlowSimProfiler.h"

std::shared_ptr<EventQueue> Topology::event_queue = nullptr;

// Optional serialization overhead to mimic NS3 packetization
static inline uint64_t fs_get_payload_size_bytes() {
    // Fixed to NS3 packet_payload_size=1000 bytes for parity
    return static_cast<uint64_t>(1000);
}

static inline uint64_t fs_get_header_bytes() {
    // Fixed to NS3/M4 header size for parity
    return static_cast<uint64_t>(48);
}

static inline double fs_apply_serialization_overhead(double bytes) {
    uint64_t hdr = fs_get_header_bytes();
    uint64_t payload = fs_get_payload_size_bytes();
    if (hdr == 0 || payload == 0) {
        return bytes;
    }
    uint64_t n_pkts = (static_cast<uint64_t>(bytes) + payload - 1) / payload; // ceil(bytes/payload)
    return bytes + static_cast<double>(n_pkts) * static_cast<double>(hdr);
}

void Topology::set_event_queue(std::shared_ptr<EventQueue> event_queue) noexcept {
    assert(event_queue != nullptr);
    Topology::event_queue = std::move(event_queue);
}

Topology::Topology(int devices_count, int npus_count) noexcept 
    : npus_count(-1), devices_count(-1), dims_count(-1), 
      last_batch_time_(0), batch_timeout_event_id_(0) {
    npus_count_per_dim = {};
    this->devices_count = devices_count;
    this->npus_count = npus_count;
    for (int i = 0; i < devices_count; ++i) {
        devices.push_back(std::make_shared<Device>(i));
    }
}

int Topology::get_devices_count() const noexcept {
    assert(devices_count > 0);
    assert(npus_count > 0);
    assert(devices_count >= npus_count);
    return devices_count;
}

int Topology::get_npus_count() const noexcept {
    assert(devices_count > 0);
    assert(npus_count > 0);
    assert(devices_count >= npus_count);
    return npus_count;
}

int Topology::get_dims_count() const noexcept {
    assert(dims_count > 0);
    return dims_count;
}

std::vector<int> Topology::get_npus_count_per_dim() const noexcept {
    assert(npus_count_per_dim.size() == dims_count);
    return npus_count_per_dim;
}

std::vector<Bandwidth> Topology::get_bandwidth_per_dim() const noexcept {
    assert(bandwidth_per_dim.size() == dims_count);
    return bandwidth_per_dim;
}

void Topology::send(std::unique_ptr<Chunk> chunk) noexcept {
    assert(chunk != nullptr);

    // Store chunk ownership
    active_chunks_ptrs.push_back(std::move(chunk));
    Chunk* chunk_ptr = active_chunks_ptrs.back().get();

    // Set topology reference and start time
    chunk_ptr->set_topology(this);
    chunk_ptr->set_transmission_start_time(event_queue->get_current_time());
    
    // Add to simulation (this will calculate rates and schedule completion)
    add_chunk_to_links(chunk_ptr);
}


void Topology::connect(DeviceId src, DeviceId dest, Bandwidth bandwidth, Latency latency, bool bidirectional) noexcept {
    assert(0 <= src && src < devices_count);
    assert(0 <= dest && dest < devices_count);
    assert(bandwidth > 0);
    assert(latency >= 0);

    auto link = std::make_shared<Link>(bandwidth, latency);
    link_map[std::make_pair(src, dest)] = link;

    if (bidirectional) {
        auto reverse_link = std::make_shared<Link>(bandwidth, latency);
        link_map[std::make_pair(dest, src)] = reverse_link;
    }
}

std::shared_ptr<Device> Topology::get_device(int index) {
    return this->devices.at(index);
}

// Proven chunk-based simulation methods (from flowsim-old)

void Topology::update_link_states() {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::UpdateLinkStates);
    if (active_links.empty()) return;

    // Reset all flow rates before recalculation
    for (Chunk* chunk : active_chunks) {
        chunk->set_rate(0.0);
    }

    struct LinkState {
        double remaining_bandwidth;
        int unfixed_chunks;
        uint64_t version;
    };

    struct LinkFairShare {
        double fair_rate;
        Link* link;
        std::pair<DeviceId, DeviceId> link_key;
        uint64_t version;
    };

    struct LinkFairShareGreater {
        bool operator()(const LinkFairShare& lhs, const LinkFairShare& rhs) const {
            if (lhs.fair_rate != rhs.fair_rate) {
                return lhs.fair_rate > rhs.fair_rate;
            }
            return lhs.link_key > rhs.link_key;
        }
    };

    std::unordered_map<Link*, LinkState> link_states;
    link_states.reserve(active_links.size() * 2);
    std::priority_queue<
        LinkFairShare,
        std::vector<LinkFairShare>,
        LinkFairShareGreater>
        fair_share_heap;

    auto push_link_fair_share = [&](Link* link,
                                    const std::pair<DeviceId, DeviceId>& link_key,
                                    const LinkState& state) {
        if (state.unfixed_chunks <= 0) {
            return;
        }
        double fair_rate =
            state.remaining_bandwidth / static_cast<double>(state.unfixed_chunks);
        if (fair_rate > 0 && std::isfinite(fair_rate)) {
            fair_share_heap.push(LinkFairShare{fair_rate, link, link_key, state.version});
        }
    };

    for (const auto& link_key : active_links) {
        auto link_it = link_map.find(link_key);
        if (link_it == link_map.end() || link_it->second == nullptr ||
            link_it->second->active_chunks.empty()) {
            continue;
        }
        Link* link = link_it->second.get();
        link_states.emplace(
            link,
            LinkState{
                link->get_bandwidth(),
                static_cast<int>(link->active_chunks.size()),
                0});
        push_link_fair_share(link, link_key, link_states[link]);
    }

    const uint64_t epoch = ++rate_update_epoch_;
    size_t fixed_chunks_count = 0;
    
    // Progressive filling: iteratively fix flows on bottleneck links
    while (fixed_chunks_count < active_chunks.size()) {
        double min_fair_rate = std::numeric_limits<double>::max();
        std::pair<DeviceId, DeviceId> bottleneck_link;
        Link* bottleneck_link_ptr = nullptr;

        // Find the link with minimum fair share among unfixed flows. The heap is
        // lazy: affected links push a new version, and stale entries are skipped.
        while (!fair_share_heap.empty()) {
            LinkFairShare candidate = fair_share_heap.top();
            fair_share_heap.pop();
            auto state_it = link_states.find(candidate.link);
            if (state_it == link_states.end()) {
                continue;
            }
            const LinkState& state = state_it->second;
            if (state.version != candidate.version || state.unfixed_chunks <= 0) {
                continue;
            }
            min_fair_rate = candidate.fair_rate;
            bottleneck_link = candidate.link_key;
            bottleneck_link_ptr = candidate.link;
            break;
        }

        // Safety check - if no valid rate found, this indicates a serious bug
        if (min_fair_rate == std::numeric_limits<double>::max() || min_fair_rate <= 0) {
            std::cerr << "[FLOWSIM ERROR] No valid bottleneck rate found! Active chunks: " 
                      << active_chunks.size() << ", Fixed chunks: " << fixed_chunks_count
                      << ", Active links: " << active_links.size() << std::endl;

            // Debug: Print link states
            for (const auto& link_key : active_links) {
                auto link_it = link_map.find(link_key);
                if (link_it != link_map.end()) {
                    std::cerr << "  Link " << link_key.first << "->" << link_key.second 
                              << ": BW=" << link_it->second->get_bandwidth() 
                              << ", Active chunks=" << link_it->second->active_chunks.size() << std::endl;
                }
            }
            
            // This is a bug - should not happen in correct max-min implementation
            assert(false && "Max-min algorithm failed to find valid rates");
        }
        
        // Fix all unfixed flows on the bottleneck link to this rate
        std::vector<Chunk*> newly_fixed_chunks;
        for (Chunk* chunk : bottleneck_link_ptr->active_chunks) {
            if (!chunk->is_rate_fixed(epoch)) {
                chunk->mark_rate_fixed(epoch);
                chunk->set_rate(min_fair_rate);
                newly_fixed_chunks.push_back(chunk);
                fixed_chunks_count++;
            }
        }
        if (newly_fixed_chunks.empty()) {
            break;
        }

        for (Chunk* chunk : newly_fixed_chunks) {
            const auto& chunk_links = chunk->get_active_links();
            const auto& chunk_link_keys = chunk->get_active_link_keys();
            for (size_t i = 0; i < chunk_links.size(); i++) {
                Link* link = chunk_links[i];
                auto state_it = link_states.find(link);
                if (state_it == link_states.end() ||
                    state_it->second.unfixed_chunks <= 0) {
                    continue;
                }
                state_it->second.remaining_bandwidth -= min_fair_rate;
                state_it->second.unfixed_chunks--;
                state_it->second.version++;
                push_link_fair_share(link, chunk_link_keys[i], state_it->second);
            }
        }
    }
}

// Helper: fair share a link would provide to each still-unfixed chunk
double Topology::calculate_bottleneck_rate(const std::pair<DeviceId, DeviceId>& link,
                                           const std::set<Chunk*>& fixed_chunks) {
    double remaining_bandwidth = link_map[link]->get_bandwidth();
    int unfixed_chunks_count = 0;  // Fixed: renamed to avoid variable shadowing

    for (Chunk* chunk : link_map[link]->active_chunks) {
        if (fixed_chunks.find(chunk) == fixed_chunks.end()) {
            ++unfixed_chunks_count;  // Fixed: use the renamed variable
        } else {
            // This flow's rate is already fixed; subtract its share.
            remaining_bandwidth -= chunk->get_rate();
        }
    }

    return unfixed_chunks_count > 0 ? remaining_bandwidth / unfixed_chunks_count : std::numeric_limits<double>::max();
}

double Topology::calculate_path_latency(Chunk* chunk) {
    const auto& route = chunk->get_route();
    double total_latency = 0.0;
    
    auto it = route.begin();
    while (it != route.end()) {
        auto src_device = (*it)->get_id();
        ++it;
        if (it == route.end()) {
            break;
        }
        auto dest_device = (*it)->get_id();
        
        auto link_key = std::make_pair(src_device, dest_device);
        auto link_it = link_map.find(link_key);
        
        if (link_it != link_map.end()) {
            total_latency += link_it->second->get_latency();
        }
    }
    
    return total_latency;
}

void Topology::add_chunk_to_links(Chunk* chunk) {
    
    // Set topology reference for callback
    chunk->set_topology(this);
    
    // Add to active chunks list
    active_chunks.push_back(chunk);
    
    // Associate chunk with links
    associate_chunk_with_links(chunk);
    
    // Set initial transmission start time
    chunk->set_transmission_start_time(event_queue->get_current_time());
    
    // Apply serialization overhead once by inflating remaining size
    {
        ChunkSize rs = chunk->get_remaining_size();
        uint64_t eff = static_cast<uint64_t>(fs_apply_serialization_overhead(static_cast<double>(rs)));
        if (eff > rs) {
            chunk->set_remaining_size(eff);
        }
    }
    
    // Calculate rates for all chunks and schedule only the next minimal-completion set
    update_link_states();
    schedule_next_min_completion_set();
}

void Topology::associate_chunk_with_links(Chunk* chunk) {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::AssociateLinks);
    const auto& route = chunk->get_route();
    int hop_count = 0;
    auto it = route.begin();
    
    while (it != route.end()) {
        auto src_device = (*it)->get_id();
        ++it;
        if (it == route.end()) {
            break;
        }
        auto dest_device = (*it)->get_id();
        auto link_key = std::make_pair(src_device, dest_device);
        
        // Add chunk to link's active chunks
        auto link_it = link_map.find(link_key);
        if (link_it != link_map.end()) {
            Link* link = link_it->second.get();
            link->active_chunks.push_back(chunk);
            
            active_links.insert(link_key);
            
            // Track link for efficient removal
            chunk->add_active_link_key(link_key);
            chunk->add_active_link(link);
        }
        
        hop_count++;
    }
}

void Topology::remove_chunk_from_links(Chunk* chunk) {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::RemoveLinks);
    // Use the recorded link keys for efficient O(k) removal where k is the number of links the chunk is on
    const auto& link_keys = chunk->get_active_link_keys();
    
    for (const auto& link_key : link_keys) {
        auto link_it = link_map.find(link_key);
        if (link_it != link_map.end() && link_it->second != nullptr) {
            auto& active_chunks = link_it->second->active_chunks;
            active_chunks.remove(chunk);
            
            // If link is now empty, remove from active_links
            if (active_chunks.empty()) {
                active_links.erase(link_key);
            }
        }
    }
    
    // NOTE: Rate updates happen at batch level in post_batch_completion_callback(),
    // not per individual completion for efficiency with massive NCCL flows
}

bool Topology::activate_pending_chunks(uint64_t current_time) {
    if (pending_chunks_.empty()) {
        return false;
    }

    batch_timeout_event_id_ = 0;
    last_batch_time_ = 0;

    for (Chunk* chunk : pending_chunks_) {
        chunk->set_topology(this);
        chunk->set_transmission_start_time(current_time);

        ChunkSize rs = chunk->get_remaining_size();
        uint64_t eff = static_cast<uint64_t>(
            fs_apply_serialization_overhead(static_cast<double>(rs)));
        if (eff > rs) {
            chunk->set_remaining_size(eff);
        }

        active_chunks.push_back(chunk);
        associate_chunk_with_links(chunk);
    }

    pending_chunks_.clear();
    return true;
}

// This callback is invoked once after all chunk completions that occurred at the
// same simulated time. It updates remaining sizes, recalculates rates, and
// reschedules completion events for the still-active chunks in a single pass.
void Topology::post_batch_completion_callback(void* arg) noexcept {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::PostBatchCompletion);
    Topology* topology = static_cast<Topology*>(arg);
    topology->recalc_event_scheduled_ = false;

    const auto current_time = topology->event_queue->get_current_time();
    
    // Update remaining sizes for all active chunks and cancel existing events
    for (Chunk* active_chunk : topology->active_chunks) {
        double elapsed_time = current_time - active_chunk->get_transmission_start_time();
        double transmitted_size = elapsed_time * active_chunk->get_rate();
        active_chunk->update_remaining_size(transmitted_size);
        active_chunk->set_transmission_start_time(current_time);

        if (active_chunk->get_completion_event_id() > 0) {
            topology->event_queue->cancel_event(active_chunk->get_completion_event_id());
            active_chunk->set_completion_event_id(0);
        }
    }

    topology->activate_pending_chunks(current_time);

    // Recalculate link states only once for all active flows
    topology->update_link_states();

    // Reschedule only the next minimal-completion set
    topology->schedule_next_min_completion_set();
}

// Batching Implementation (Performance Optimization)

void Topology::process_batch_of_chunks() {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::ProcessBatch);
    if (pending_chunks_.empty()) {
        return;
    }

    const auto current_time = event_queue->get_current_time();
    activate_pending_chunks(current_time);

    if (recalc_event_scheduled_) {
        return;
    }

    // Calculate rates for all chunks
    update_link_states();

    // Schedule only the next minimal-completion set
    schedule_next_min_completion_set();
}

void Topology::batch_timeout_callback(void* arg) noexcept {
    Topology* topology = static_cast<Topology*>(arg);
    topology->process_batch_of_chunks();
}

// Schedule only the next minimal-completion set among active chunks.
void Topology::schedule_next_min_completion_set() {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::ScheduleCompletion);
    if (active_chunks.empty()) {
        return;
    }
    const auto current_time = event_queue->get_current_time();

    // Cancel any pre-existing completion events to avoid duplicates
    for (Chunk* chunk : active_chunks) {
        if (chunk->get_completion_event_id() > 0) {
            event_queue->cancel_event(chunk->get_completion_event_id());
            chunk->set_completion_event_id(0);
        }
    }

    // Find minimal completion time among all active chunks
    uint64_t min_completion_time = std::numeric_limits<uint64_t>::max();
    std::vector<Chunk*> min_chunks;

    for (Chunk* chunk : active_chunks) {
        double rate = chunk->get_rate();
        if (rate <= 0) {
            assert(false && "Invalid rate when scheduling next completion");
        }
        double remaining_size = chunk->get_remaining_size();
        double transmission_time = remaining_size / rate;
        double path_latency = calculate_path_latency(chunk);
        uint64_t completion_time = current_time + static_cast<uint64_t>(std::max(1.0, transmission_time + path_latency));

        if (completion_time < min_completion_time) {
            min_completion_time = completion_time;
            min_chunks.clear();
            min_chunks.push_back(chunk);
        } else if (completion_time == min_completion_time) {
            min_chunks.push_back(chunk);
        }
    }

    // Schedule only those chunks that complete at the minimal time
    for (Chunk* chunk : min_chunks) {
        auto* chunk_ptr = static_cast<void*>(chunk);
        int event_id = event_queue->schedule_event(min_completion_time, chunk_completion_callback, chunk_ptr);
        chunk->set_completion_event_id(event_id);
    }
}

// RESTORED: Working temporal batching that gave correct ~3μs FCT results
void Topology::send_with_batching(std::unique_ptr<Chunk> chunk) noexcept {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::TopologySendWithBatching);
    assert(chunk != nullptr);
    
    const auto current_time = event_queue->get_current_time();
    
    // Store chunk ownership
    active_chunks_ptrs.push_back(std::move(chunk));
    Chunk* chunk_ptr = active_chunks_ptrs.back().get();
    
    // Add to pending batch (temporal batching)
    pending_chunks_.push_back(chunk_ptr);

    // If no batch processing event is scheduled, start a new batching window
    if (batch_timeout_event_id_ == 0) {
        last_batch_time_ = current_time;
        uint64_t schedule_time = current_time + BATCH_TIMEOUT_NS;
        batch_timeout_event_id_ = event_queue->schedule_event(schedule_time, batch_timeout_callback, this);
    }
}

// RESTORED: Original working chunk completion callback
void Topology::chunk_completion_callback(void* arg) noexcept {
    FlowSimProfiler::ScopedTimer timer(FlowSimProfileStage::ChunkCompletionCallback);
    Chunk* chunk = static_cast<Chunk*>(arg);
    Topology* topology = chunk->get_topology();

    // Call ASTRA-Sim callback FIRST (this is critical!)
    chunk->invoke_callback();

    // Remove this chunk from the simulation
    topology->remove_chunk_from_links(chunk);
    topology->active_chunks.remove(chunk);  // Use .remove() not .erase() for std::list

    // Schedule a single post-batch completion handler to process all remaining
    // active flows only once for this event_time.
    if (!topology->recalc_event_scheduled_ && !topology->active_chunks.empty()) {
        topology->recalc_event_scheduled_ = true;
        auto* topo_ptr = static_cast<void*>(topology);
        uint64_t now = topology->event_queue->get_current_time();

        topology->event_queue->schedule_event(now, post_batch_completion_callback, topo_ptr);
    }
}
