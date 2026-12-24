#pragma once

#include "maque/codegen/ir.hpp"

#include <string>
#include <vector>

namespace maque::codegen {

// Generate generated/maque_types.h (C++ POD structs, enum classes, aliases, static_asserts, type_id_v/type_of).
std::string gen_types_header(const std::vector<NamespaceDef>& namespaces);

} // namespace maque::codegen
