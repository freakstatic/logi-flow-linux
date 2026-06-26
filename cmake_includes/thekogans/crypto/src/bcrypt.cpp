// thekogans patch: bcrypt.cpp replaced with a no-op stub because
// its CheckPassword() call to crypto::TimeInsensitiveCompare is
// ambiguous with util::TimeInsensitiveCompare from StringUtils.h.
// This daemon does not use bcrypt, so dropping the body is safe.
namespace thekogans { namespace crypto { namespace bcrypt {
    // Intentionally empty.
}}}
