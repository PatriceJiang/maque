#pragma once

#include "maque/codegen/ir.hpp"

#include <string>
#include <vector>

namespace maque::codegen {

// Generate generated/maque_control.h (control-plane handler declarations).
std::string gen_control_header(const std::vector<NamespaceDef>& namespaces);

// Generate generated/maque_control_gen.cpp (registration table, mutating allowlist, typed MCP JSON).
std::string gen_control_source(const std::vector<NamespaceDef>& namespaces);

// Generate generated/maque_events.h (mq_event_kind enum + event routing declarations).
std::string gen_events_header(const std::vector<NamespaceDef>& namespaces);

// Generate generated/maque_events_gen.cpp (event table, input->event switch, exact dispatch).
Result<std::string> gen_events_source(const std::vector<NamespaceDef>& namespaces);

} // namespace maque::codegen
