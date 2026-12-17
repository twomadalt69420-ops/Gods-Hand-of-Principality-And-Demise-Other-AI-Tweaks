#pragma once
// GHXS v10 inverse of strict_columns_research and strict_decimal_research.
// All arithmetic below is integral, including the original decimal spelling.
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ghx::research::columns {
using V = std::string_view;
using S = std::string;
using U = std::uint32_t;
using I = std::int64_t;
constexpr std::size_t note_limit = 1u << 20;
constexpr I quarter = 15000;
inline void check(bool valid, const char* message) {
    if (!valid) throw std::runtime_error(message);
}
struct Input {
    V bytes;
    V take(std::size_t n) {
        check(n <= bytes.size(), "truncated dictionary column");
        const auto part = bytes.substr(0, n);
        bytes.remove_prefix(n);
        return part;
    }
    U byte() { return static_cast<unsigned char>(take(1)[0]); }
    U number() {
        U x = 0;
        for (unsigned j = 0; j < 5; ++j) {
            const U b = byte();
            check(j < 4 || b <= 15, "dictionary integer overflow");
            x |= (b & 127) << (7 * j);
            if (b < 128) {
                check(!j || b, "nonminimal dictionary integer");
                return x;
            }
        }
        throw std::runtime_error("dictionary integer overflow");
    }
};
inline I signed_value(U v) { return (v & 1) ? -I(v >> 1) - 1 : I(v >> 1); }
inline void put32(S& out, U n) {
    for (unsigned i = 0; i < 4; ++i) out.push_back(char((n >> (8*i)) & 255));
}
inline bool digit(char c) { return c >= '0' && c <= '9'; }
inline I prefix(V s) {
    if (s.size() < 2 || s[0] != '[' || !digit(s[1])) return -1;
    I value = 0;
    for (std::size_t i = 1; i < s.size() && digit(s[i]); ++i) {
        if (i > 10 || (i > 1 && s[1] == '0')) return -1;
        value = value * 10 + (s[i] - '0');
    }
    return value < (I(1) << 31) ? value : -1;
}
struct Key {
    U section{}, code{}, precision{}, error{}, lane{}, symbol{};
    S note;
};
using Keys = std::vector<Key>;
inline void ordinary(Input& in, Keys& keys, std::size_t remaining, U& first) {
    for (auto& k : keys) k.section = in.number();
    I last = first;
    for (auto& k : keys) {
        k.code = in.number();
        last = k.code ? last + signed_value(k.code-1) : 0;
        check(last >= 0 && last < (I(1)<<31), "integer predictor range");
        if (&k == &keys.front()) first = U(last);
        if (k.code) k.note = "[" + std::to_string(last);
        check(k.note.size() <= remaining, "integer prefix length");
        remaining -= k.note.size();
    }
    std::vector<U> lengths(keys.size());
    for (unsigned column = 0; column < 3; ++column) {
        for (auto& n : lengths) n = in.number();
        V last_field;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            auto& note = keys[i].note;
            const auto n = lengths[i];
            check(n <= remaining && n <= note_limit - note.size(), "dictionary field length");
            const auto start = note.size();
            note.append(in.take(n));
            remaining -= n;
            for (std::size_t at = 0; at < std::min<std::size_t>(n, last_field.size()); ++at)
                note[start+at] = char((unsigned(static_cast<unsigned char>(note[start+at])) +
                                      static_cast<unsigned char>(last_field[at])) & 255);
            last_field = V(note).substr(start);
            if (column < 2) {
                const auto comma = last_field.find(',');
                check(comma == V::npos || comma + 1 == n, "noncanonical column boundary");
                if (column == 0) keys[i].symbol = comma != V::npos;
                else {
                    check(keys[i].symbol || !n, "invalid second column");
                    keys[i].symbol = comma != V::npos;
                }
            } else check(keys[i].symbol || !n, "invalid third column");
        }
    }
    check(!remaining, "integer dictionary output length");
    last = first;
    for (const auto& k : keys) {
        if (&k != &keys.front()) last = k.code ? last + signed_value(k.code-1) : 0;
        check(prefix(k.note) == (k.code ? last : -1), "noncanonical integer prefix");
    }
}

