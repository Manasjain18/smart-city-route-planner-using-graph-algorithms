// Graph files and the text importer.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <random>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include "router/landmarks.hpp"
#include "router/serialization.hpp"
#include "router/synthetic.hpp"
#include "router/text_import.hpp"
#include "router/validate.hpp"

namespace router {
namespace {

GraphFile sample() {
    GridOptions options;
    options.width = 4;
    options.height = 3;
    GraphFile file;
    file.graph = make_grid_graph(options);
    file.metadata = {"2026-01-01", "test-build", "sample"};
    for (const Metric m : {Metric::time, Metric::distance}) {
        file.landmarks.push_back(
            build_landmarks(file.graph, m, select_landmarks_farthest(file.graph, m, 2)));
    }
    file.places = {{"Nagpur", {211'458'000, 790'882'000}, PlaceKind::city},
                   {"Wardha", {207'453'000, 786'022'000}, PlaceKind::town}};
    return file;
}

/// The fault deserialize reports, or nullopt if the bytes load.
std::optional<FormatFault> fault_of(std::span<const std::byte> bytes) {
    try {
        static_cast<void>(deserialize(bytes));
    } catch (const FormatError& error) {
        return error.fault();
    }
    return std::nullopt;
}

template <class T>
T read_at(const std::vector<std::byte>& bytes, std::size_t offset) {
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof value);
    return value;
}

template <class T>
void write_at(std::vector<std::byte>& bytes, std::size_t offset, T value) {
    std::memcpy(bytes.data() + offset, &value, sizeof value);
}

constexpr std::size_t kHeaderSize = 32;
constexpr std::size_t kEntrySize = 32;

/// Recomputes every checksum, to reach the validation that sits behind them.
void reseal(std::vector<std::byte>& bytes) {
    const auto sections = read_at<std::uint32_t>(bytes, 16);
    for (std::size_t i = 0; i < sections; ++i) {
        const std::size_t entry = kHeaderSize + i * kEntrySize;
        const auto size = read_at<std::uint32_t>(bytes, entry + 4);
        const auto count = read_at<std::uint64_t>(bytes, entry + 8);
        const auto offset = read_at<std::uint64_t>(bytes, entry + 16);
        write_at(bytes, entry + 24,
                 crc32(std::span<const std::byte>(bytes).subspan(offset, size * count)));
    }
    write_at<std::uint32_t>(bytes, 20, 0);
    write_at(bytes, 20,
             crc32(std::span<const std::byte>(bytes).first(kHeaderSize + sections * kEntrySize)));
}

/// Offset of the payload of the section with this ID.
std::size_t payload(const std::vector<std::byte>& bytes, std::uint32_t id) {
    const auto sections = read_at<std::uint32_t>(bytes, 16);
    for (std::size_t i = 0; i < sections; ++i) {
        const std::size_t entry = kHeaderSize + i * kEntrySize;
        if (read_at<std::uint32_t>(bytes, entry) == id) {
            return read_at<std::uint64_t>(bytes, entry + 16);
        }
    }
    ADD_FAILURE() << "no section " << id;
    return 0;
}

TEST(Crc32, MatchesThePublishedCheckValue) {
    const std::string_view text = "123456789";
    EXPECT_EQ(crc32(std::as_bytes(std::span(text))), 0xCBF43926U);
}

TEST(Serialization, RoundTripPreservesEverything) {
    const GraphFile before = sample();
    const GraphFile after = deserialize(serialize(before));
    EXPECT_EQ(after.metadata.source_date, "2026-01-01");
    EXPECT_EQ(after.metadata.build_id, "test-build");
    EXPECT_EQ(after.metadata.description, "sample");
    EXPECT_EQ(after.graph.fingerprint(), before.graph.fingerprint());
    EXPECT_TRUE(std::ranges::equal(after.graph.coordinates(), before.graph.coordinates()));
    ASSERT_EQ(after.landmarks.size(), 2U);
    for (std::size_t i = 0; i < 2; ++i) {
        EXPECT_EQ(after.landmarks[i].metric(), before.landmarks[i].metric());
        EXPECT_TRUE(std::ranges::equal(after.landmarks[i].landmarks(),
                                       before.landmarks[i].landmarks()));
        EXPECT_TRUE(std::ranges::equal(after.landmarks[i].from_landmark(),
                                       before.landmarks[i].from_landmark()));
        EXPECT_TRUE(std::ranges::equal(after.landmarks[i].to_landmark(),
                                       before.landmarks[i].to_landmark()));
    }
}

TEST(Serialization, PlacesRoundTripAndBadRecordsAreRejected) {
    const GraphFile after = deserialize(serialize(sample()));
    ASSERT_EQ(after.places.size(), 2U);
    EXPECT_EQ(after.places[0].name, "Nagpur");
    EXPECT_EQ(after.places[0].kind, PlaceKind::city);
    EXPECT_EQ(after.places[1].name, "Wardha");
    EXPECT_EQ(after.places[1].at, sample().places[1].at);

    const std::vector<std::byte> good = serialize(sample());
    for (const std::size_t field : {8U, 12U, 16U}) {  // name offset, name length, kind
        auto bytes = good;
        write_at<std::uint32_t>(bytes, payload(bytes, 5) + field, 1000);
        reseal(bytes);
        EXPECT_EQ(fault_of(bytes), FormatFault::invalid) << field;
    }
    GraphFile unnamed = sample();
    unnamed.places[0].name.clear();
    EXPECT_THROW(static_cast<void>(serialize(unnamed)), FormatError);
}

// The quick check skips checksums but must still refuse anything that could send
// a search out of bounds.
TEST(Serialization, StructureCheckStillGuardsEveryIndex) {
    const std::vector<std::byte> good = serialize(sample());
    auto bytes = good;
    write_at<std::uint32_t>(bytes, payload(bytes, 3) + 4, 12345);  // an arc's time
    EXPECT_EQ(fault_of(bytes), FormatFault::corrupted);
    EXPECT_NO_THROW(static_cast<void>(deserialize(bytes, Verify::structure)));

    for (const std::uint32_t section : {2U, 3U, 0x100U}) {  // offsets, heads, landmarks
        bytes = good;
        const std::size_t at = payload(bytes, section) + (section == 2 ? 4 : 0);
        write_at<std::uint32_t>(bytes, at, 1'000'000);
        EXPECT_THROW(static_cast<void>(deserialize(bytes, Verify::structure)), FormatError)
            << section;
    }
}

TEST(Serialization, LoadedDataOutlivesTheFileAndTheGraphFile) {
    const auto path = std::filesystem::temp_directory_path() / "router_mapped.rrg";
    save_graph(path, sample());
    Graph graph;
    std::optional<LandmarkTable> table;
    {
        const GraphFile file = load_graph(path, Verify::structure);
        graph = file.graph;
        table = file.landmarks.front();
    }
    save_graph(path, GraphFile{});  // replaced by rename: the old pages remain
    std::filesystem::remove(path);
    EXPECT_EQ(graph.fingerprint(), sample().graph.fingerprint());
    EXPECT_EQ(table->graph_fingerprint(), graph.fingerprint());
    EXPECT_TRUE(std::ranges::equal(table->from_landmark(),
                                   sample().landmarks.front().from_landmark()));
    Graph moved = std::move(graph);
    EXPECT_EQ(graph.node_count(), moved.node_count());  // NOLINT: moving copies, by design
}

TEST(Serialization, EmptyGraphRoundTrips) {
    const GraphFile after = deserialize(serialize(GraphFile{}));
    EXPECT_EQ(after.graph.node_count(), 0U);
    EXPECT_TRUE(after.landmarks.empty());
}

TEST(Serialization, EveryTruncationIsRejected) {
    const std::vector<std::byte> bytes = serialize(sample());
    for (std::size_t n = 0; n < bytes.size(); ++n) {
        // A copy of exactly n bytes, so AddressSanitizer catches any read past it.
        const std::vector<std::byte> cut(bytes.begin(),
                                         bytes.begin() + static_cast<std::ptrdiff_t>(n));
        ASSERT_TRUE(fault_of(cut).has_value()) << "accepted " << n << " bytes";
    }
}

TEST(Serialization, EverySingleByteChangeIsRejected) {
    std::vector<std::byte> bytes = serialize(sample());
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        for (const unsigned mask : {0x01U, 0x80U}) {
            bytes[i] ^= static_cast<std::byte>(mask);
            ASSERT_TRUE(fault_of(bytes).has_value()) << "accepted a change at byte " << i;
            bytes[i] ^= static_cast<std::byte>(mask);
        }
    }
    EXPECT_FALSE(fault_of(bytes).has_value());
}

