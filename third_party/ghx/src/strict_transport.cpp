#include "ghx/strict_transport.hpp"
#include "ghx/reader.hpp"
#include "ghx/explicit_id_research.hpp"
#include "strict_columns.hpp"
#include <algorithm>
#include <vector>
#include <ostream>
#include <array>
#include <cstdio>
#include <istream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <openssl/evp.h>
#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

namespace ghx::research {
namespace {
using U = std::uint64_t;
using View = std::string_view;
using Sink = std::function<void(View)>;
constexpr std::size_t chunk = 64u << 10;
constexpr U inner_limit = 1u << 20;
constexpr U window_limit = 128u << 20;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// A non-seekable input. Reaching the wire budget is not proof of EOF.
struct Input {
    std::istream& src;
    U left;
    std::size_t read(char* dst, std::size_t size) {
        size = static_cast<std::size_t>(std::min<U>(size, left));
        if (!size || src.eof()) return 0;
        src.read(dst, static_cast<std::streamsize>(size));
        if (src.bad() || (src.fail() && !src.eof())) throw std::ios_base::failure("transport read");
        const auto n = static_cast<std::size_t>(src.gcount());
        left -= n;
        return n;
    }
    void end() {
        if (!src.eof()) {
            const auto next = src.peek();
            if (src.bad() || (src.fail() && !src.eof())) throw std::ios_base::failure("transport EOF");
            require(next == std::char_traits<char>::eof(), "trailing transport bytes or wire budget");
        }
    }
    // Alternate outer codecs have a 1 MiB maximum. Three minimal bytes suffice.
    std::size_t outer_size(U minimum, U limit) {
        U size = 0;
        for (unsigned j = 0; j < 3; ++j) {
            char raw;
            require(read(&raw, 1) == 1, "truncated outer length");
            const auto b = static_cast<unsigned char>(raw);
            size |= U(b & 127) << (j * 7);
            if (!(b & 128)) {
                require((!j || b) && size >= minimum && size <= std::min(limit, inner_limit),
                        "invalid outer length or byte budget");
                return static_cast<std::size_t>(size);
            }
        }
        throw std::runtime_error("oversized outer length");
    }
};

void zstd_frame(Input& source, U minimum, U limit, const Sink& emit) {
    std::string compressed(chunk, '\0'), plain(chunk, '\0');
    auto n = source.read(compressed.data(), compressed.size());
    ZSTD_frameHeader header{};
    const auto status = ZSTD_getFrameHeader(&header, compressed.data(), n);
    require(status == 0 && header.frameType == ZSTD_frame && header.checksumFlag &&
            !header.dictID && header.windowSize <= window_limit &&
            header.frameContentSize != ZSTD_CONTENTSIZE_UNKNOWN &&
            header.frameContentSize != ZSTD_CONTENTSIZE_ERROR &&
            header.frameContentSize >= minimum && header.frameContentSize <= limit,
            "Zstandard header or byte budget");
    std::unique_ptr<ZSTD_DStream, decltype(&ZSTD_freeDStream)> decoder(
        ZSTD_createDStream(), &ZSTD_freeDStream);
    if (!decoder) throw std::bad_alloc();
    require(!ZSTD_isError(ZSTD_initDStream(decoder.get())), "Zstandard initialization");
    ZSTD_inBuffer in{compressed.data(), n, 0};
    U produced = 0;
    for (;;) {
        ZSTD_outBuffer out{plain.data(), plain.size(), 0};
        const auto before = in.pos;
        const auto remaining = ZSTD_decompressStream(decoder.get(), &out, &in);
        require(!ZSTD_isError(remaining) && out.pos <= header.frameContentSize - produced,
                "invalid Zstandard stream");
        if (out.pos) emit(View(plain.data(), out.pos));
        produced += out.pos;
        if (!remaining) {
            require(in.pos == in.size && produced == header.frameContentSize,
                    "Zstandard frame extent or trailing data");
            source.end();
            return;
        }
        require(in.pos != before || out.pos, "incomplete Zstandard frame");
        if (in.pos == in.size) {
            n = source.read(compressed.data(), compressed.size());
            in = {compressed.data(), n, 0};
            // A full output buffer can leave buffered output in the decoder.
            require(n || out.pos == out.size, "truncated Zstandard frame");
        }
    }
}

void outer(Input& in, unsigned mode, U minimum, U limit, const Sink& emit) {
    if (!mode) return zstd_frame(in, minimum, limit, emit);
    const auto size = in.outer_size(minimum, limit);
    std::string wire(size, '\0');
    wire.resize(in.read(wire.data(), size));
    in.end();
    emit(decode_explicit_bytes(mode, wire, size));
}

using Digest = std::array<unsigned char, 32>;
struct Hash {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(), &EVP_MD_CTX_free};
    Hash() {
        if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1)
            throw std::logic_error("SHA-256 initialization");
    }
    void update(View bytes) {
        if (EVP_DigestUpdate(ctx.get(), bytes.data(), bytes.size()) != 1)
            throw std::logic_error("SHA-256 update");
    }
    Digest finish() {
        Digest result{};
        unsigned size = 0;
        if (EVP_DigestFinal_ex(ctx.get(), result.data(), &size) != 1 || size != result.size())
            throw std::logic_error("SHA-256 finalization");
        return result;
    }
};
View as_bytes(const Digest& digest) {
    return {reinterpret_cast<const char*>(digest.data()), digest.size()};
}

