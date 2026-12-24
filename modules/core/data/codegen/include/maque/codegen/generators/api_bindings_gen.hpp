#pragma once

#include "maque/codegen/ir.hpp"

#include <string>
#include <vector>

namespace maque::codegen {

// Generate generated/maque_api.h (C++ declarations for schema api_list + manual includes).
std::string gen_api_header(const std::vector<NamespaceDef>& namespaces);

// Generate generated/maque_bind.h (script binding entry point declarations).
std::string gen_bind_header();

// Generate generated/maque_bindings.cpp (JS/Lua trampoline bindings for api_list).
Result<std::string> gen_bindings_source(const std::vector<NamespaceDef>& namespaces);

} // namespace maque::codegen
