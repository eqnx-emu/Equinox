#pragma once

enum VideoCodec : int { H264, H265, AV1 };

// The Switch cannot decode AV1: there a codec saved as AV1, or any value other than H.264, loads as HEVC.
inline VideoCodec switchVideoCodec(long long saved) { return saved == H264 ? H264 : H265; }
