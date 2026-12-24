#pragma once

#include "maque/codegen/ir.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace maque::codegen {

// Compute FNV-1a 32-bit ordered signature hash for mq_script_api_v1.
uint32_t guest_api_hash(const std::vector<NamespaceDef>& namespaces);

// Generate generated/maque_guest_api.h (C function pointer table + MQ_SCRIPT_API_HASH).
std::string gen_guest_api_header(const std::vector<NamespaceDef>& namespaces);

// Generate generated/maque_guest_api_gen.cpp (host aggregate initializer + static_assert + value thunks).
std::string gen_guest_api_source(const std::vector<NamespaceDef>& namespaces);

// Generate generated/maque/script.hpp (C++ guest SDK: Context proxies, Script callback base, MAQUE_SCRIPT).
std::string gen_script_sdk_header(const std::vector<NamespaceDef>& namespaces);

} // namespace maque::codegen
