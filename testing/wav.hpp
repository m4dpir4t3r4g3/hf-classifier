// WAV files for the tools and tests: 16-bit PCM read as mono float.
#pragma once

#include <string>
#include <vector>

namespace hfc::testing {

// 16-bit PCM, mono or stereo (the channels averaged), any rate, as floats
// in -1..1. False, with `error` set, for anything else.
bool readWav(const std::string& path, std::vector<float>& out, double& rate, std::string& error);

}  // namespace hfc::testing
