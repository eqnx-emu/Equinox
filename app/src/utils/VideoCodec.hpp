#pragma once

enum VideoCodec : int { H264, H265 };

// The codec saved in settings.json. Any other value, such as AV1 (2) from
// older versions, loads as HEVC.
inline VideoCodec savedVideoCodec(long long value) { return value == H264 ? H264 : H265; }