template<class Consumer>
V10TransportHeader with_verified_body(std::istream& source, U max_input_bytes, U max_body_bytes,
                                      Consumer&& consume) {
    Input in{source, max_input_bytes};
    std::string header(38, '\0');
    require(in.read(header.data(), header.size()) == header.size(), "truncated transport header");
    auto fields = parse_v10_transport_header(header);
    const auto close = [](std::FILE* file) { std::fclose(file); };
    std::unique_ptr<std::FILE, decltype(close)> pending(std::tmpfile(), close);
    if (!pending) throw std::ios_base::failure("cannot open transport scratch file");
    Hash body;
    U staged = 0;
    const auto stage = [&](View data) {
        require(data.size() <= max_body_bytes - staged, "transport body budget");
        if (std::fwrite(data.data(), 1, data.size(), pending.get()) != data.size())
            throw std::ios_base::failure("transport scratch write");
        body.update(data);
        staged += data.size();
    };
    if (fields.layered) {
        std::string inner;
        outer(in, fields.outer_mode, 13, std::min(max_body_bytes, inner_limit),
              [&](View data) { inner.append(data); });
        std::istringstream stream(inner, std::ios::in | std::ios::binary);
        Input nested{stream, inner.size()};
        zstd_frame(nested, 4, max_body_bytes, stage);
    } else {
        outer(in, fields.outer_mode, 4, max_body_bytes, stage);
    }
    Hash binding;
    binding.update(View(header).substr(0, 6));
    const auto body_digest = body.finish();
    binding.update(as_bytes(body_digest));
    const auto computed = binding.finish();
    require(as_bytes(computed) == fields.body_binding, "GHXS body binding");

    // Never expose tentative output to a downstream frame reader.
    if (std::fflush(pending.get()) != 0 || std::fseek(pending.get(), 0, SEEK_SET) != 0)
        throw std::ios_base::failure("transport scratch rewind");
    consume(fields, pending.get(), staged);
    return fields;
}

struct ProjectionInput {
    std::FILE* file;
    U left;
    void read(char* data, std::size_t n) {
        require(n <= left, "truncated projection");
        if (std::fread(data, 1, n, file) != n)
            throw std::ios_base::failure("transport scratch read");
        left -= n;
    }
    std::string take(U n) {
        require(n <= left && n <= std::string().max_size(), "projected byte extent");
        std::string data(static_cast<std::size_t>(n), '\0');
        read(data.data(), data.size());
        return data;
    }
    unsigned byte() {
        char c;
        read(&c, 1);
        return static_cast<unsigned char>(c);
    }
};

template<class Next>
U number(Next next) {
    U n = 0;
    for (unsigned i = 0; i < 10; ++i) {
        const auto b = next();
        require(i < 9 || b <= 1, "projected integer overflow");
        n |= U(b & 127) << (7 * i);
        if (!(b & 128)) {
            require(!i || b, "nonminimal projected integer");
            return n;
        }
    }
    throw std::runtime_error("projected integer overflow");
}

