#include "logi/flow/lib/protocol/GlobalDataReassembler.hpp"

#include "logi/flow/lib/protocol/WireReader.hpp"

#include <string_view>
#include <utility>

namespace logi::flow::lib {
namespace {

struct Fragment {
    std::string_view owner;
    std::uint64_t number = 0;
    std::uint64_t count = 0;
    std::string_view used;
};

core::Result<Fragment> parseFragment(const Bytes& payload) {
    // Space for the bounded host/allocator and all SizeT fields. Buffer capacity
    // itself is also bounded; unused prefix/suffix bytes count towards this cap.
    if (payload.size() > kMaxGlobalDataBytes + kMaxGlobalDataHostBytes + 256)
        return core::Error(core::ErrorCode::Protocol, "GlobalData envelope limit exceeded");

    WireCursor reader(payload);
    Fragment fragment;
    fragment.owner =
        reader.stringView(kMaxGlobalDataHostBytes, "GlobalData string limit exceeded", "GlobalData bytes truncated");
    fragment.number = reader.sizeT("GlobalData SizeT truncated");
    fragment.count = reader.sizeT("GlobalData SizeT truncated");
    reader.check(fragment.count != 0 && fragment.count <= kMaxGlobalDataFragments && fragment.number != 0 &&
                     fragment.number <= fragment.count,
                 "GlobalData fragment range invalid");
    reader.check(reader.byte("GlobalData truncated") <= 2, "GlobalData Buffer endianness invalid");
    const auto capacity = reader.sizeT("GlobalData SizeT truncated");
    const auto readOffset = reader.sizeT("GlobalData SizeT truncated");
    const auto writeOffset = reader.sizeT("GlobalData SizeT truncated");
    reader.check(capacity <= kMaxGlobalDataBytes && readOffset <= writeOffset && writeOffset <= capacity,
                 "GlobalData Buffer bounds invalid");
    const auto allocator = reader.stringView(128, "GlobalData string limit exceeded", "GlobalData bytes truncated");
    reader.check(allocator == "DefaultAllocator" || allocator == "thekogans::util::DefaultAllocator",
                 "GlobalData Buffer allocator unsupported");
    const auto allocation = reader.take(capacity, "GlobalData bytes truncated");
    reader.requireEnd("GlobalData envelope has trailing bytes");
    if (reader.ok())
        fragment.used =
            allocation.substr(static_cast<std::size_t>(readOffset), static_cast<std::size_t>(writeOffset - readOffset));
    return reader.finish(std::move(fragment));
}

core::Result<FarsPacket> parseCompletePacket(const Bytes& body) {
    WireCursor reader(body);
    reader.check(reader.take(4, "GlobalData bytes truncated") == "FARS", "GlobalData inner FARS magic missing");
    const auto klass =
        reader.stringView(kMaxGlobalDataClassBytes, "GlobalData string limit exceeded", "GlobalData bytes truncated");
    reader.check(!klass.empty(), "GlobalData inner FARS class missing");
    // Preserve the existing FarsPacket API's version handling (it does not
    // expose a version), but require both network-order version bytes present.
    static_cast<void>(reader.take(2, "GlobalData bytes truncated"));
    const auto length = reader.sizeT("GlobalData SizeT truncated");
    const auto data = reader.take(length, "GlobalData bytes truncated");
    reader.requireEnd("GlobalData inner FARS has trailing bytes");
    return reader.finish(FarsPacket{std::string(klass), Bytes(data)});
}

}  // namespace

void GlobalDataReassembler::reset() noexcept {
    _next_fragment = 1;
    _fragment_count = 0;
    _started = {};
    std::string{}.swap(_owner);
    Bytes{}.swap(_assembled);
}

core::Result<std::optional<GlobalDataPayload>> GlobalDataReassembler::accept(const Bytes& payload,
                                                                             Clock::time_point now) {
    const bool expired = _fragment_count != 0 && now - _started >= _timeout;
    if (expired)
        reset();

    const auto fragmentResult = parseFragment(payload);
    if (!fragmentResult) {
        reset();
        return fragmentResult.error();
    }
    const auto& fragment = fragmentResult.value();

    if (_fragment_count == 0) {
        if (fragment.number != 1) {
            reset();
            return core::Error(expired ? core::ErrorCode::Timeout : core::ErrorCode::Protocol,
                               expired ? "GlobalData assembly expired" : "GlobalData first fragment must be 1");
        }
        _owner = fragment.owner;
        _fragment_count = fragment.count;
        _started = now;
    }
    if (fragment.number != _next_fragment || fragment.count != _fragment_count || fragment.owner != _owner) {
        reset();
        return core::Error(core::ErrorCode::Protocol, "GlobalData fragment order/count/owner mismatch");
    }
    if (fragment.used.size() > kMaxGlobalDataBytes - _assembled.size()) {
        reset();
        return core::Error(core::ErrorCode::Protocol, "GlobalData assembly limit exceeded");
    }
    _assembled.append(fragment.used);
    ++_next_fragment;
    if (fragment.number != _fragment_count)
        return std::optional<GlobalDataPayload>{};

    auto innerResult = parseCompletePacket(_assembled);
    if (!innerResult) {
        reset();
        return innerResult.error();
    }
    GlobalDataPayload complete{std::move(_owner), std::move(innerResult.value())};
    reset();
    return std::optional<GlobalDataPayload>{std::move(complete)};
}

}  // namespace logi::flow::lib
