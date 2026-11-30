// ttdb-resource-sizes [--list N] <pack.ttpf>...: CPU-only reproducer of the title's
// compressed-chunk read-planning assertion (int3 at exe+0x144ffd879, boots b1-1..3, n2, n4).
//
// A ttdb pack (magic RDS5) is a virtual address space of 4 KiB pages with a chunk table: header
// {"RDS5", u32 count, u64 virtual size (low 52 bits)}, then `count` u64 entries from offset 0x10:
// page = bits 30..51, compression = bits 26..29 (0: stored; 8: zlib), file offset = bits 0..23 *
// 256, bytes of padding in the compressed chunk = bits 52..63. Entry 0 is the stored metadata
// chunk at page 0, which starts with "ETPF" {u32, u32 records, u32}: from offset 16, `records`
// 16-byte resource records {u64 descriptor, u64 page (bits 0..20) | level info (bits 21..)},
// pages increasing. The resources' footprints are the page distances between records (the
// last one's: to the virtual size).
//
// The title sizes a resource from its descriptor with ID3D12Device::GetResourceAllocationInfo
// (type builder exe+0x1451fb7c7 -> exe+0x140343e80, device slot 25; Alignment 4096 first when its
// own estimate is at most 512 KiB), keeps the size in its resource-type table, and reads that
// many bytes from the resource's page (exe+0x1443c4850). Its read planner (exe+0x144ffd520)
// splits the read along the chunk table and stops (int3) when a compressed chunk would be read
// from a page other than its first (exe+0x144ffd868) or only in part (exe+0x144ffd879). This
// tool computes the size this layer answers (rt::resource_bound_bytes, the code d3d12_xs uses)
// for every resource record without level info and runs the planner's checks on the pack's
// chunk table. Exit: 0 no read would stop, 1 some would, 2 usage or a pack not understood.
//
// Descriptor decode, as the type builder: width = bits 0..13 + 1, height = bits 14..27 + 1,
// mips = bits 28..31 + bits 32..34, DXGI format = bits 35..41, depth or array size = bits
// 42..52 + 1; dimension TEXTURE2D (the packs checked have no 3D records: ASSUMED).
#include <rt/resource_size.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <tuple>
#include <vector>

namespace {

struct Chunk {
    uint32_t page;
    uint32_t compression;
};

struct Pack {
    std::vector<Chunk> chunks; // the table's entries, pages increasing
    std::vector<std::pair<uint64_t, uint64_t>> records;
    uint32_t end_page; // virtual size in pages
};

bool read_at(FILE* f, uint64_t offset, void* out, size_t n) {
    return fseeko(f, static_cast<off_t>(offset), SEEK_SET) == 0 && fread(out, 1, n, f) == n;
}

bool load(const char* path, Pack* p) {
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        perror(path);
        return false;
    }
    char magic[4];
    uint32_t count = 0;
    uint64_t vsize = 0;
    bool ok = read_at(f, 0, magic, 4) && memcmp(magic, "RDS5", 4) == 0 && read_at(f, 4, &count, 4) &&
              count > 1 && read_at(f, 8, &vsize, 8);
    p->end_page = static_cast<uint32_t>((vsize & ((uint64_t{1} << 52) - 1)) >> 12);
    std::vector<uint64_t> table(ok ? count : 0);
    ok = ok && read_at(f, 0x10, table.data(), table.size() * 8);
    for (size_t i = 0; ok && i < table.size(); ++i) {
        p->chunks.push_back({static_cast<uint32_t>((table[i] >> 30) & 0x3fffff),
                             static_cast<uint32_t>((table[i] >> 26) & 0xf)});
        ok = i == 0 || p->chunks[i].page > p->chunks[i - 1].page;
    }
    // Entry 0: the stored metadata chunk at page 0.
    const uint64_t meta = ok ? (table[0] & 0xffffff) << 8 : 0;
    uint32_t etpf[4] = {};
    ok = ok && p->chunks[0].page == 0 && p->chunks[0].compression == 0 && read_at(f, meta, etpf, 16) &&
         memcmp(etpf, "ETPF", 4) == 0 && etpf[2] > 0;
    std::vector<uint64_t> rec(ok ? size_t{etpf[2]} * 2 : 0);
    ok = ok && read_at(f, meta + 16, rec.data(), rec.size() * 8);
    for (size_t i = 0; ok && i < etpf[2]; ++i) {
        p->records.push_back({rec[2 * i], rec[2 * i + 1]});
        ok = (i == 0 || (rec[2 * i + 1] & 0x1fffff) > (rec[2 * i - 1] & 0x1fffff)) &&
             (rec[2 * i + 1] & 0x1fffff) < p->end_page;
    }
    fclose(f);
    if (!ok)
        fprintf(stderr, "%s: not an RDS5 pack with ETPF resource records as described\n", path);
    return ok;
}

