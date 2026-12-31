// Layout, all little-endian:
//   FileHeader | SectionEntry[section_count] | payloads
// Payloads follow the table in table order, each starting on an 8-byte boundary.
// Every byte of the file is covered by a checksum or required to be zero.

#include "router/serialization.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <system_error>
#include <type_traits>
#include <utility>

#if defined(__unix__) || defined(__APPLE__)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#define ROUTER_HAS_MMAP 1
#endif

namespace router {
namespace {

static_assert(std::endian::native == std::endian::little,
              "the graph file format assumes a little-endian machine");

constexpr std::array<char, 8> kMagic{'R', 'R', 'G', 'R', 'A', 'P', 'H', '\0'};
constexpr std::uint32_t kByteOrderTag = 0x01020304;
constexpr std::uint32_t kMaxSections = 32;
constexpr std::size_t kAlignment = 8;

struct FileHeader {
    std::array<char, 8> magic;
    std::uint32_t version;
    std::uint32_t byte_order;
    std::uint32_t section_count;
    std::uint32_t header_crc;  // of header and section table, with this field zero
    std::uint64_t file_size;
};

struct SectionEntry {
    std::uint32_t id;
    std::uint32_t element_size;
    std::uint64_t count;
    std::uint64_t offset;
    std::uint32_t crc;
    std::uint32_t reserved;
};

struct PlaceRecord {
    Coordinate at;
    std::uint32_t name_offset;
    std::uint32_t name_length;
    std::uint32_t kind;
};

static_assert(sizeof(FileHeader) == 32 && sizeof(SectionEntry) == 32);
static_assert(sizeof(PlaceRecord) == 20);
static_assert(sizeof(Arc) == 16 && sizeof(Coordinate) == 8);
static_assert(std::is_trivially_copyable_v<Arc> && std::is_trivially_copyable_v<Coordinate>);
static_assert(sizeof(Road) == 20 && sizeof(RoadIndex::Entry) == 8 && sizeof(RoadIndex::Box) == 16);

enum SectionId : std::uint32_t {
    kMetadata = 1,
    kFirstOut = 2,
    kArcs = 3,
    kCoordinates = 4,  // optional
    kPlaces = 5,       // optional, with kPlaceNames
    kPlaceNames = 6,
    kRoads = 7,  // optional, with the three sections below
    kShapePoints = 8,
    kIndexEntries = 9,
    kIndexBoxes = 10,
    // Landmark tables: one group of four per metric, at kLandmarks + 16 * metric.
    kLandmarks = 0x100,
};
enum LandmarkPart : std::uint32_t { kNodes = 0, kFrom = 1, kTo = 2, kFingerprint = 3 };

constexpr std::uint32_t landmark_section(Metric metric, LandmarkPart part) {
    return kLandmarks + 16 * static_cast<std::uint32_t>(metric) + part;
}

[[noreturn]] void fail(FormatFault fault, const std::string& what) {
    throw FormatError(fault, "graph file: " + what);
}

constexpr std::uint64_t align_up(std::uint64_t n) {
    return (n + kAlignment - 1) / kAlignment * kAlignment;
}

constexpr auto kCrcTable = [] {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int bit = 0; bit < 8; ++bit) c = (c & 1) ? 0xEDB88320U ^ (c >> 1) : c >> 1;
        table[i] = c;
    }
    return table;
}();

std::uint32_t crc_update(std::uint32_t state, std::span<const std::byte> data) noexcept {
    for (const std::byte b : data) {
        state = kCrcTable[(state ^ std::to_integer<std::uint32_t>(b)) & 0xFF] ^ (state >> 8);
    }
    return state;
}

