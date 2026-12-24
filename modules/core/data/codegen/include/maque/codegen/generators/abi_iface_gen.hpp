#pragma once

#include "maque/codegen/ir.hpp"

#include <string>
#include <vector>

namespace maque::codegen {

// Generate generated/maque_ifaces.h (plugin C vtable interfaces).
std::string gen_interfaces_header(const std::vector<InterfaceDef>& interfaces);

// Generate generated/abi/<module>.h (per-module C / C++ ABI header).
std::string gen_module_abi_header(const ModuleAbiDef& mod);

} // namespace maque::codegen
