#include "FFmpegVideoDecoderPlatformHelpers.hpp"

#include "borealis.hpp"

namespace ffmpeg::decoder {

#if defined(PLATFORM_SWITCH) && defined(BOREALIS_USE_DEKO3D)
// FFmpeg starts NVDEC at its highest clock, then lowers it every 20 frames to
// barely keep up with the average load, which makes each frame decode slower.
// It skips that when 20 frames take much longer than `framerate` says, so an
// unreachable rate keeps the highest clock until the decoder closes. It is set
// here because an HEVC stream overwrites the field just before this callback.
static AVPixelFormat selectFormatAtMaxClock(AVCodecContext* decoderContext,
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
    decoderContext->get_format = &selectFormatAtMaxClock;
    return 0;
}

bool useDeko3DZeroCopyHolder(bool hw_decode_active) {
    return hw_decode_active;
}

bool useDeko3DDirectHardwareFrames() {
    return true;
}
#endif

} // namespace ffmpeg::decoder