// The size this layer answers for the title's request (small-resource request first).
uint64_t layer_size(uint32_t w, uint32_t h, uint32_t depth, uint32_t mips, uint32_t format) {
    bool unknown = false;
    rt::ResourceShape s{3, w, h, static_cast<uint16_t>(depth), static_cast<uint16_t>(mips), format, 1, true};
    uint64_t b = rt::resource_bound_bytes(s, &unknown);
    if (b > 0x80000) { // the title asks with Alignment 0 for these
        s.small = false;
        b = rt::resource_bound_bytes(s, &unknown);
    }
    return unknown ? 0 : b;
}

enum class Plan { ok, mid_chunk, partial, past_end };

// The planner's checks for a read of `bytes` from page `page` (exe+0x144ffd5eb loop).
Plan plan(const Pack& p, uint32_t page, uint64_t bytes) {
    size_t lo = 0, hi = p.chunks.size() - 1;
    while (lo < hi) { // last chunk starting at or before the page
        const size_t mid = (lo + hi + 1) / 2;
        if (p.chunks[mid].page <= page)
            lo = mid;
        else
            hi = mid - 1;
    }
    uint64_t at = uint64_t{page} << 12;
    for (size_t i = lo; bytes > 0; ++i) {
        if (i + 1 >= p.chunks.size())
            return Plan::past_end;
        const uint64_t start = uint64_t{p.chunks[i].page} << 12, span = uint64_t{p.chunks[i + 1].page} << 12;
        const uint64_t n = (span - at) < bytes ? span - at : bytes;
        if (p.chunks[i].compression != 0 && at != start)
            return Plan::mid_chunk;
        if (p.chunks[i].compression != 0 && n < span - start)
            return Plan::partial;
        at += n;
        bytes -= n;
    }
    return Plan::ok;
}

} // namespace

int main(int argc, char** argv) {
    int list = 10, first = 1;
    if (argc > 2 && strcmp(argv[1], "--list") == 0) {
        list = atoi(argv[2]);
        first = 3;
    }
    if (first >= argc) {
        fprintf(stderr, "usage: ttdb-resource-sizes [--list N] <pack.ttpf>...\n");
        return 2;
    }
    long checked = 0, equal = 0, smaller = 0, larger = 0, unknown = 0, stops = 0, listed = 0;
    std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>, long> stop_shapes;
    for (int a = first; a < argc; ++a) {
        Pack p;
        if (!load(argv[a], &p))
            return 2;
        for (size_t i = 0; i < p.records.size(); ++i) {
            const auto [q, q1] = p.records[i];
            if (q1 >> 21)
                continue; // streamed by level: sized per level, not checked here
            const uint32_t page = q1 & 0x1fffff;
            const uint32_t next = i + 1 < p.records.size() ? p.records[i + 1].second & 0x1fffff : p.end_page;
            const uint64_t footprint = uint64_t{next - page} << 12;
            const uint32_t w = (q & 0x3fff) + 1, h = ((q >> 14) & 0x3fff) + 1;
            const uint32_t mips = ((q >> 28) & 0xf) + ((q >> 32) & 7), format = (q >> 35) & 0x7f;
            const uint32_t depth = ((q >> 42) & 0x7ff) + 1;
            ++checked;
            const uint64_t size = layer_size(w, h, depth, mips, format);
            if (size == 0) {
                ++unknown;
                continue;
            }
            equal += size == footprint;
            smaller += size < footprint;
            larger += size > footprint;
            // The title reads whole pages.
            const Plan r = plan(p, page, (size + 0xfff) & ~uint64_t{0xfff});
            if (r == Plan::ok)
                continue;
            ++stops;
            ++stop_shapes[{w, h, depth, mips, format}];
            if (listed++ < list)
                printf("%s record %zu page %#x: %ux%u depth/array %u mips %u format %u: layer size %#llx, "
                       "pack footprint %#llx: %s\n",
                       argv[a], i, page, w, h, depth, mips, format, static_cast<unsigned long long>(size),
                       static_cast<unsigned long long>(footprint),
                       r == Plan::partial     ? "partial read of a compressed chunk (int3 exe+0x144ffd879)"
                       : r == Plan::mid_chunk ? "read from inside a compressed chunk (int3 exe+0x144ffd868)"
                                              : "read past the pack's end");
        }
    }
    printf("resources %ld: layer size equal to the pack footprint %ld, smaller %ld, larger %ld, "
           "unknown format %ld; reads the title's planner would stop on: %ld (%zu shapes)\n",
           checked, equal, smaller, larger, unknown, stops, stop_shapes.size());
    return stops ? 1 : 0;
}
