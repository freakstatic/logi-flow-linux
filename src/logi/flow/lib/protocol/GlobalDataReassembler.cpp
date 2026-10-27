#include "logi/flow/lib/protocol/GlobalDataReassembler.hpp"

#include <stdexcept>
#include <string_view>
#include <utility>

namespace logi::flow::lib {
namespace {

// Do not deserialize peer strings or Buffers with the upstream operators:
// strings allocate before checking available input and Buffer creates the
// peer-named allocator. This cursor bounds lengths before copying any data.
class Reader {
public:
    explicit Reader(const Bytes& bytes) : bytes_(bytes) {}

    std::size_t remaining() const { return bytes_.size() - cursor_; }
    unsigned byte() {
        if (remaining() == 0)
            throw std::runtime_error("GlobalData truncated");
        return static_cast<unsigned char>(bytes_[cursor_++]);
    }
    std::uint64_t size() {
        int length = 0;
        const auto value = readEncodedSizeT(bytes_, static_cast<int>(cursor_), &length);
        if (length == 0)
            throw std::runtime_error("GlobalData SizeT truncated");
        cursor_ += static_cast<std::size_t>(length);
        return value;
    }
    std::string_view take(std::uint64_t length) {
        if (length > remaining())
            throw std::runtime_error("GlobalData bytes truncated");
        auto result = std::string_view(bytes_).substr(cursor_, static_cast<std::size_t>(length));
        cursor_ += static_cast<std::size_t>(length);
        return result;
    }
    std::string_view string(std::size_t limit) {
        const auto length = size();
        if (length > limit)
            throw std::runtime_error("GlobalData string limit exceeded");
        return take(length);
    }

private:
    const Bytes& bytes_;
    std::size_t cursor_ = 0;
};

struct Fragment {
    std::string_view owner;
    std::uint64_t number = 0;
    std::uint64_t count = 0;
    std::string_view used;
};

Fragment parseFragment(const Bytes& payload) {
    // Space for the bounded host/allocator and all SizeT fields. Buffer capacity
    // itself is also bounded; unused prefix/suffix bytes count towards this cap.
    if (payload.size() > kMaxGlobalDataBytes + kMaxGlobalDataHostBytes + 256)
        throw std::runtime_error("GlobalData envelope limit exceeded");
    Reader reader(payload);
    Fragment fragment;
    fragment.owner = reader.string(kMaxGlobalDataHostBytes);
    fragment.number = reader.size();
    fragment.count = reader.size();
    if (fragment.count == 0 || fragment.count > kMaxGlobalDataFragments ||
        fragment.number == 0 || fragment.number > fragment.count)
        throw std::runtime_error("GlobalData fragment range invalid");
    if (reader.byte() > 2)
        throw std::runtime_error("GlobalData Buffer endianness invalid");
    const auto capacity = reader.size();
    const auto readOffset = reader.size();
    const auto writeOffset = reader.size();
    if (capacity > kMaxGlobalDataBytes || readOffset > writeOffset || writeOffset > capacity)
        throw std::runtime_error("GlobalData Buffer bounds invalid");
    const auto allocator = reader.string(128);
    if (allocator != "DefaultAllocator" && allocator != "thekogans::util::DefaultAllocator")
        throw std::runtime_error("GlobalData Buffer allocator unsupported");
    const auto allocation = reader.take(capacity);
    if (reader.remaining() != 0)
        throw std::runtime_error("GlobalData envelope has trailing bytes");
    fragment.used = allocation.substr(static_cast<std::size_t>(readOffset),
                                      static_cast<std::size_t>(writeOffset - readOffset));
    return fragment;
}

FarsPacket parseCompletePacket(const Bytes& body) {
    Reader reader(body);
    if (reader.take(4) != "FARS")
        throw std::runtime_error("GlobalData inner FARS magic missing");
    const auto klass = reader.string(kMaxGlobalDataClassBytes);
    if (klass.empty())
        throw std::runtime_error("GlobalData inner FARS class missing");
    // Preserve the existing FarsPacket API's version handling (it does not
    // expose a version), but require both network-order version bytes present.
    reader.take(2);
    const auto length = reader.size();
    const auto data = reader.take(length);
    if (reader.remaining() != 0)
        throw std::runtime_error("GlobalData inner FARS has trailing bytes");
    return FarsPacket{std::string(klass), Bytes(data)};
}

}  // namespace

void GlobalDataReassembler::reset() noexcept {
    nextFragment_ = 1;
    fragmentCount_ = 0;
    started_ = {};
    std::string{}.swap(owner_);
    Bytes{}.swap(assembled_);
}

core::Result<std::optional<GlobalDataPayload>> GlobalDataReassembler::accept(
    const Bytes& payload, Clock::time_point now) {
    try {
        const bool expired = fragmentCount_ != 0 && now - started_ >= timeout_;
        if (expired)
            reset();
        const auto fragment = parseFragment(payload);
        if (fragmentCount_ == 0) {
            if (fragment.number != 1)
                return core::Error(expired ? core::ErrorCode::Timeout : core::ErrorCode::Protocol,
                                   expired ? "GlobalData assembly expired" : "GlobalData first fragment must be 1");
            owner_ = fragment.owner;
            fragmentCount_ = fragment.count;
            started_ = now;
        }
        if (fragment.number != nextFragment_ || fragment.count != fragmentCount_ || fragment.owner != owner_)
            throw std::runtime_error("GlobalData fragment order/count/owner mismatch");
        if (fragment.used.size() > kMaxGlobalDataBytes - assembled_.size())
            throw std::runtime_error("GlobalData assembly limit exceeded");
        assembled_.append(fragment.used);
        ++nextFragment_;
        if (fragment.number != fragmentCount_)
            return std::optional<GlobalDataPayload>{};
        auto inner = parseCompletePacket(assembled_);
        GlobalDataPayload complete{std::move(owner_), std::move(inner)};
        reset();
        return std::optional<GlobalDataPayload>{std::move(complete)};
    } catch (const std::exception& ex) {
        reset();
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        reset();
        return core::Error(core::ErrorCode::Protocol, "GlobalData parsing failed");
    }
}

}  // namespace logi::flow::lib
