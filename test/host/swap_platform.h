// The platform's side of test_profile_swap.cpp, with plain types only: JSON text to and from the compact protocol's
// values of the heater profile. It always has the full header's names, also when the sketch under test is built with
// Lite. `newer` encodes with a later version of the profile that has one more value in every enum.
#pragma once

#include <string>

enum class Part { ConfigureArgs, ConfigureResult, SetModeArgs, SetModeResult, Alarm, State };
std::string encodePart(Part part, const std::string& json, bool newer = false);
std::string decodePart(Part part, const std::string& bytes);
