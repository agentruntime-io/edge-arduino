// Test helper: JSON text to and from the compact protocol's CBOR values, with plain types only, so the Lite side of
// test_api.cpp can write its expectations as JSON too.
#pragma once

#include <string>

#include "edge/EdgeProfile.h"

std::string cborFromJson(const std::string& json, const EdgeValueSpec* spec, const EdgeProfileRef* profile);
std::string jsonFromCbor(const std::string& cbor, const EdgeValueSpec* spec, const EdgeProfileRef* profile);