unsigned bit_width(U value) {
    unsigned width = 0;
    do { ++width; value >>= 1; } while (value);
    return width;
}

// Extract one little-endian slot. The widest directory offset is 23 bits.
unsigned slot(View data, std::size_t index, unsigned width) {
    const auto bit = index * width;
    const auto start = bit / 8, shift = bit % 8;
    const auto bytes = (shift + width + 7) / 8;
    require(start <= data.size() && bytes <= data.size() - start, "projected slot extent");
    unsigned value = 0;
    for (std::size_t i = 0; i < bytes; ++i)
        value |= unsigned(static_cast<unsigned char>(data[start + i])) << (8 * i);
    return (value >> shift) & ((1u << width) - 1);
}

// A group of eight rows contributes one byte to each plane. Read the
// columns backwards to carry Gray parity across bytes within a plane.
// At most seven tail rows are already packed and must remain untouched.
void unpack_planes(std::string& page, std::size_t rows, unsigned width, bool dense) {
    if (width == 1 || rows < 8) return;
    const auto groups = rows / 8;
    const std::string planes = page.substr(0, groups * width);
    std::array<unsigned, 12> carry{};
    for (auto group = groups; group-- > 0;) {
        std::array<unsigned, 8> ids{};
        for (unsigned bit = 0; bit < width; ++bit) {
            unsigned column = static_cast<unsigned char>(planes[bit * groups + group]);
            if (dense) {
                column ^= column >> 1;
                column ^= column >> 2;
                column ^= column >> 4;
                if (carry[bit]) column ^= 255;
                carry[bit] = column & 1;
            }
            for (unsigned r = 0; r < 8; ++r)
                ids[r] |= ((column >> r) & 1) << bit;
        }
        unsigned window = 0, pending = 0;
        auto out = group * width;
        for (auto id : ids) {
            window |= id << pending;
            pending += width;
            while (pending >= 8) {
                page[out++] = static_cast<char>(window & 255);
                window >>= 8;
                pending -= 8;
            }
        }
    }
}

