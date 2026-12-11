#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>

namespace ghx::research {
// Read-only bounded file window. The underlying file must remain immutable
// for the entire view lifetime (POSIX does not prevent external truncation).
class MappedPayload {
public:
    MappedPayload(const std::filesystem::path& path,std::uint64_t offset,std::size_t length);
    ~MappedPayload();
    MappedPayload(const MappedPayload&)=delete;
    MappedPayload& operator=(const MappedPayload&)=delete;
    std::string_view bytes() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
