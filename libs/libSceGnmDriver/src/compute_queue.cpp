// libSceGnmDriver: asynchronous compute queues (sceGnmMapComputeQueue / sceGnmDingDong).
//
// A title gives the driver a ring buffer of PM4 packets and a word the GPU writes its read
// offset to. DingDong announces that the ring now holds packets up to an offset; the queue
// thread runs them and then publishes that offset as the new read position.

#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "capture.hpp"
#include "gpu.hpp"
#include "pm4.hpp"
#include "renderer.hpp"
#include "ps4/libSceGnmDriver.h"

namespace {

struct ComputeQueue {
    uint32_t pipe = 0, queue = 0;
    const uint32_t* ring = nullptr;
    uint32_t size_dw = 0;
    volatile uint32_t* read_ptr = nullptr;
    uint32_t submitted = 0;  // ring offset (dwords) up to which work has been handed to the thread
    std::unique_ptr<ps4::gnm::GpuQueue> worker;
};

std::mutex g_lock;
// Never destroyed: at process exit Windows ends the queue threads before static destructors
// run, and joining them then would hang. The process exit reclaims everything.
std::map<uint32_t, std::shared_ptr<ComputeQueue>>& g_queues = *new std::map<uint32_t, std::shared_ptr<ComputeQueue>>;
uint32_t g_next_id = 1;

std::shared_ptr<ComputeQueue> find(const char* fn, uint32_t id) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_queues.find(id);
    if (it == g_queues.end()) {
        throw std::invalid_argument(std::string(fn) + ": compute queue " + std::to_string(id) + " is not mapped");
    }
    return it->second;
}

}  // namespace

namespace ps4::libSceGnmDriver {

int32_t sceGnmMapComputeQueue(uint32_t pipe_id, uint32_t queue_id, void* ring_base, uint32_t ring_size_dw,
                              void* read_ptr) {
    // Error codes of this library are not in our references: bad arguments fail loudly.
    if (pipe_id >= kComputePipes || queue_id >= kQueuesPerPipe) {
        throw std::invalid_argument("sceGnmMapComputeQueue: pipe " + std::to_string(pipe_id) + " queue " +
                                    std::to_string(queue_id) + " is out of range");
    }
    if (ring_base == nullptr || read_ptr == nullptr) throw std::invalid_argument("sceGnmMapComputeQueue: null address");
    if (reinterpret_cast<uintptr_t>(ring_base) % 256 != 0 || reinterpret_cast<uintptr_t>(read_ptr) % 4 != 0) {
        throw std::invalid_argument("sceGnmMapComputeQueue: ring base must be 256-byte aligned, read pointer 4-byte");
    }
    if (ring_size_dw < 64 || (ring_size_dw & (ring_size_dw - 1)) != 0) {
        throw std::invalid_argument("sceGnmMapComputeQueue: ring size " + std::to_string(ring_size_dw) +
                                    " dwords is not a power of two >= 64");
    }
    const std::lock_guard<std::mutex> guard(g_lock);
    for (const auto& [id, q] : g_queues) {
        if (q->pipe == pipe_id && q->queue == queue_id) {
            throw std::runtime_error("sceGnmMapComputeQueue: pipe " + std::to_string(pipe_id) + " queue " +
                                     std::to_string(queue_id) + " is already mapped");
        }
    }
    auto q = std::make_shared<ComputeQueue>();
    q->pipe = pipe_id;
    q->queue = queue_id;
    q->ring = static_cast<const uint32_t*>(ring_base);
    q->size_dw = ring_size_dw;
    q->read_ptr = static_cast<volatile uint32_t*>(read_ptr);
    *q->read_ptr = 0;
    q->worker = std::make_unique<gnm::GpuQueue>("compute " + std::to_string(pipe_id) + "." + std::to_string(queue_id),
                                                gnm::pm4::kInterruptCompute0 + pipe_id);
    const uint32_t id = g_next_id++;
    g_queues.emplace(id, std::move(q));
    return static_cast<int32_t>(id);
}

void sceGnmDingDong(uint32_t queue_id, uint32_t next_offset_dw) {
    const auto q = find("sceGnmDingDong", queue_id);
    if (next_offset_dw >= q->size_dw) {
        throw std::invalid_argument("sceGnmDingDong: offset " + std::to_string(next_offset_dw) +
                                    " is outside the ring of " + std::to_string(q->size_dw) + " dwords");
    }
    // Copy the new packets now: the title may reuse ring space only after the read offset
    // passes it, which happens once they ran.
    std::vector<uint32_t> packets;
    for (uint32_t i = q->submitted; i != next_offset_dw; i = (i + 1) & (q->size_dw - 1)) packets.push_back(q->ring[i]);
    q->submitted = next_offset_dw;
    const auto ahead = std::make_shared<const std::vector<uint32_t>>(packets);
    q->worker->scout([ahead](gnm::CommandProcessor& cp) { cp.execute(ahead->data(), ahead->size()); });
    auto captured = gnm::capture::compute(q->pipe, q->queue, reinterpret_cast<uintptr_t>(q->read_ptr), packets, next_offset_dw);
    q->worker->submit([q, packets = std::move(packets), next_offset_dw, captured](gnm::CommandProcessor& cp) {
        const gnm::capture::Running running(captured, cp);  // (PS4RL_CAPTURE_FRAME)
        // The batch is recorded in one piece (Renderer::hold): between the graphics queue's
        // draws each dispatch would end the render pass open there.
        gnm::Renderer* const held = gnm::Renderer::existing();
        if (held != nullptr) held->hold();
        try {
            cp.execute(packets.data(), packets.size());
        } catch (...) {
            if (held != nullptr) held->release();
            throw;
        }
        // Submit what the packets recorded: their labels are written by the GPU once it runs.
        if (auto* r = gnm::Renderer::existing()) r->flush();
        if (held != nullptr) held->release();
        *q->read_ptr = next_offset_dw;
    });
}

int32_t sceGnmUnmapComputeQueue(uint32_t queue_id) {
    std::shared_ptr<ComputeQueue> q;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        const auto it = g_queues.find(queue_id);
        if (it == g_queues.end()) {
            throw std::invalid_argument("sceGnmUnmapComputeQueue: compute queue " + std::to_string(queue_id) +
                                        " is not mapped");
        }
        q = it->second;
        g_queues.erase(it);
    }
    q->worker->wait_idle();
    return PS4_OK;
}

