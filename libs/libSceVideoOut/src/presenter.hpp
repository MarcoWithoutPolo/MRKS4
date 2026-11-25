#pragma once
// Presenter: the host window a relinked title's video output appears in, drawn with Vulkan.
//
// One thread owns the window, its message loop and every Vulkan object. present() hands it a
// frame (RGBA8 sRGB pixels, or none for black); the thread copies the frame into a Vulkan image
// and scales it into the window's swapchain. The Vulkan driver is loaded at run time, so the
// build needs only the Khronos headers. Closing the window ends the process (the user quit).
//
// Internal to libSceVideoOut; Vulkan types do not leak out of presenter.cpp.

#include <cstdint>
#include <memory>
#include <string>

namespace ps4::videoout {

class Presenter {
public:
    /// Opens the window and brings up Vulkan; throws std::runtime_error with the reason if the
    /// host has no usable Vulkan driver or window. `width`/`height` is the window's client size.
    static std::unique_ptr<Presenter> create(uint32_t width, uint32_t height, const std::string& title);
    ~Presenter();
    Presenter(const Presenter&) = delete;
    Presenter& operator=(const Presenter&) = delete;

    /// Queues a frame: `pixels` = rows of `pitch` pixels (4 bytes each, R,G,B,A sRGB), or nullptr
    /// for a black frame. Copies the pixels before returning.
    void present(const void* pixels, uint32_t width, uint32_t height, uint32_t pitch);
    /// Blocks until every queued frame is on screen; returns the number presented so far.
    uint64_t wait_idle();
    /// Name of the Vulkan device in use (diagnostics).
    std::string device_name() const;

    struct Impl;

private:
    explicit Presenter(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace ps4::videoout