V10ProjectedIds read_ids(View frame, std::size_t pos, U rows, U raw, bool dense,
                         const V10TransportHeader& transport, std::uint32_t& carry,
                         std::string& payload) {
    const bool ranked = transport.ranked;
    const auto payload_start = pos - 4;
    // The compact envelope has already bounded rows and raw to one block.
    const auto next = [&] {
        require(pos < frame.size(), "truncated GHE6 fields");
        return static_cast<unsigned char>(frame[pos++]);
    };
    const auto mode = next(), step = next();
    const U keys = number(next), count = number(next), dr = number(next);
    const U dn = number(next), sn = number(next);
    require(step < 5 && keys && keys <= 4096 && keys <= rows && count == rows &&
            dr >= 9 * keys && dr <= raw && dn && dn <= dr && (mode || dn == dr) &&
            sn >= 2 && sn <= (8u << 20), "GHE6 column geometry");
    const unsigned stride = 256u << (2 * step), width = bit_width(keys - 1);
    const U pages = (rows + stride - 1) / stride;
    const unsigned offset_bits = bit_width(sn - 1);
    const U bits = (pages - 1) * offset_bits, dir_size = (bits + 7) / 8;
    const U literal_size = pages + (rows * width + 7) / 8;
    require(sn <= literal_size && pos + dn + dir_size + sn <= (8u << 20) + 9 &&
            pos + dir_size + sn < frame.size(), "GHE6 component extent");
    const auto dictionary_size = frame.size() - pos - dir_size - sn;
    require(!mode || dictionary_size == dn, "stored GHE6 dictionary length");
    const View directory = frame.substr(frame.size() - sn - dir_size, dir_size);
    const View stream = frame.substr(frame.size() - sn);
    if (bits % 8)
        require(!(static_cast<unsigned char>(directory.back()) >> (bits % 8)), "GHE6 directory padding");

    const bool literal = sn == literal_size;
    // strict_columns_research.transform applies _rank only to uncompressed
    // dictionaries with literal slots. One transport can mix both kinds.
    V10ProjectedIds result{static_cast<unsigned>(keys), width, stride, ranked && !mode && literal, {}};
    result.packed.reserve((rows * width + 7) / 8);
    std::array<bool, 4096> used{};
    std::vector<std::uint32_t> order, original(result.ranked ? keys : 0);
    std::string pages_out;
    if (literal) pages_out.reserve(sn);
    std::size_t distinct = 0, start = 0;
    for (std::size_t p = 0; p < pages; ++p) {
        const auto n = std::min<U>(stride, rows - p * stride);
        const auto end = p + 1 == pages ? stream.size() : slot(directory, p, offset_bits);
        require(start < end && end <= stream.size() && end - start >= 2 &&
                end - start <= 1 + (n * width + 7) / 8, "GHE6 page boundary");
        const auto page = stream.substr(start, end - start);
        if (literal && (width > 1 || result.ranked))
            require(page.front() == 0, "GHE6 literal mode");
        auto data = decode_ghe6_id_page(page, n * width);
        if (literal) unpack_planes(data, n, width, dense && !mode);
        if (literal) pages_out.push_back(0);
        unsigned pending = 0, bits_pending = 0;
        for (std::size_t row = 0; row < n; ++row) {
            const unsigned id = slot(data, row, width);
            require(id < keys, "GHE6 ID range");
            if (!used[id]) {
                require(result.ranked || id == distinct, "GHE6 first use");
                if (result.ranked) {
                    original[id] = static_cast<std::uint32_t>(distinct);
                    order.push_back(id);
                }
                used[id] = true;
                ++distinct;
            }
            if (literal) {
                pending |= (result.ranked ? original[id] : id) << bits_pending;
                bits_pending += width;
                while (bits_pending >= 8) {
                    pages_out.push_back(char(pending & 255));
                    pending >>= 8;
                    bits_pending -= 8;
                }
            }
        }
        if (bits_pending) pages_out.push_back(char(pending & 255));
        // Every allowed stride is byte aligned at all ID widths.
        result.packed.append(data);
        start = end;
    }
    require(distinct == keys && result.packed.size() == (rows * width + 7) / 8, "GHE6 ID coverage");
    // The projected literal dictionary is filtered. Its length on wire
    // can differ from dn. Check dn on the canonical inverse, before replay.
    const auto filtered = frame.substr(pos,dictionary_size);
    payload.assign(frame.substr(payload_start,pos-payload_start));
    if (mode) payload.append(filtered);
    else payload += columns::restore(filtered,keys,dn,carry,transport.layered,
                                     transport.projection>=7,transport.paired,dense,order);
    payload.append(directory);
    if (literal) {
        require(pages_out.size() == sn, "restored ID page size");
        payload += pages_out;
    } else payload.append(stream);
    return result;
}

