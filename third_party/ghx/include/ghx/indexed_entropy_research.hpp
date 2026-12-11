#pragma once
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <cstdint>
namespace ghx::research {
class IndexedEntropyView {
public:
    IndexedEntropyView(unsigned tag,std::string payload,std::size_t expected);
    IndexedEntropyView(unsigned tag,const std::filesystem::path& path,std::uint64_t offset,
                       std::size_t length,std::size_t expected);
    ~IndexedEntropyView();
    IndexedEntropyView(const IndexedEntropyView&)=delete;
    IndexedEntropyView& operator=(const IndexedEntropyView&)=delete;
    struct Record {std::uint32_t section;std::string_view note;};
    using Visitor=std::function<void(const Record&)>;
    void verify(std::string_view sha256,const Visitor& visitor={});
    Record record_at(std::size_t ordinal) const;
    std::size_t rows() const;
    std::size_t stride() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
