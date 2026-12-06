#pragma once

enum VideoCodec : int { H264, H265, AV1 };

// The Switch cannot decode AV1: there a codec saved as AV1 loads as HEVC.
inline VideoCodec switchVideoCodec(long long saved) { return saved == AV1 ? H265 : (VideoCodec)saved; }