void walk_frames(ProjectionInput in, V10Projection& header, const V10FrameVisitor& visit,
                 const std::vector<bool>* sections, U remaining) {
    std::uint32_t carry = 0, previous = 0;
    Hash ordered;
    constexpr U max_block_bytes = U(8) << 20;
    constexpr U legacy_limit = max_block_bytes + 41 - 32;
    constexpr U filtered_limit = legacy_limit + (64u << 10);
    U seen = 0;
    for (U index = 0; index < header.frames; ++index) {
        // Only the last frame extends implicitly to the end of the projection.
        const U size = index + 1 == header.frames ? in.left : number([&]{ return in.byte(); });
        require(size >= 4 && size <= filtered_limit, "projected frame extent");
        const auto compact = in.take(size);
        const bool dense = (static_cast<unsigned char>(compact.front()) & 64) != 0;
        const auto expanded = expand_v10_frame(compact, header.transport.paired);
        const auto tag = static_cast<unsigned char>(expanded.front());
        require(tag == 54 || tag == 55 || tag == 56, "projected frame tag");
        require(tag == 56 || expanded.size() <= legacy_limit, "legacy frame extent");
        std::size_t pos = 1;
        const auto next = [&]{
            require(pos < expanded.size(), "truncated frame header");
            return static_cast<unsigned char>(expanded[pos++]);
        };
        const U rows = number(next), raw = number(next);
        require(rows && rows <= raw / 9 && raw <= max_block_bytes && rows <= header.notes - seen,
                "projected row count or raw extent");
        const View magic = tag == 54 ? "GHE4" : tag == 55 ? "GHE5" : "GHE6";
        require(expanded.size() - pos > magic.size() && View(expanded).substr(pos, 4) == magic,
                "projected payload tag");
        require(raw <= remaining, "restored record byte budget");
        remaining -= raw;
        V10ProjectedIds ids;
        std::string payload;
        if (tag == 56)
            ids = read_ids(expanded, pos + magic.size(), rows, raw, dense, header.transport, carry, payload);
        else payload = expanded.substr(pos);
        ExplicitIdView records(std::move(payload), raw);
        require(records.rows() == rows, "explicit row count");
        const auto decoded = records.restore_records(ghx::validate_note_json);
        ordered.update(decoded);
        if (sections) {
            // ExplicitIdView has checked every length and the exact sum.
            columns::Input cursor{decoded};
            auto word = [&]() {
                std::uint32_t value = 0;
                for (unsigned i=0; i<4; ++i) value |= cursor.byte() << (8*i);
                return value;
            };
            for (U j=0; j<rows; ++j) {
                const auto section = word();
                require(section >= previous && section < sections->size() && (*sections)[section],
                        "record section or order");
                previous = section;
                cursor.take(word());
            }
            require(cursor.bytes.empty(), "trailing record bytes");
        }
        if (visit) visit(header, V10ProjectedFrame{index, seen, rows, raw, dense, expanded, std::move(ids), decoded});
        seen += rows;
    }
    require(!in.left && seen == header.notes, "projected total or trailing bytes");
    const auto digest = ordered.finish();
    if (!header.ordered_sha256.empty()) require(header.ordered_sha256 == as_bytes(digest), "replay digest mismatch");
    else header.ordered_sha256.assign(as_bytes(digest));
}
}

V10TransportHeader read_v10_transport(std::istream& source, U max_input_bytes, U max_body_bytes,
                                      const Sink& consume) {
    require(bool(consume), "missing transport sink");
    return with_verified_body(source, max_input_bytes, max_body_bytes,
        [&](const V10TransportHeader&, std::FILE* file, U bytes) {
            ProjectionInput in{file, bytes};
            std::string buf(chunk, '\0');
            while (in.left) {
                const auto n = static_cast<std::size_t>(std::min<U>(in.left, buf.size()));
                in.read(buf.data(), n);
                consume(View(buf.data(), n));
            }
        });
}

enum class Delivery { verified, private_cache };
static V10Projection project(std::istream& source, const V10ProjectionLimits& limits,
                             const V10FrameVisitor& visitor, bool chart,
                             Delivery delivery = Delivery::verified) {
    V10Projection result{};
    with_verified_body(source, limits.wire_bytes, limits.body_bytes,
        [&](const V10TransportHeader& fields, std::FILE* file, U bytes) {
            ProjectionInput in{file, bytes};
            const auto next = [&]{ return in.byte(); };
            const U length = number(next);
            const auto bound = limits.metadata_bytes;
            require(length && length / 2 + length % 2 <= bound, "projected metadata extent");
            result.transport = fields;
            result.chart_json = expand_v10_metadata(in.take(length), bound);
            std::vector<bool> sections;
            if (chart) sections = ghx::chart_section_layout(result.chart_json, limits.metadata_nodes);
            else ghx::validate_json_object(result.chart_json, limits.metadata_nodes);
            result.notes = number(next);
            result.frames = number(next);
            require(result.notes <= limits.max_notes && result.frames <= limits.max_frames &&
                    result.frames <= result.notes && bool(result.notes) == bool(result.frames) &&
                    result.frames <= in.left / 5, "projected counters or limit");
            if (delivery == Delivery::private_cache) {
                // This sink is internal and remains inaccessible until the
                // entire chart, directory and manifest have passed.
                walk_frames(in, result, visitor, &sections, limits.record_bytes);
                return;
            }
            // A bad final frame must not leak callbacks for a valid prefix.
            // Save the position without converting it to a possibly 32-bit long.
            std::fpos_t start{};
            if (visitor && std::fgetpos(file, &start) != 0)
                throw std::ios_base::failure("projection position");
            walk_frames(in, result, {}, chart ? &sections : nullptr, limits.record_bytes);
            if (visitor && result.frames) {
                if (std::fsetpos(file, &start) != 0)
                    throw std::ios_base::failure("projection rewind");
                walk_frames(in, result, visitor, chart ? &sections : nullptr, limits.record_bytes);
            }
        });
    return result;
}