/// CRC-32 of the header and section table, reading the header_crc field as zero.
std::uint32_t header_checksum(std::span<const std::byte> header_and_table) noexcept {
    constexpr std::size_t at = offsetof(FileHeader, header_crc);
    constexpr std::array<std::byte, sizeof(std::uint32_t)> zero{};
    std::uint32_t state = crc_update(0xFFFFFFFFU, header_and_table.first(at));
    state = crc_update(state, zero);
    state = crc_update(state, header_and_table.subspan(at + zero.size()));
    return state ^ 0xFFFFFFFFU;
}

struct Pending {
    std::uint32_t id;
    std::uint32_t element_size;
    std::span<const std::byte> bytes;
};

template <class T>
void add_section(std::vector<Pending>& out, std::uint32_t id, std::span<const T> values) {
    out.push_back({id, sizeof(T), std::as_bytes(values)});
}

std::string encode_metadata(const GraphMetadata& m) {
    for (const std::string* value : {&m.source_date, &m.build_id, &m.description}) {
        if (value->find('\n') != std::string::npos) {
            fail(FormatFault::invalid, "metadata values must be single lines");
        }
    }
    return m.source_date + '\n' + m.build_id + '\n' + m.description + '\n';
}

GraphMetadata decode_metadata(std::span<const char> bytes) {
    const std::string text(bytes.begin(), bytes.end());
    GraphMetadata m;
    std::size_t start = 0;
    for (std::string* value : {&m.source_date, &m.build_id, &m.description}) {
        const std::size_t end = text.find('\n', start);
        if (end == std::string::npos) fail(FormatFault::invalid, "metadata is incomplete");
        *value = text.substr(start, end - start);
        start = end + 1;
    }
    if (start != text.size()) fail(FormatFault::invalid, "metadata has trailing data");
    return m;
}

/// The validated sections of one file, handed out as typed arrays.
class Sections {
public:
    Sections(std::span<const std::byte> data, const std::vector<SectionEntry>& table)
        : data_(data) {
        for (const SectionEntry& s : table) {
            if (!by_id_.emplace(s.id, s).second) fail(FormatFault::invalid, "repeated section");
        }
    }

    [[nodiscard]] bool has(std::uint32_t id) const { return by_id_.contains(id); }

    /// A view of a section's array; marks it consumed.
    template <class T>
    std::span<const T> take(std::uint32_t id) {
        const auto found = by_id_.find(id);
        if (found == by_id_.end()) fail(FormatFault::invalid, "a required section is missing");
        const SectionEntry s = found->second;
        if (s.element_size != sizeof(T)) fail(FormatFault::invalid, "wrong element size");
        by_id_.erase(found);
        // Sections start on 8-byte boundaries of an aligned buffer or mapping, and
        // hold trivially copyable values written by this program.
        static_assert(std::is_trivially_copyable_v<T> && alignof(T) <= kAlignment);
        return {reinterpret_cast<const T*>(data_.data() + s.offset),
                static_cast<std::size_t>(s.count)};
    }

    [[nodiscard]] bool all_taken() const { return by_id_.empty(); }

private:
    std::span<const std::byte> data_;
    std::map<std::uint32_t, SectionEntry> by_id_;
};

}  // namespace

std::uint32_t crc32(std::span<const std::byte> data) noexcept {
    return crc_update(0xFFFFFFFFU, data) ^ 0xFFFFFFFFU;
}

