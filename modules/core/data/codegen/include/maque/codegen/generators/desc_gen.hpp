#pragma once

#include "maque/codegen/ir.hpp"

#include <string>
#include <vector>

namespace maque::codegen {

// Generate generated/maque_desc.h (C ABI reflection descriptor definitions + MQ_TID_* constants).
std::string gen_desc_header(const std::vector<const TypeDef*>& types);

// Generate generated/maque_desc.cpp (field accessors, dynamic container ops, type registry, O(1) field lookup).
std::string gen_desc_source(const std::vector<const TypeDef*>& types);

} // namespace maque::codegen
