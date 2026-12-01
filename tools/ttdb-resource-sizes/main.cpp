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
// chunk table.
//
// Level layout (second check): for a texture streamed by level the title builds its level table
// from XG GetResourceTiling (exe+0x1403441f0, computer slot 10): per mip of slice 0 the start tile
// and size in tiles; the packed mips keep start tile 0 (the table is zeroed and only their tile
// count is stored). The streamer (exe+0x1443c4850) then reads level L of slice s from pack page
// base + (start(L) * slices + s * tiles(L)) * 16, tiles(L) * 64 KiB (offset exe+0x144ed31e0,
// loop exe+0x1443c4af2): the pack is stored level by level in the order of the start tiles. The
// levels: the descriptor's streamed mips (bits 32..34: mips 0 .. n-1) one by one, and all other
// mips (bits 28..31, the packed ones included) as one base level from tile 0 (2048x2048 BC7 with
// 3 streamed mips: chunks of 2, 4, 16 and 64 tiles: packed mips + mip 3, mip 2, mip 1, mip 0). Boot
// 20261130T160144Z-v1 stopped on ttdb_graphics record 381 (512x512x32 BC7, 10 mips) reading mip 1
// at start tile 4 (0x800 pages in: inside mip 0's chunks) where the pack has the packed mips,
// then mip 1, then mip 0. Checked for every texture whose footprint is a whole number of 64 KiB
// tiles and that has more than one level or slice, with this layer's rt::resource_tiling.
// Exit: 0 no read would stop, 1 some would, 2 usage or a pack not understood.
//
// Descriptor decode, as the type builder: width = bits 0..13 + 1, height = bits 14..27 + 1,
// mips = bits 28..31 + bits 32..34, DXGI format = bits 35..41, depth or array size = bits
// 42..52 + 1, type = bits 54..55: 0 a 2D texture (always one slice in the packs), 2 a 2D array
// (127 of the 131 records), 1 a 3D texture (TEXTURE3D; 3 records, all LUT-shaped: 32x32x32 and
// 32x64x32 RGBA16F, 256x32x8 R16_FLOAT, whose pack data is 1 KiB of texels and 1 KiB of zeros in
// every 4 KiB, the empty half of a 16-deep 4 KiB 3D block). 3 is not seen. INFERRED from the
// packs, not from the type builder's code.
#include <rt/resource_size.hpp>
#include <rt/texture_tiling.hpp>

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

// D3D12_RESOURCE_DESC.Layout, where this layer's ResourceShape has it (vulkan b78d32c on).
template <class Shape>
void set_layout(Shape& s, uint32_t layout) {
    if constexpr (requires { s.layout; })
        s.layout = layout;
}

// The size this layer answers for the title's request. 2D: the small-resource request first
// (the title asks with Alignment 4096 when its own estimate is at most 512 KiB, exe+0x14034410a;
// approximated here by this layer's answer). 3D (type 1): the title writes layout 0x105 and asks
// with Alignment 0 (boot t1-tiling GetResourceAllocationInfo #315; Vulkan, RAI-12).
uint64_t layer_size(uint32_t dimension, uint32_t w, uint32_t h, uint32_t depth, uint32_t mips,
                    uint32_t format) {
    bool unknown = false;
    const bool lut = dimension == 4;
    rt::ResourceShape s{dimension, w, h, static_cast<uint16_t>(depth), static_cast<uint16_t>(mips), format, 1, !lut};
    set_layout(s, lut ? 0x105u : 0u);
    uint64_t b = rt::resource_bound_bytes(s, &unknown);
    if (b > 0x80000) { // the title asks with Alignment 0 for these
        s.small = false;
        b = rt::resource_bound_bytes(s, &unknown);
    }
    return unknown ? 0 : b;
}

enum class Plan { ok, mid_chunk, partial, past_end, undescribed };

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