void wait_gpu_idle() {
    std::vector<std::shared_ptr<ComputeQueue>> queues;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        for (const auto& [id, q] : g_queues) queues.push_back(q);
    }
    for (const auto& q : queues) q->worker->wait_idle();
    wait_graphics_idle();
}

void set_gpu_errors_fatal(bool fatal) { gnm::set_errors_fatal(fatal); }

uint64_t gpu_interrupts(uint32_t source) { return gnm::interrupts_raised(source); }

}  // namespace ps4::libSceGnmDriver

// ---- Guest entry points -------------------------------------------------------
namespace gd = ps4::libSceGnmDriver;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceGnmMapComputeQueue(uint32_t pipe_id, uint32_t queue_id, void* ring_base,
                                                   uint32_t ring_size_dw, void* read_ptr) {
    return ps4::guest_call<&gd::sceGnmMapComputeQueue>("sceGnmMapComputeQueue", pipe_id, queue_id, ring_base,
                                                       ring_size_dw, read_ptr);
}
PS4_REGISTER_NID("29oKvKXzEZo", "sceGnmMapComputeQueue", sceGnmMapComputeQueue);

PS4_API void PS4_SYSV_ABI sceGnmDingDong(uint32_t queue_id, uint32_t next_offset_dw) {
    ps4::guest_call<&gd::sceGnmDingDong>("sceGnmDingDong", queue_id, next_offset_dw);
}
PS4_REGISTER_NID("bX5IbRvECXk", "sceGnmDingDong", sceGnmDingDong);

PS4_API int32_t PS4_SYSV_ABI sceGnmUnmapComputeQueue(uint32_t queue_id) {
    return ps4::guest_call<&gd::sceGnmUnmapComputeQueue>("sceGnmUnmapComputeQueue", queue_id);
}
PS4_REGISTER_NID("ArSg-TGinhk", "sceGnmUnmapComputeQueue", sceGnmUnmapComputeQueue);

}  // extern "C"
