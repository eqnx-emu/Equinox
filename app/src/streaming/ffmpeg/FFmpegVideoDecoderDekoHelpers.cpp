#include "FFmpegVideoDecoderPlatformHelpers.hpp"

#include "borealis.hpp"

#if defined(PLATFORM_SWITCH) && defined(BOREALIS_USE_DEKO3D)
extern "C" {
#include <libavutil/hwcontext_nvtegra.h>
}
#endif

namespace ffmpeg::decoder {

#if defined(PLATFORM_SWITCH) && defined(BOREALIS_USE_DEKO3D)
// FFmpeg starts NVDEC at its highest clock, then sets it every 20 frames to
// barely keep up with the average load, and takes a second to go back up. It
// skips that when 20 frames take much longer than `framerate` says, so an
// unreachable rate leaves the clock to adjustDeko3DDecoderClock. It is set here
// because an HEVC stream overwrites the field just before this callback.
static AVPixelFormat selectFormatWithOwnClock(AVCodecContext* decoderContext,
                                            const AVPixelFormat* formats) {
    decoderContext->framerate = {1000000, 1};
    return avcodec_default_get_format(decoderContext, formats);
}

AVHWDeviceType deko3dHardwareDeviceType() {
    return AV_HWDEVICE_TYPE_NVTEGRA;
}

int configureDeko3DDecoderContext(AVCodecContext* decoderContext, bool hw_decode_active) {
    if (!hw_decode_active) {
        brls::Logger::error("FFmpeg: Deko3D rendering requires NVTEGRA hardware decoding");
        return -1;
    }

    decoderContext->pix_fmt = AV_PIX_FMT_NVTEGRA;
    decoderContext->get_format = &selectFormatWithOwnClock;
    return 0;
}

void adjustDeko3DDecoderClock(AVCodecContext* decoderContext, DecoderClock& rule, uint64_t decodeMicroseconds) {
    if (decoderContext->hw_device_ctx == nullptr)
        return;
    auto* device = reinterpret_cast<AVHWDeviceContext*>(decoderContext->hw_device_ctx->data);
    // FFmpeg's own request, which it releases when the decoder closes.
    AVNVTegraChannel& nvdec = static_cast<AVNVTegraDeviceContext*>(device->hwctx)->nvdec_channel;
    const uint32_t wanted = rule.decoded(nvdec.clock, decodeMicroseconds);
    if (wanted != 0 && R_SUCCEEDED(mmuRequestSetAndWait(&nvdec.mmu_request, wanted, -1)))
        mmuRequestGet(&nvdec.mmu_request, &nvdec.clock);
}

bool useDeko3DZeroCopyHolder(bool hw_decode_active) {
    return hw_decode_active;
}

bool useDeko3DDirectHardwareFrames() {
    return true;
}
#endif

} // namespace ffmpeg::decoder