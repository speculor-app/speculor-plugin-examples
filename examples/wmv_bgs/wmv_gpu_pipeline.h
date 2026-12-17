#pragma once

#ifdef SPC_HAS_VULKAN

#include <gpu/vulkan_context.h>
#include <gpu/gpu_utils.h>
#include <gpu/gpu_pipeline_base.h>

#include <cstdint>
#include <vector>

namespace spc::gpu {

struct WmvPushConstants
{
    int32_t width;
    int32_t height;
    int32_t num_channels;
    float weight1;
    float weight2;
    float weight3;
    float threshold_sq;
    int32_t out_stride;  // bytes between the output's rows
    int32_t has_mask;
    int32_t blue_first;  // 1 = a BGR frame, whose first channel is blue
};

using WmvGpuTiming = GpuTiming;

class WmvGpuPipeline : public GpuPipelineBase
{
public:
    WmvGpuPipeline();
    ~WmvGpuPipeline();

    WmvGpuPipeline(const WmvGpuPipeline &) = delete;
    WmvGpuPipeline &operator=(const WmvGpuPipeline &) = delete;

    bool init(VulkanContext &ctx);
    // `pass` is the node's: buffers a resize replaces are freed once no
    // engine frame that may use them is still in flight
    bool prepare(VulkanContext &ctx, uint32_t width, uint32_t height,
                 int num_channels, SpcGpuPass *pass);

    // Engine-driven coalesced submit. Records the per-frame
    // upload + (when ready) compute + download into the supplied secondary
    // cmd buffer and returns without submitting. Handles the 2-frame
    // warmup internally: while frame_count_ < 3, only the rolling-buffer
    // upload is recorded and the dispatch is skipped. Plugin should call
    // unconditionally and use ready() afterwards to decide whether to
    // emit a real GPU output or a zero mask.
    //
    // The 3 rolling frame buffers (bufs_[0..2]) are genuine cross-frame STATE
    // and stay plugin-owned (single). What rotates per frame is the OUTPUT
    // and the transient UPLOAD STAGING, both engine-owned K-deep ring slots:
    //   in_staging — upload ring slot's host-visible staging; the plugin
    //                already memcpy'd the CPU frame in. Copied into the rolling
    //                buffer bufs_[target]. Ignored when gpu_input != NULL
    //                (a frame already on the GPU, whose rows are in_stride
    //                bytes apart).
    //   out_device — output ring slot (binding 4), its rows out_stride bytes
    //                apart. The engine copies it to the CPU when a CPU node
    //                reads the mask. Only used once ready(); on warmup frames
    //                pass NULL.
    //   mask_upload — this frame's scratch for the detect mask, which the
    //                previous frame's upload may still be reading from its
    //                own; when null, the pipeline's own staging is used.
    bool record(VulkanContext &ctx, VkCommandBuffer cmd,
                VkBuffer in_staging,
                VkBuffer out_device, uint32_t out_stride,
                const uint8_t *mask_in, int mask_stride,
                const WmvPushConstants &params,
                VkBuffer gpu_input = VK_NULL_HANDLE, uint32_t in_stride = 0,
                const SpcGpuEdgeBuffer *mask_upload = nullptr);

    VkBuffer input_buffer(int slot) const { return bufs_[slot % 3]; }

    // Byte sizes the plugin passes to the ring calls of the engine's
    // SpcGpuPass. The compute writes the output in whole words.
    VkDeviceSize input_device_size() const { return frame_bytes_; }
    VkDeviceSize output_bytes(uint32_t out_stride) const {
        return (static_cast<VkDeviceSize>(out_stride) * height_ + 3) / 4 * 4;
    }
    VkDeviceSize mask_upload_bytes() const {
        return (static_cast<VkDeviceSize>(width_) * height_ + 3) / 4 * 4;
    }
    VkDeviceSize frame_byte_size() const { return frame_bytes_; }

    void destroy(VulkanContext &ctx);

    bool initialized() const { return initialized_; }
    bool ready() const { return frame_count_ >= 3; }
    const WmvGpuTiming &last_timing() const { return timing_; }

private:
    // the rolling buffers hold a frame's rows packed tight
    void cmd_copy_frame(const StagingBuffer &staging, VkBuffer gpu_input, uint32_t in_stride, VkBuffer dst);

    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout desc_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet desc_set_ = VK_NULL_HANDLE;
    VkPipeline compute_pipeline_ = VK_NULL_HANDLE;
    VkShaderEXT compute_shader_ = VK_NULL_HANDLE;

    // 3 frame buffers (rolling, binding 0..2) + 1 mask (binding 3) + 1 output
    // (binding 4). The rolling frame buffers are genuine cross-frame STATE and
    // the mask is a within-frame side input — all stay plugin-owned (single).
    // bufs_[4] (output) is not owned here: it is the engine's K-deep OUTPUT
    // ring slot, resolved per frame through the pass. At K=1 it is a single
    // slot, as a plugin-owned buffer would be.
    static constexpr int NUM_BUFFERS = 5;
    VkBuffer bufs_[NUM_BUFFERS]{};
    VkDeviceMemory mems_[NUM_BUFFERS]{};

    // push descriptor buffer cache. Bindings 0..2 rotate among the rolling
    // buffers each frame; binding 4 (output) is the engine ring slot.
    VkBuffer push_bufs_[NUM_BUFFERS] = {};
    VkDeviceSize push_sizes_[NUM_BUFFERS] = {};
    std::vector<VkBufferCopy> row_copies_;

    // staging for the optional detect mask (host-visible, mapped), for when
    // record() is given no scratch of the engine's. The input frame upload
    // staging is an engine-owned ring slot (acquire_ringed_upload).
    StagingBuffer staging_mask_;
    StagingBuffer mask_src_;  // this frame's mask staging, a view

    uint32_t width_ = 0;
    uint32_t height_ = 0;
    int num_channels_ = 0;
    VkDeviceSize frame_bytes_ = 0;   // aligned frame size in bytes
    int frame_count_ = 0;            // frames pushed (need >= 3)
    int rolling_idx_ = 0;            // 0,1,2 cycling

    bool initialized_ = false;
    WmvGpuTiming timing_{};
};

} // namespace spc::gpu

#endif // SPC_HAS_VULKAN
