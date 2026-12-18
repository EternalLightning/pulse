// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <vector>

namespace pulse::bench {

// One second of mono PCM at 8000 Hz, 16 bits per sample.
inline std::vector<unsigned char> PcmFixture() {
    std::vector<unsigned char> wav{
        'R','I','F','F', 0xa4,0x3e,0,0, 'W','A','V','E', 'f','m','t',' ',
        16,0,0,0, 1,0, 1,0, 0x40,0x1f,0,0, 0x80,0x3e,0,0, 2,0, 16,0,
        'd','a','t','a', 0x80,0x3e,0,0};
    wav.resize(44 + 16000);
    return wav;
}

} // namespace pulse::bench
