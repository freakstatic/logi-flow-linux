#include "logi/flow/lib/GlobalDataReassembler.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {
namespace flow = logi::flow::lib;
using flow::Bytes;
using Reassembler = flow::GlobalDataReassembler;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

// Independent native-model encoder, not the production GlobalData builder or
// SizeT helper. Nine-byte SizeT's u64 follows the network serializer endianness.
Bytes size(std::uint64_t value) {
    unsigned width = 1;
    while (width < 9 && value >= (std::uint64_t{1} << (7 * width)))
        ++width;
    Bytes result;
    if (width == 9) {
        result += '\0';
        for (int shift = 56; shift >= 0; shift -= 8)
            result += static_cast<char>(value >> shift);
    } else {
        value = (value << width) | (std::uint64_t{1} << (width - 1));
        for (unsigned i = 0; i < width; ++i) {
            result += static_cast<char>(value);
            value >>= 8;
        }
    }
    return result;
}

Bytes string(std::string_view value) {
    return size(value.size()) + Bytes(value);
}

Bytes nineByteSize(std::uint64_t value) {
    Bytes result(1, '\0');
    for (int shift = 56; shift >= 0; shift -= 8)
        result += static_cast<char>(value >> shift);
    return result;
}

Bytes fars(const Bytes& content = "hello") {
    return Bytes("FARS") + string("FormatDataPacket") + Bytes("\0\1", 2) + size(content.size()) + content;
}

Bytes header(std::uint64_t number, std::uint64_t count, std::uint64_t capacity, std::uint64_t read, std::uint64_t write,
             const Bytes& owner = "windows", const Bytes& allocator = "DefaultAllocator", unsigned endian = 2) {
    return string(owner) + size(number) + size(count) + static_cast<char>(endian) + size(capacity) + size(read) +
           size(write) + string(allocator);
}

Bytes fragment(std::uint64_t number, std::uint64_t count, const Bytes& used, const Bytes& owner = "windows",
               const Bytes& prefix = {}, const Bytes& suffix = {}, const Bytes& allocator = "DefaultAllocator",
               unsigned endian = 2) {
    return header(number, count, prefix.size() + used.size() + suffix.size(), prefix.size(),
                  prefix.size() + used.size(), owner, allocator, endian) +
           prefix + used + suffix;
}

void incomplete(Reassembler& parser, const Bytes& bytes,
                Reassembler::Clock::time_point now = Reassembler::Clock::now()) {
    auto result = parser.accept(bytes, now);
    require(bool(result) && !result.value(), "expected incomplete assembly");
}

void complete(Reassembler& parser, const Bytes& bytes, const Bytes& expected = "hello",
              Reassembler::Clock::time_point now = Reassembler::Clock::now()) {
    auto result = parser.accept(bytes, now);
    require(bool(result) && bool(result.value()), "expected complete assembly");
    require(result.value()->ownerHostName == "windows", "owner lost");
    require(result.value()->inner.klass == "FormatDataPacket", "inner class lost");
    require(result.value()->inner.payload == expected, "inner payload/slack mismatch");
}

void testSingleAndNativeBuffer() {
    Reassembler parser;
    const auto body = fars();
    complete(parser, fragment(1, 1, body));
    complete(parser, fragment(1, 1, body, "windows", "prefix", "slack"));
    complete(parser, fragment(1, 1, body, "windows", Bytes(3000, 'p'), Bytes(4000, 's')));
    for (unsigned endian : {0, 1, 2})
        complete(parser,
                 fragment(1, 1, body, "windows", "prefix", "slack", "thekogans::util::DefaultAllocator", endian));
    const auto single = fragment(1, 1, body);
    auto legacy = flow::parseGlobalDataPayloadResult(single);
    require(bool(legacy) && legacy.value().inner.payload == "hello", "single-fragment wrapper failed");
    require(!flow::parseGlobalDataPayloadResult(fragment(1, 2, body.substr(0, 4))),
            "single-fragment wrapper accepted partial message");
    for (std::size_t end = 0; end < single.size(); ++end)
        require(!parser.accept(single.substr(0, end)), "truncated envelope accepted");
    require(!parser.accept(single + 'x'), "trailing envelope byte accepted");
    require(!parser.accept(fragment(1, 1, body + 'x')), "trailing FARS byte accepted");
    require(!parser.accept(fragment(1, 1, body + fars())), "two inner FARS packets accepted");
    require(!parser.accept(fragment(1, 1, Bytes("FARS") + string("") + Bytes("\0\1\1", 3))),
            "empty FARS class accepted");
    complete(parser, single);
    complete(parser, fragment(1, 1, fars(Bytes(40000, 'z'))), Bytes(40000, 'z'));
    // The upstream decoder accepts wider, non-minimal SizeT encodings too. In
    // particular, a nine-byte encoding stores its final u64 in network order.
    const auto wideFars =
        Bytes("FARS") + nineByteSize(16) + "FormatDataPacket" + Bytes("\0\1", 2) + nineByteSize(5) + "hello";
    const auto wide = string("windows") + nineByteSize(1) + nineByteSize(1) + '\2' + nineByteSize(wideFars.size()) +
                      nineByteSize(0) + nineByteSize(wideFars.size()) + string("DefaultAllocator") + wideFars;
    complete(parser, wide);
}