std::vector<std::byte> serialize(const GraphFile& file) {
    const std::string metadata = encode_metadata(file.metadata);
    const std::uint64_t fingerprint = file.graph.fingerprint();

    std::vector<PlaceRecord> places;
    std::string names;
    for (const Place& place : file.places) {
        if (place.name.empty() || names.size() + place.name.size() > 0xFFFFFFFFU) {
            fail(FormatFault::invalid, "a place has no name, or the names are too long");
        }
        places.push_back({place.at, static_cast<std::uint32_t>(names.size()),
                          static_cast<std::uint32_t>(place.name.size()),
                          static_cast<std::uint32_t>(place.kind)});
        names += place.name;
    }

    std::vector<Pending> sections;
    add_section(sections, kMetadata, std::span<const char>(metadata));
    add_section(sections, kFirstOut, file.graph.first_out());
    add_section(sections, kArcs, file.graph.arcs());
    if (file.graph.has_coordinates()) {
        add_section(sections, kCoordinates, file.graph.coordinates());
    }

    std::array<bool, 2> seen{};
    for (const LandmarkTable& table : file.landmarks) {
        bool& used = seen[static_cast<std::size_t>(table.metric())];
        if (used) fail(FormatFault::invalid, "two landmark tables for one metric");
        used = true;
        if (table.graph_fingerprint() != fingerprint ||
            table.node_count() != file.graph.node_count()) {
            fail(FormatFault::invalid, "landmark table was built for a different graph");
        }
        add_section(sections, landmark_section(table.metric(), kNodes), table.landmarks());
        add_section(sections, landmark_section(table.metric(), kFrom), table.from_landmark());
        add_section(sections, landmark_section(table.metric(), kTo), table.to_landmark());
        add_section(sections, landmark_section(table.metric(), kFingerprint),
                    std::span<const std::uint64_t>(&fingerprint, 1));
    }

    if (!places.empty()) {
        add_section(sections, kPlaces, std::span<const PlaceRecord>(places));
        add_section(sections, kPlaceNames, std::span<const char>(names));
    }

    RoadIndex index = file.index;
    if (!file.roads.empty()) {
        if (index.empty()) index = RoadIndex::build(file.graph, file.roads);
        add_section(sections, kRoads, file.roads.roads());
        add_section(sections, kShapePoints, file.roads.points());
        add_section(sections, kIndexEntries, index.entries());
        add_section(sections, kIndexBoxes, index.boxes());
    }

    const std::size_t table_end =
        sizeof(FileHeader) + sections.size() * sizeof(SectionEntry);
    std::vector<SectionEntry> entries;
    std::uint64_t offset = align_up(table_end);
    for (const Pending& p : sections) {
        entries.push_back(
            {p.id, p.element_size, p.bytes.size() / p.element_size, offset, crc32(p.bytes), 0});
        offset = align_up(offset + p.bytes.size());
    }

    std::vector<std::byte> out(offset, std::byte{0});
    FileHeader header{kMagic, kFormatVersion, kByteOrderTag,
                      static_cast<std::uint32_t>(sections.size()), 0, offset};
    std::memcpy(out.data(), &header, sizeof header);
    std::memcpy(out.data() + sizeof header, entries.data(),
                entries.size() * sizeof(SectionEntry));
    for (std::size_t i = 0; i < sections.size(); ++i) {
        if (!sections[i].bytes.empty()) {
            std::memcpy(out.data() + entries[i].offset, sections[i].bytes.data(),
                        sections[i].bytes.size());
        }
    }
    header.header_crc = header_checksum({out.data(), table_end});
    std::memcpy(out.data(), &header, sizeof header);
    return out;
}

