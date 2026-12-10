#pragma once

#include "DecoderClock.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
}

namespace ffmpeg::decoder {

int configureDeko3DDecoderContext(AVCodecContext* decoderContext, bool hw_decode_active);
// After each decoded frame, on the thread that decodes.
void adjustDeko3DDecoderClock(AVCodecContext* decoderContext, DecoderClock& rule, uint64_t decodeMicroseconds);
void initializeDeko3DFrame(AVFrame* frame);
bool useDeko3DZeroCopyHolder(bool hw_decode_active);
bool useDeko3DDirectHardwareFrames();

} // namespace ffmpeg::decoder