#pragma once

#include <istream>

#include "router/graph.hpp"

namespace router {

/// Reads a small hand-written graph. One statement per line; '#' starts a comment.
///
///   nodes <count>                               first statement
///   coord <node> <lat> <lon>                    decimal degrees; all nodes or none
///   arc   <from> <to> <time_ms> <length_dm>     one-way
///   road  <a> <b> <time_ms> <length_dm>         two-way: two arcs sharing a road ID
///
/// Road IDs number the arc and road statements from 0. Throws GraphError with the
/// line number on bad input.
[[nodiscard]] Graph read_text_graph(std::istream& in);

}  // namespace router