namespace {

/// Validates `data` and returns views into it, kept alive by `owner`.
GraphFile decode(std::span<const std::byte> data, const std::shared_ptr<const void>& owner,
                 Verify verify) {
    FileHeader header{};
    if (data.size() < kMagic.size() ||
        std::memcmp(data.data(), kMagic.data(), kMagic.size()) != 0) {
        fail(FormatFault::not_a_graph_file, "not a road graph");
    }
    if (data.size() < sizeof header) fail(FormatFault::truncated, "header is cut short");
    std::memcpy(&header, data.data(), sizeof header);
    if (header.byte_order != kByteOrderTag) {
        fail(FormatFault::unsupported_version, "wrong byte order");
    }
    if (header.version != kFormatVersion) {
        fail(FormatFault::unsupported_version,
             "format version " + std::to_string(header.version) + " is not supported");
    }
    if (header.section_count == 0 || header.section_count > kMaxSections) {
        fail(FormatFault::corrupted, "implausible section count");
    }
    const std::size_t table_end =
        sizeof header + header.section_count * sizeof(SectionEntry);
    if (data.size() < table_end) fail(FormatFault::truncated, "section table is cut short");
    if (header.header_crc != header_checksum(data.first(table_end))) {
        fail(FormatFault::corrupted, "header checksum mismatch");
    }
    if (data.size() < header.file_size) fail(FormatFault::truncated, "file is cut short");
    if (data.size() > header.file_size) fail(FormatFault::corrupted, "unexpected data at the end");

    std::vector<SectionEntry> entries(header.section_count);
    std::memcpy(entries.data(), data.data() + sizeof header,
                entries.size() * sizeof(SectionEntry));

    const auto all_zero = [&data](std::uint64_t from, std::uint64_t to) {
        return std::all_of(data.begin() + static_cast<std::ptrdiff_t>(from),
                           data.begin() + static_cast<std::ptrdiff_t>(to),
                           [](std::byte b) { return b == std::byte{0}; });
    };

    std::uint64_t end = table_end;
    for (const SectionEntry& s : entries) {
        const std::uint64_t start = align_up(end);
        if (s.offset != start || start > data.size() || s.reserved != 0) {
            fail(FormatFault::corrupted, "sections are not where the layout requires");
        }
        // Divide rather than multiply, so a huge count cannot overflow.
        if (s.element_size == 0 || s.count > (data.size() - start) / s.element_size) {
            fail(FormatFault::corrupted, "section extends past the end of the file");
        }
        if (!all_zero(end, start)) fail(FormatFault::corrupted, "non-zero padding");
        const std::uint64_t length = s.count * s.element_size;
        if (verify == Verify::full && crc32(data.subspan(start, length)) != s.crc) {
            fail(FormatFault::corrupted, "section checksum mismatch");
        }
        end = start + length;
    }
    if (align_up(end) != data.size() || !all_zero(end, data.size())) {
        fail(FormatFault::corrupted, "bad trailing bytes");
    }

    Sections sections(data, entries);
    GraphFile file;
    try {
        file.metadata = decode_metadata(sections.take<char>(kMetadata));
        const auto first_out = sections.take<ArcId>(kFirstOut);
        const auto arcs = sections.take<Arc>(kArcs);
        std::span<const Coordinate> coordinates;
        if (sections.has(kCoordinates)) coordinates = sections.take<Coordinate>(kCoordinates);
        file.graph = Graph::from_views(first_out, arcs, coordinates, owner);

        // Recomputing the fingerprint reads every arc, so the quick load trusts
        // the stored one. RoutingEngine compares it with the graph either way.
        const std::uint64_t fingerprint =
            verify == Verify::full ? file.graph.fingerprint() : 0;
        for (const Metric metric : {Metric::time, Metric::distance}) {
            if (!sections.has(landmark_section(metric, kNodes))) continue;
            const auto nodes = sections.take<NodeId>(landmark_section(metric, kNodes));
            const auto from = sections.take<std::uint32_t>(landmark_section(metric, kFrom));
            const auto to = sections.take<std::uint32_t>(landmark_section(metric, kTo));
            const auto stored =
                sections.take<std::uint64_t>(landmark_section(metric, kFingerprint));
            if (stored.size() != 1 ||
                (verify == Verify::full && stored.front() != fingerprint)) {
                fail(FormatFault::invalid, "landmarks belong to a different graph");
            }
            file.landmarks.push_back(LandmarkTable::from_views(
                metric, stored.front(), file.graph.node_count(), nodes, from, to, owner));
        }

        if (sections.has(kRoads)) {
            const auto roads = sections.take<Road>(kRoads);
            const auto points = sections.take<Coordinate>(kShapePoints);
            file.roads = RoadGeometry::from_views(file.graph, roads, points, owner);
            file.index = RoadIndex::from_views(
                file.roads, sections.take<RoadIndex::Entry>(kIndexEntries),
                sections.take<RoadIndex::Box>(kIndexBoxes), owner);
        }

        if (sections.has(kPlaces)) {
            const auto places = sections.take<PlaceRecord>(kPlaces);
            const auto names = sections.take<char>(kPlaceNames);
            for (const PlaceRecord& p : places) {
                const bool name_fits = p.name_length > 0 && p.name_offset <= names.size() &&
                                       p.name_length <= names.size() - p.name_offset;
                if (!name_fits || p.kind > static_cast<std::uint32_t>(PlaceKind::town)) {
                    fail(FormatFault::invalid, "bad place record");
                }
                file.places.push_back({std::string(names.data() + p.name_offset, p.name_length),
                                       p.at, static_cast<PlaceKind>(p.kind)});
            }
        }
    } catch (const GraphError& error) {
        fail(FormatFault::invalid, error.what());
    }
    if (!sections.all_taken()) fail(FormatFault::invalid, "unknown section");
    return file;
}

/// Bytes aligned to 8, as section views require.
std::pair<std::shared_ptr<const void>, std::byte*> aligned_buffer(std::size_t size) {
    const auto words = std::make_shared<std::vector<std::uint64_t>>(size / 8 + 1);
    return {words, reinterpret_cast<std::byte*>(words->data())};
}

}  // namespace

