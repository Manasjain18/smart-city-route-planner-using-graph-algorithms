// Arbitrary bytes into the graph loader. Whatever it accepts must be safe to
// query. Payload checksums are skipped and the header checksum repaired, so the
// fuzzer reaches the validation behind them.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "router/engine.hpp"
#include "router/serialization.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace router;
    std::vector<std::byte> bytes(size);
    if (size != 0) std::memcpy(bytes.data(), data, size);
    if (size >= 32) {
        std::uint32_t sections = 0;
        std::memcpy(&sections, bytes.data() + 16, 4);
        if (sections <= 32 && 32 + std::size_t{sections} * 32 <= size) {
            std::memset(bytes.data() + 20, 0, 4);
            const std::uint32_t crc = crc32({bytes.data(), 32 + std::size_t{sections} * 32});
            std::memcpy(bytes.data() + 20, &crc, 4);
        }
    }

    try {
        const GraphFile file = deserialize(bytes, Verify::structure);
        const std::size_t n = file.graph.node_count();
        if (n == 0) return 0;
        RoutingEngine engine(file.graph, file.roads);
        for (const LandmarkTable& table : file.landmarks) {
            try {
                engine.set_landmarks(table);
            } catch (const GraphError&) {  // a stale fingerprint
            }
        }
        SearchWorkspace ws;
        const auto last = static_cast<NodeId>(n - 1);
        for (const Metric metric : {Metric::time, Metric::distance}) {
            static_cast<void>(engine.route(0, last, metric, Algorithm::dijkstra, ws));
            if (file.graph.has_coordinates()) {
                static_cast<void>(engine.route(0, last, metric, Algorithm::astar, ws));
            }
            if (engine.landmarks(metric) != nullptr) {
                static_cast<void>(engine.route(last, 0, metric, Algorithm::alt, ws));
            }
        }
        if (!file.index.empty()) {
            const auto snap = file.index.nearest(file.graph, file.roads,
                                                 file.graph.coordinates()[0], 5000);
            if (snap) {
                const Trip trip = engine.between(
                    {snap->road, snap->fraction},
                    {static_cast<RoadId>(file.roads.road_count() - 1), 0.5}, Metric::time,
                    Algorithm::astar, ws);
                if (trip.found()) static_cast<void>(engine.line(trip));
            }
        }
    } catch (const FormatError&) {
    }
    return 0;
}
