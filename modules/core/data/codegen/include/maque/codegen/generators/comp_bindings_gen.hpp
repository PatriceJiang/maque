#pragma once

#include "maque/codegen/ir.hpp"

#include <string>
#include <vector>

namespace maque::codegen {

// Generate generated/maque_component_bindings.cpp (direct C++ getter/setter tables, enums, math value ctors).
std::string gen_component_bindings_source(const std::vector<const TypeDef*>& types);

} // namespace maque::codegen