GraphFile deserialize(std::span<const std::byte> data, Verify verify) {
    const auto [owner, bytes] = aligned_buffer(data.size());
    if (!data.empty()) std::memcpy(bytes, data.data(), data.size());
    return decode({bytes, data.size()}, owner, verify);
}

void save_graph(const std::filesystem::path& path, const GraphFile& file) {
    const std::vector<std::byte> bytes = serialize(file);
    std::filesystem::path temporary = path;
    temporary += ".tmp";
    std::error_code ignored;
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        out.close();
        if (!out) {
            std::filesystem::remove(temporary, ignored);
            fail(FormatFault::io, "could not write " + temporary.string());
        }
    }
    std::error_code error;
    std::filesystem::rename(temporary, path, error);
    if (error) {
        std::filesystem::remove(temporary, ignored);
        fail(FormatFault::io, "could not create " + path.string() + ": " + error.message());
    }
}

#if defined(ROUTER_HAS_MMAP)

GraphFile load_graph(const std::filesystem::path& path, Verify verify) {
    const auto io_failure = [&path](const char* what) {
        const std::error_code error(errno, std::generic_category());
        fail(FormatFault::io, std::string(what) + " " + path.string() + ": " + error.message());
    };
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) io_failure("cannot open");
    struct stat status {};
    if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode)) {
        ::close(fd);
        fail(FormatFault::io, "cannot open " + path.string() + ": not a regular file");
    }
    const auto size = static_cast<std::size_t>(status.st_size);
    if (size == 0) {
        ::close(fd);
        fail(FormatFault::not_a_graph_file, path.string() + " is empty");
    }
    void* mapping = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    const int map_error = errno;
    ::close(fd);  // the mapping keeps the file alive
    if (mapping == MAP_FAILED) {
        errno = map_error;
        io_failure("cannot map");
    }
    const std::shared_ptr<const void> owner(
        mapping, [size](const void* p) { ::munmap(const_cast<void*>(p), size); });
    return decode({static_cast<const std::byte*>(mapping), size}, owner, verify);
}

#else

GraphFile load_graph(const std::filesystem::path& path, Verify verify) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error) fail(FormatFault::io, "cannot open " + path.string() + ": " + error.message());
    const auto [owner, bytes] = aligned_buffer(size);
    std::ifstream in(path, std::ios::binary);
    if (!in || !in.read(reinterpret_cast<char*>(bytes), static_cast<std::streamsize>(size))) {
        fail(FormatFault::io, "cannot read " + path.string());
    }
    return decode({bytes, static_cast<std::size_t>(size)}, owner, verify);
}

#endif

}  // namespace router