inline S read_suffix(Input& in, bool dense) {
    constexpr V digits = "0123456789.-+eE";
    const auto code = in.number();
    const auto len = dense ? (code >> 1) + (code & 1) : code;
    check(len <= note_limit, "decimal suffix size");
    if (dense && (code & 1)) {
        S result;
        result.reserve(len);
        for (char c : in.take(len/2)) {
            const auto b = static_cast<unsigned char>(c);
            check((b & 15) < 15 && (b >> 4) < 15, "decimal nibble");
            result += digits[b & 15];
            if (result.size() < len-1) result += digits[b >> 4];
            else check(!(b >> 4), "decimal padding");
        }
        result += ']';
        return result;
    }
    const auto v = in.take(len);
    check(!dense || v.empty() || v.back() != ']' ||
          v.substr(0, len-1).find_first_not_of(digits) != V::npos, "noncanonical decimal suffix");
    return S(v);
}
inline void paired_columns(Input& in, Keys& keys, bool dense) {
    for (auto& k : keys) {
        const auto token = in.number();
        k.symbol = token < 32768 ? token / 8 : token - 32768;
        k.lane = token < 32768 ? token % 8 : in.number();
        check(k.symbol < keys.size() && (token < 32768 || k.lane >= 8), "paired lane or symbol");
    }
    U count = 0;
    for (auto& k : keys) {
        k.precision = in.number(); // temporary pair index
        check(k.precision <= count, "precision pair order");
        if (k.precision == count) ++count;
    }
    std::vector<std::pair<U,U>> pairs;
    std::set<std::pair<U,U>> seen;
    while (pairs.size() < count) {
        const U b = dense ? in.byte() : 15;
        U p, err;
        if (b == 15) {
            p = in.number();
            err = in.number();
            check(!dense || p >= 15 || err >= 16, "noncanonical escaped pair");
        } else {
            p = b & 15;
            err = b >> 4;
            check(p != 15, "invalid precision pair");
        }
        check(seen.emplace(p,err).second, "duplicate precision pair");
        pairs.emplace_back(p,err);
    }
    for (auto& k : keys) {
        const auto pair = pairs[k.precision];
        k.precision = pair.first;
        k.error = pair.second;
    }
}
inline I power10(unsigned p) {
    I n = 1;
    while (p--) n *= 10;
    return n;
}
inline I predict(I position, I rate, I unit) {
    return ((position*quarter % rate)*unit + rate/2) / rate;
}
// Check whether a literal would have been lifted by the decimal encoder.
inline bool liftable(V s, I rate) {
    std::size_t i = 0;
    auto accept = [&](char ch) {
        if (i == s.size() || s[i] != ch) return false;
        ++i;
        return true;
    };
    auto spaces = [&] { while (i < s.size() && V(" \t\r\n").find(s[i]) != V::npos) ++i; };
    auto integer = [&](unsigned digits, I& value, bool fraction) {
        const auto start = i;
        while (i < s.size() && digit(s[i]) && i-start < digits)
            value = value*10 + (s[i++]-'0');
        return i > start && (fraction || i == start+1 || s[start] != '0');
    };
    if (!accept('[')) return false;
    spaces();
    I whole = 0, fraction = 0, lane = 0, scale = 1;
    if (!integer(10, whole, false) || whole >= (I(1)<<31)) return false;
    if (accept('.')) {
        const auto start = i;
        if (!integer(14, fraction, true)) return false;
        scale = power10(unsigned(i-start));
    }
    spaces();
    if (!accept(',')) return false;
    spaces();
    if (!integer(9, lane, false)) return false;
    spaces();
    if (!accept(',')) return false;
    const auto pos = (whole*rate+7500)/quarter;
    const auto error = (whole - pos*quarter/rate)*scale + fraction - predict(pos,rate,scale);
    return error > -(I(1)<<30) && error < (I(1)<<30);
}
inline S decimal_note(const Key& k, V tail, I pos, I rate, std::size_t budget) {
    const auto p = k.precision & ~16u;
    const auto residual = signed_value(k.error);
    check(p <= 14 && residual > -(I(1)<<30) && residual < (I(1)<<30) &&
          k.lane <= 999999999, "decimal component range");
    std::array<V,4> spacing{};
    if (k.precision & 16) {
        bool any = false;
        for (auto& s : spacing) {
            auto split = tail.find(',');
            check(split != V::npos, "missing decimal spacing");
            s = tail.substr(0, split);
            check(s.find_first_not_of(" \n\t\r") == V::npos, "invalid decimal spacing");
            any |= !s.empty();
            tail.remove_prefix(split+1);
        }
        check(any, "redundant decimal spacing");
    }
    const I unit = power10(p);
    I fraction = predict(pos, rate, unit) + residual;
    I whole = pos*quarter/rate + fraction/unit;
    fraction %= unit;
    if (fraction < 0) { fraction += unit; --whole; }
    check(whole >= 0 && whole < (I(1)<<31) && (whole*rate+7500)/quarter == pos,
          "noncanonical decimal position");
    S value = "[";
    value.append(spacing[0]).append(std::to_string(whole));
    if (p) value += "." + std::to_string(unit+fraction).substr(1);
    value.append(spacing[1]).append(",").append(spacing[2]).append(std::to_string(k.lane));
    value.append(spacing[3]).append(",");
    check(value.size() <= budget && tail.size() <= budget-value.size(), "decimal key length");
    value.append(tail);
    return value;
}
inline void decimals(Input& in, Keys& keys, std::size_t remaining, U& first, bool paired, bool dense) {
    const U rate = in.number();
    check(rate && rate <= quarter, "invalid decimal rate");
    const auto common = dense ? in.number() : 0;
    for (auto& k : keys) k.section = common ? common-1 : in.number();
    if (dense && !common && keys.front().section != UINT32_MAX)
        check(std::any_of(keys.begin(),keys.end(),[&](const Key& k){return k.section != keys.front().section;}),
              "redundant section numbers");
    for (auto& k : keys) k.code = in.number();
    if (paired) paired_columns(in,keys,dense);
    else {
        for (auto& k : keys) k.precision = in.number();
        for (auto& k : keys) k.error = in.number();
        for (auto& k : keys) k.lane = in.number();
        for (auto& k : keys) k.symbol = in.number();
    }
    std::vector<S> tails;
    tails.reserve(keys.size());
    std::set<V> lifted;
    std::vector<bool> shareable;
    I last = first;
    for (auto& k : keys) {
        check(k.symbol <= tails.size(), "decimal suffix order");
        if (k.symbol == tails.size()) {
            tails.push_back(read_suffix(in,dense));
            shareable.push_back(k.code != 0);
            if (k.code) check(lifted.insert(tails.back()).second, "duplicate lifted suffix");
        } else check(k.code && shareable[k.symbol], "reused literal suffix");
        const auto& tail = tails[k.symbol];
        last = k.code ? last + signed_value(k.code-1) : 0;
        check(last >= 0 && last < (I(1)<<31), "decimal predictor range");
        if (&k == &keys.front()) first = U(last);
        if (!k.code) {
            check(!k.precision && !k.error && !k.lane && !liftable(tail, rate), "noncanonical literal");
            k.note = tail;
        } else k.note = decimal_note(k,tail,last,rate,std::min(note_limit,remaining));
        check(!k.note.empty() && k.note.size() <= remaining, "decimal output extent");
        remaining -= k.note.size();
    }
    check(!remaining, "decimal dictionary length");
}
inline S restore(V filtered, std::size_t count, std::size_t size, U& carry, bool layered,
                 bool decimal, bool paired, bool dense, const std::vector<U>& order) {
    check(count && count <= 4096 && size >= 9*count && size <= (8u<<20), "dictionary bounds");
    Keys keys(count);
    U first = layered ? carry : 0;
    Input in{filtered};
    if (decimal) decimals(in,keys,size-8*count,first,paired,dense);
    else ordinary(in,keys,size-8*count,first);
    check(in.bytes.empty(), "trailing dictionary bytes");
    carry = first;
    if (!order.empty()) {
        check(order.size() == count, "rank count");
        std::vector<U> original(count);
        for (std::size_t i=0; i<count; ++i) original[order[i]] = U(i);
        std::pair<I,U> previous{-1,0};
        for (std::size_t i=0; i<count; ++i) {
            const auto current = std::make_pair(std::max<I>(0, prefix(keys[i].note)), original[i]);
            check(previous < current, "noncanonical dictionary ranks");
            previous = current;
        }
    }
    S out;
    out.reserve(size);
    for (std::size_t i=0; i<count; ++i) {
        const auto& k = keys[order.empty() ? i : order[i]];
        put32(out,U(4+k.note.size()));
        put32(out,k.section);
        out += k.note;
    }
    check(out.size() == size, "restored dictionary size");
    return out;
}
}
