// Arbitrary text into the hand-written graph format.

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>

#include "router/text_import.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    std::istringstream in(std::string(reinterpret_cast<const char*>(data), size));
    try {
        static_cast<void>(router::read_text_graph(in));
    } catch (const router::GraphError&) {
    }
    return 0;
}