// The level reads of the title's streamer for one texture (see the header); a stop or Plan::ok.
Plan plan_levels(const Pack& p, uint32_t page, uint64_t footprint, const rt::TextureShape& t, uint32_t streamed,
                 bool* checked) {
    *checked = false;
    rt::ResourceTiling r{};
    // The title reads the levels our tiling describes whether or not its tile count matches the
    // pack: a mismatch is simulated, not skipped (skipping hid story000 ttdb_vfx record 14, 2048x1024
    // BC7: 43 tiles against a 44-tile footprint, the base level read as 1 tile of a 2-tile zlib
    // chunk: boot t12-xglayout's int3).
    if (footprint % rt::kTileBytes != 0 || !rt::resource_tiling(t, &r))
        return Plan::ok;
    if (streamed == 0)
        return Plan::ok; // read whole (the size check)
    // More streamed levels than standard mips: the title still reads them from our tiling (it read
    // ttdb_peds_3_3 record 3616, one packed mip, as 1 tile of an 8-tile chunk, boot t14-feature),
    // in a way not modelled here: a failure, not a skip.
    if (streamed > r.standard_mips)
        return Plan::undescribed;
    if (streamed >= r.mips)
        return Plan::ok; // every mip streamed: read whole (the size check)
    struct Level {
        uint32_t start, tiles;
    } levels[17];
    uint32_t n = 0, base_end = 0;
    for (uint32_t m = 0; m < streamed; ++m) {
        rt::SubresourceTiling st{};
        if (!rt::subresource_tiling(t, r, m, &st))
            return Plan::ok;
        levels[n++] = {st.start_tile, st.width_in_tiles * st.height_in_tiles * st.depth_in_tiles};
        if (m == streamed - 1)
            base_end = st.start_tile;
    }
    // The base level: from tile 0 (the title keeps the packed mips' start tile 0) to the smallest
    // streamed mip. With mip 0 first this is not where those mips are; the reads then stop.
    levels[n++] = {0, base_end == 0 ? r.tiles_per_slice - (levels[0].start + levels[0].tiles) : base_end};
    *checked = true;
    for (uint32_t l = 0; l < n; ++l)
        for (uint32_t s = 0; s < r.slices; ++s) {
            const uint64_t tile = uint64_t{levels[l].start} * r.slices + uint64_t{s} * levels[l].tiles;
            const Plan q = plan(p, static_cast<uint32_t>(page + tile * 16), uint64_t{levels[l].tiles} * rt::kTileBytes);
            if (q != Plan::ok)
                return q;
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
    long layout_checked = 0, layout_stops = 0;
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
            const uint32_t dimension = ((q >> 54) & 3) == 1 ? 4 /* TEXTURE3D */ : 3 /* TEXTURE2D */;
            ++checked;
            const uint64_t size = layer_size(dimension, w, h, depth, mips, format);
            if (size == 0) {
                ++unknown;
                continue;
            }
            equal += size == footprint;
            smaller += size < footprint;
            larger += size > footprint;
            // The title reads whole pages.
            const Plan r = plan(p, page, (size + 0xfff) & ~uint64_t{0xfff});
            bool layout = false;
            const rt::TextureShape t{dimension, w, h, static_cast<uint16_t>(depth), static_cast<uint16_t>(mips), format};
            const Plan lr = plan_levels(p, page, footprint, t, (q >> 32) & 7, &layout);
            layout_checked += layout;
            if (r == Plan::ok && lr == Plan::ok)
                continue;
            const bool level_stop = r == Plan::ok;
            ++(level_stop ? layout_stops : stops);
            ++stop_shapes[{w, h, depth, mips, format}];
            const Plan why = level_stop ? lr : r;
            if (listed++ < list)
                printf("%s record %zu page %#x: %ux%u depth/array %u mips %u format %u: layer size %#llx, "
                       "pack footprint %#llx: %s%s\n",
                       argv[a], i, page, w, h, depth, mips, format, static_cast<unsigned long long>(size),
                       static_cast<unsigned long long>(footprint), level_stop ? "level read: " : "",
                       why == Plan::partial     ? "partial read of a compressed chunk (int3 exe+0x144ffd879)"
                       : why == Plan::mid_chunk ? "read from inside a compressed chunk (int3 exe+0x144ffd868)"
                       : why == Plan::past_end  ? "read past the pack's end"
                                                : "more streamed levels than our tiling's standard mips (not modelled)");
        }
    }
    printf("resources %ld: layer size equal to the pack footprint %ld, smaller %ld, larger %ld, "
           "unknown format %ld; reads the title's planner would stop on: %ld; level layouts checked %ld, "
           "level reads that would stop: %ld (%zu shapes)\n",
           checked, equal, smaller, larger, unknown, stops, layout_checked, layout_stops, stop_shapes.size());
    return stops || layout_stops ? 1 : 0;
}