// Random damage with checksums repaired: loading may succeed or fail, but must
// never crash or read out of bounds. Meaningful mainly under AddressSanitizer.
TEST(Serialization, ResealedRandomDamageNeverCrashes) {
    const std::vector<std::byte> original = serialize(sample());
    const auto sections = read_at<std::uint32_t>(original, 16);
    const std::size_t first_payload = kHeaderSize + sections * kEntrySize;
    std::mt19937 random(5);
    for (int trial = 0; trial < 3000; ++trial) {
        std::vector<std::byte> bytes = original;
        const std::size_t at = first_payload + random() % (bytes.size() - first_payload);
        bytes[at] = static_cast<std::byte>(random());
        reseal(bytes);
        static_cast<void>(fault_of(bytes));
    }
}

TEST(Serialization, ReportsWhyAFileWasRejected) {
    const std::vector<std::byte> good = serialize(sample());
    EXPECT_EQ(fault_of({}), FormatFault::not_a_graph_file);

    auto bytes = good;
    bytes[0] = std::byte{'X'};
    EXPECT_EQ(fault_of(bytes), FormatFault::not_a_graph_file);

    bytes = good;
    write_at<std::uint32_t>(bytes, 8, kFormatVersion + 1);
    reseal(bytes);
    EXPECT_EQ(fault_of(bytes), FormatFault::unsupported_version);

    bytes = good;
    bytes.resize(bytes.size() - 8);
    EXPECT_EQ(fault_of(bytes), FormatFault::truncated);

    bytes = good;
    bytes.resize(bytes.size() + 8);
    EXPECT_EQ(fault_of(bytes), FormatFault::corrupted);
}

