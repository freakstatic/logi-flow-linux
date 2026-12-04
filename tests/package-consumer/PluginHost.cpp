#include <openssl/evp.h>

#include <dlfcn.h>

bool hostCryptoWorks() {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    return EVP_Digest("host", 4, digest, &length, EVP_sha256(), nullptr) == 1 && length == 32;
}

int main(int argc, char** argv) {
    if (argc != 2 || !hostCryptoWorks())
        return 1;
    void* plugin = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!plugin)
        return 1;
    auto roundtrip = reinterpret_cast<bool (*)()>(dlsym(plugin, "protocol_plugin_roundtrip"));
    const bool ok = roundtrip && roundtrip() && hostCryptoWorks();
    const bool closed = dlclose(plugin) == 0;
    return ok && closed && hostCryptoWorks() ? 0 : 1;
}