V10Projection read_v10_projection(std::istream& src, const V10ProjectionLimits& limits,
                                  const V10FrameVisitor& visitor) {
    return project(src, limits, visitor, false);
}
V10Projection read_v10_chart(std::istream& src, const V10ProjectionLimits& limits,
                             const V10FrameVisitor& visitor) {
    return project(src, limits, visitor, true);
}

V10Projection restore_v10_ghx(std::istream& source, const V10ProjectionLimits& limits,
                              std::ostream& out, U max_output_bytes) {
    const auto close = [](std::FILE* file) { std::fclose(file); };
    std::unique_ptr<std::FILE, decltype(close)> cache(std::tmpfile(), close);
    if (!cache) throw std::ios_base::failure("cannot open GHX cache scratch file");
    // Limit both the directory in memory and the private output on disk.
    U offset = 0;
    std::string directory;
    auto write = [&](View bytes) {
        require(bytes.size() <= max_output_bytes - offset, "GHX output budget");
        if (std::fwrite(bytes.data(), 1, bytes.size(), cache.get()) != bytes.size())
            throw std::ios_base::failure("GHX cache scratch write");
        offset += bytes.size();
    };
    auto u64 = [&](U v) {
        char b[8];
        for (unsigned i=0; i<8; ++i) b[i]=char((v>>(8*i))&255);
        write(View(b,8));
    };
    auto digest = [](View data) {
        Hash h;
        h.update(data);
        return h.finish();
    };
    auto begin = [&] { write(View("GHX1\1\0\0\0",8)); };
    auto result = project(source, limits, [&](const V10Projection&, const V10ProjectedFrame& f) {
        if (!offset) begin();
        if (f.index) directory += ',';
        directory += std::to_string(offset);
        require(directory.size() <= limits.metadata_bytes, "GHX directory budget");
        std::string packed(ZSTD_compressBound(f.records.size()), '\0');
        const auto n = ZSTD_compress(packed.data(),packed.size(),f.records.data(),f.records.size(),1);
        require(!ZSTD_isError(n), "GHX cache compression");
        const bool compressed = n < f.records.size();
        const View data = compressed ? View(packed.data(),n) : f.records;
        std::string block("BLK1");
        columns::put32(block,compressed ? 7 : 0);
        columns::put32(block,static_cast<std::uint32_t>(f.rows));
        columns::put32(block,static_cast<std::uint32_t>(f.raw_bytes));
        columns::put32(block,static_cast<std::uint32_t>(data.size()));
        write(block);
        write(as_bytes(digest(f.records)));
        write(data);
    }, true, Delivery::private_cache);
    if (!offset) begin();
    const auto manifest_offset = offset;
    const auto manifest = "{\"chart\":" + result.chart_json + ",\"notes\":" +
        std::to_string(result.notes) + ",\"blocks\":[" + directory + "]}";
    require(manifest.size() <= limits.metadata_bytes, "GHX manifest budget");
    write(manifest);
    write("GHXE");
    u64(manifest_offset);
    u64(manifest.size());
    write(as_bytes(digest(manifest)));
    if (std::fflush(cache.get()) != 0 || std::fseek(cache.get(), 0, SEEK_SET) != 0)
        throw std::ios_base::failure("GHX cache scratch rewind");
    ProjectionInput verified{cache.get(), offset};
    std::string buf(chunk, '\0');
    while (verified.left) {
        const auto n = static_cast<std::size_t>(std::min<U>(verified.left, buf.size()));
        verified.read(buf.data(), n);
        out.write(buf.data(), static_cast<std::streamsize>(n));
        if (!out) throw std::ios_base::failure("GHX cache write");
    }
    out.flush();
    if (!out) throw std::ios_base::failure("GHX cache flush");
    return result;
}
}