TEST(Serialization, ValidatesContentsEvenWhenChecksumsPass) {
    const std::vector<std::byte> good = serialize(sample());

    auto bytes = good;
    write_at<std::uint32_t>(bytes, payload(bytes, 3), 1'000'000);  // arc head
    reseal(bytes);
    EXPECT_EQ(fault_of(bytes), FormatFault::invalid);

    bytes = good;
    write_at<std::uint32_t>(bytes, payload(bytes, 2) + 4, 1'000'000);  // node offset
    reseal(bytes);
    EXPECT_EQ(fault_of(bytes), FormatFault::invalid);

    bytes = good;
    write_at<std::uint32_t>(bytes, payload(bytes, 0x100), 1'000'000);  // landmark node
    reseal(bytes);
    EXPECT_EQ(fault_of(bytes), FormatFault::invalid);

    bytes = good;  // a changed weight makes the stored landmarks stale
    write_at<std::uint32_t>(bytes, payload(bytes, 3) + 4, 1);
    reseal(bytes);
    EXPECT_EQ(fault_of(bytes), FormatFault::invalid);

    bytes = good;  // a count large enough to overflow count * element_size
    write_at<std::uint64_t>(bytes, kHeaderSize + kEntrySize + 8, 0x4000'0000'0000'0001ULL);
    write_at<std::uint32_t>(bytes, 20, 0);
    write_at(bytes, 20,
             crc32(std::span<const std::byte>(bytes).first(
                 kHeaderSize + read_at<std::uint32_t>(bytes, 16) * kEntrySize)));
    EXPECT_EQ(fault_of(bytes), FormatFault::corrupted);
}

TEST(Serialization, RefusesToWriteInconsistentContents) {
    GraphFile file = sample();
    file.metadata.build_id = "two\nlines";
    EXPECT_THROW(static_cast<void>(serialize(file)), FormatError);

    file = sample();
    file.landmarks.push_back(file.landmarks.front());
    EXPECT_THROW(static_cast<void>(serialize(file)), FormatError);

    file = sample();
    file.graph = Graph::from_arcs(file.graph.node_count(), {});
    EXPECT_THROW(static_cast<void>(serialize(file)), FormatError);
}

TEST(Serialization, SavesAndLoadsThroughTheFileSystem) {
    const auto directory = std::filesystem::temp_directory_path() / "router_io_test";
    std::filesystem::create_directories(directory);
    const auto path = directory / "graph.rrg";

    save_graph(path, sample());
    save_graph(path, sample());  // replacing an existing file works
    EXPECT_EQ(load_graph(path).graph.fingerprint(), sample().graph.fingerprint());
    EXPECT_FALSE(std::filesystem::exists(directory / "graph.rrg.tmp"));

    EXPECT_THROW(static_cast<void>(load_graph(directory / "missing.rrg")), FormatError);
    EXPECT_THROW(save_graph(directory / "no_such_dir" / "g.rrg", sample()), FormatError);
    std::filesystem::remove_all(directory);
}

Graph from_text(const std::string& text) {
    std::istringstream in(text);
    return read_text_graph(in);
}

TEST(Validate, AcceptsAServableGraphAndNamesTheProblemOtherwise) {
    GraphFile good;
    good.graph = from_text("nodes 3\nroad 0 1 5 6\nroad 1 2 5 6\n");
    good.landmarks.push_back(
        build_landmarks(good.graph, Metric::time, std::vector<NodeId>{0}));
    EXPECT_EQ(validate_for_serving(good, 50), std::nullopt);

    EXPECT_EQ(validate_for_serving(GraphFile{}, 1), "the graph is empty");
    GraphFile dead_end;
    dead_end.graph = from_text("nodes 2\narc 0 1 5 6\n");
    EXPECT_EQ(validate_for_serving(dead_end, 1), "the graph is not strongly connected");
}

TEST(TextImport, ReadsRoadsArcsCommentsAndCoordinates) {
    const Graph g = from_text(
        "# comment\nnodes 2\ncoord 0 28.6 77.2\ncoord 1 -1.5 -2 # trailing\n\n"
        "road 0 1 5 6\narc 1 0 7 8\n");
    ASSERT_EQ(g.node_count(), 2U);
    ASSERT_EQ(g.arc_count(), 3U);
    EXPECT_EQ(g.arc(g.first_arc(0)), (Arc{1, 5, 6, 0}));
    EXPECT_EQ(g.arc(g.first_arc(1)), (Arc{0, 5, 6, 0}));
    EXPECT_EQ(g.arc(g.first_arc(1) + 1), (Arc{0, 7, 8, 1}));
    EXPECT_EQ(g.coordinates()[0], (Coordinate{286'000'000, 772'000'000}));
    EXPECT_EQ(g.coordinates()[1], (Coordinate{-15'000'000, -20'000'000}));
}

TEST(TextImport, RejectsBadInputWithTheLineNumber) {
    const std::vector<std::string> bad{
        "",
        "arc 0 1 1 1\n",
        "nodes 2\nnodes 2\n",
        "nodes 99999999999\n",
        "nodes 2000000000\n",
        "nodes 2\narc 0 2 1 1\n",
        "nodes 2\narc 0 1 -1 1\n",
        "nodes 2\narc 0 1 1.5 1\n",
        "nodes 2\narc 0 1 1\n",
        "nodes 2\nstreet 0 1 1 1\n",
        "nodes 2\ncoord 0 91 0\ncoord 1 0 0\n",
        "nodes 2\ncoord 0 nan 0\ncoord 1 0 0\n",
        "nodes 2\ncoord 0 0 0\n",
        "nodes 2\ncoord 0 0 0\ncoord 0 1 1\n",
    };
    for (const std::string& text : bad) {
        EXPECT_THROW(from_text(text), GraphError) << text;
    }
    try {
        static_cast<void>(from_text("nodes 2\n\narc 0 9 1 1\n"));
        FAIL();
    } catch (const GraphError& error) {
        EXPECT_NE(std::string(error.what()).find("line 3"), std::string::npos) << error.what();
    }
}

}  // namespace
}  // namespace router
