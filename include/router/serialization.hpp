#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "router/graph.hpp"
#include "router/landmarks.hpp"
#include "router/road_index.hpp"
#include "router/road_network.hpp"

namespace router {

/// Files of any other version are refused: rebuild them from their source.
inline constexpr std::uint32_t kFormatVersion = 1;

struct GraphMetadata {
    std::string source_date;  ///< date of the map extract, or empty
    std::string build_id;     ///< identifies the preprocessing run
    std::string description;
};

enum class PlaceKind : std::uint32_t { city = 0, town = 1 };

/// A named settlement, for finding coordinates by name.
struct Place {
    std::string name;
    Coordinate at;
    PlaceKind kind = PlaceKind::town;
};

/// How much to check when loading. Both levels check everything needed for
/// memory safety: the header, the layout and every index in the arrays.
enum class Verify {
    full,       ///< also every payload checksum and the landmark fingerprints
    structure,  ///< skips those; for a file already verified, to start faster
};

/// Everything one graph file holds.
struct GraphFile {
    GraphMetadata metadata;
    Graph graph;
    std::vector<LandmarkTable> landmarks;  ///< at most one per metric
    std::vector<Place> places;
    RoadGeometry roads;  ///< empty for a graph without coordinates
    RoadIndex index;     ///< built when saving if absent
};

enum class FormatFault {
    io,                   ///< could not read or write
    not_a_graph_file,     ///< wrong magic bytes
    unsupported_version,  ///< written by an incompatible program
    truncated,            ///< shorter than the header says
    corrupted,            ///< a checksum or the section layout is wrong
    invalid,              ///< checksums pass but the contents make no sense
};

class FormatError : public std::runtime_error {
public:
    FormatError(FormatFault fault, const std::string& what)
        : std::runtime_error(what), fault_(fault) {}
    [[nodiscard]] FormatFault fault() const noexcept { return fault_; }

private:
    FormatFault fault_;
};

/// CRC-32 (IEEE 802.3, as used by zip). Catches accidental damage only.
[[nodiscard]] std::uint32_t crc32(std::span<const std::byte> data) noexcept;

/// Encodes a graph file. Throws FormatError(invalid) for contents that would be
/// rejected on loading.
[[nodiscard]] std::vector<std::byte> serialize(const GraphFile& file);

/// Decodes and validates a copy of the bytes. Throws FormatError; never returns
/// partial data.
[[nodiscard]] GraphFile deserialize(std::span<const std::byte> data,
                                    Verify verify = Verify::full);

/// Writes through a temporary file, so a failed save leaves no half-written graph.
void save_graph(const std::filesystem::path& path, const GraphFile& file);

/// Loads by mapping the file read-only (on POSIX; elsewhere it is read into
/// memory). The graph and tables then use the file's pages directly. Replacing
/// the file by rename is safe; overwriting it in place while loaded is not.
[[nodiscard]] GraphFile load_graph(const std::filesystem::path& path,
                                   Verify verify = Verify::full);

}  // namespace router
