#include "thekogans/crypto/RSA.h"
#include "thekogans/util/Exception.h"

#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void requireInvalidPadding(int padding) {
    try {
        static_cast<void>(thekogans::crypto::RSA::GetMaxPlaintextLength(2048, padding));
    } catch (const thekogans::util::Exception&) {
        return;
    }
    throw std::runtime_error("unsupported RSA padding was accepted");
}

}  // namespace

int main() {
    try {
        using thekogans::crypto::RSA;
        // Preserve the upstream 12-byte PKCS#1 allowance, not a new calculation.
        require(RSA::GetMaxPlaintextLength(2048, RSA_PKCS1_PADDING) == 244,
                "PKCS#1 padding allowance changed");
        require(RSA::GetMaxPlaintextLength(2048, RSA_PKCS1_OAEP_PADDING) == 214,
                "OAEP padding allowance changed");
        require(RSA::GetMaxPlaintextLength(2048, RSA_NO_PADDING) == 256,
                "unpadded length changed");
        requireInvalidPadding(-1);
        requireInvalidPadding(RSA_PKCS1_PSS_PADDING);
#if defined(RSA_SSLV23_PADDING)
        require(RSA::GetMaxPlaintextLength(2048, RSA_SSLV23_PADDING) == 244,
                "available legacy padding behavior changed");
#else
        // OpenSSL 1.1's historical SSLv23 selector was 2. Do not recreate or
        // alias it when OpenSSL 3 has removed support for that mode.
        requireInvalidPadding(2);
#endif
    } catch (const std::exception& error) {
        std::cerr << "RSA compatibility test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