void testSequentialAndReset() {
    Reassembler parser;
    const auto body = fars();
    // Fragment boundaries can split the magic, SizeT, class or payload.
    for (std::size_t split = 0; split <= body.size(); ++split) {
        incomplete(parser, fragment(1, 2, body.substr(0, split), "windows", "junk", "tail"));
        complete(parser, fragment(2, 2, body.substr(split), "windows", "junk", "tail"));
    }
    const auto first = fragment(1, 3, body.substr(0, 2));
    const auto middle = fragment(2, 3, body.substr(2, 3));
    incomplete(parser, first);
    incomplete(parser, middle);
    complete(parser, fragment(3, 3, body.substr(5)));
    for (unsigned number = 1; number < 130; ++number)
        incomplete(parser, fragment(number, 130, ""));
    complete(parser, fragment(130, 130, body));

    for (const auto& bad : {first, fragment(3, 3, body.substr(2)), fragment(2, 2, body.substr(2)),
                            fragment(2, 3, body.substr(2), "other"), fragment(1, 1, body), Bytes("malformed")}) {
        incomplete(parser, first);
        require(!parser.accept(bad), "invalid continuation accepted");
        require(!parser.accept(middle), "error did not reset assembly");
        complete(parser, fragment(1, 1, body));
    }
    incomplete(parser, first);
    incomplete(parser, middle);
    require(!parser.accept(middle), "duplicate middle fragment accepted");
    require(!parser.accept(fragment(3, 3, body.substr(5))), "duplicate error did not reset");
    incomplete(parser, first);
    parser.reset();
    parser.reset();
    require(!parser.accept(middle), "explicit reset retained state");
    complete(parser, fragment(1, 1, body));
    incomplete(parser, fragment(1, 2, "not FARS"));
    require(!parser.accept(fragment(2, 2, "")), "malformed assembled FARS accepted");
    complete(parser, fragment(1, 1, body));
}

void testBounds() {
    Reassembler parser;
    const auto body = fars();
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    for (const auto& bad : {fragment(0, 1, body),
                            fragment(1, 0, body),
                            fragment(2, 1, body),
                            fragment(1, flow::kMaxGlobalDataFragments + 1, body),
                            fragment(maximum, maximum, body),
                            header(1, 1, flow::kMaxGlobalDataBytes + 1, 0, 0),
                            header(1, 1, maximum, 0, 0),
                            header(1, 1, 3, 2, 1) + "abc",
                            header(1, 1, 3, 0, 4) + "abc",
                            header(1, 1, 3, maximum, maximum) + "abc",
                            header(1, 1, 3, 0, 3) + "ab",
                            fragment(1, 1, body, "windows", "", "", "customAllocator"),
                            fragment(1, 1, body, "windows", "", "", "DefaultAllocator", 3),
                            fragment(1, 1, body, Bytes(flow::kMaxGlobalDataHostBytes + 1, 'x')),
                            size(maximum),
                            size(5).substr(0, 0),
                            string("windows") + size(1) + size(1) + '\2' + size(0) + size(0) + size(0) + size(maximum),
                            fragment(1, 1, "FARS" + size(maximum)),
                            fragment(1, 1, "FARS" + string(Bytes(flow::kMaxGlobalDataClassBytes + 1, 'x'))),
                            fragment(1, 1, "FARS" + string("FormatDataPacket") + Bytes("\0\1", 2) + size(maximum))}) {
        require(!parser.accept(bad), "malformed/bounded input accepted");
        complete(parser, fragment(1, 1, body));
    }
    // The count limit itself is accepted, but does not preallocate that count.
    incomplete(parser, fragment(1, flow::kMaxGlobalDataFragments, "F"));
    parser.reset();
    // Actual aggregate enforcement, independently of each fragment's capacity.
    const Bytes half(flow::kMaxGlobalDataBytes / 2, 'x');
    incomplete(parser, fragment(1, 3, half));
    incomplete(parser, fragment(2, 3, half));
    require(!parser.accept(fragment(3, 3, "x")), "aggregate size limit not enforced");
    complete(parser, fragment(1, 1, body));
}

void testTimeout() {
    using namespace std::chrono_literals;
    Reassembler parser(10s);
    const Reassembler::Clock::time_point start{};
    const auto body = fars();
    incomplete(parser, fragment(1, 2, body.substr(0, 3)), start);
    complete(parser, fragment(2, 2, body.substr(3)), "hello", start + 9s);
    incomplete(parser, fragment(1, 3, body.substr(0, 3)), start);
    incomplete(parser, fragment(2, 3, body.substr(3, 2)), start + 9s);
    auto expired = parser.accept(fragment(3, 3, body.substr(5)), start + 10s);
    require(!expired && expired.error().code() == logi::core::ErrorCode::Timeout,
            "deadline was extended or expired continuation accepted");
    complete(parser, fragment(1, 1, body), "hello", start + 11s);
    incomplete(parser, fragment(1, 2, body.substr(0, 3)), start);
    // Expiry may start a fresh transfer, including a new fragmented packet.
    incomplete(parser, fragment(1, 2, body.substr(0, 1)), start + 10s);
    complete(parser, fragment(2, 2, body.substr(1)), "hello", start + 11s);
}

}  // namespace

int main() {
    try {
        testSingleAndNativeBuffer();
        testSequentialAndReset();
        testBounds();
        testTimeout();
        std::cout << "GlobalData reassembler tests passed\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "GlobalData reassembler test failed: " << ex.what() << '\n';
        return 1;
    }
}
