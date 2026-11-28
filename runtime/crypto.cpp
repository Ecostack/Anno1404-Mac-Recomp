// Ephemeral CryptoAPI hashing. Guest handles are IDs, never host pointers.
// Key storage and asymmetric operations report unavailable with their real ABI.
#include "kernel32_internal.h"
#include "win32.h"
#include "../platform/os.h"
#include <map>
#include <set>
#include <vector>
#include <array>
#include <cstring>

namespace {
struct Hash {
    uint32_t provider, algorithm;
    std::vector<uint8_t> data;
    std::array<uint8_t, 32> digest{};
    bool finalized = false;
};
std::set<uint32_t> providers;
std::map<uint32_t, Hash> hashes;
uint32_t next_handle = GUEST_CRYPTO_TOKENS;
bool range(uint32_t p, uint32_t n) {
    return p && p <= GUEST_SIZE && n <= GUEST_SIZE - p;
}
void fail(X86 *c, uint32_t error) {
    set_last_error(error);
    set_eax(c, 0);
}
uint32_t digest_size(uint32_t a) {
    return a == 0x8003 ? 16 : a == 0x8004 ? 20 : a == 0x800c ? 32 : 0;
}
void acquire(X86 *c) {
    if (!range(arg(c, 0), 4))
        return fail(c, 87);
    wr32(arg(c, 0), 0);
    if (arg(c, 3) != 1 && arg(c, 3) != 24)
        return fail(c, 0x80090014);
    if (arg(c, 1) || arg(c, 2) || arg(c, 4) != 0xf0000000)
        return fail(c, 120);
    uint8_t probe[32];
    if (!os_digest(0x8003, "", 0, probe))
        return fail(c, 120);
    uint32_t h = next_handle++;
    providers.insert(h);
    wr32(arg(c, 0), h);
    set_eax(c, 1);
}
void release(X86 *c) {
    if (arg(c, 1))
        return fail(c, 0x80090009);
    if (!providers.erase(arg(c, 0)))
        return fail(c, 87);
    set_eax(c, 1);
}
void create_hash(X86 *c) {
    if (!range(arg(c, 4), 4))
        return fail(c, 87);
    wr32(arg(c, 4), 0);
    if (!providers.count(arg(c, 0)))
        return fail(c, 87);
    if (!digest_size(arg(c, 1)))
        return fail(c, 0x80090008);
    if (arg(c, 2) || arg(c, 3))
        return fail(c, 0x80090009);
    uint32_t h = next_handle++;
    hashes.emplace(h, Hash{arg(c, 0), arg(c, 1), {}, {}, false});
    wr32(arg(c, 4), h);
    set_eax(c, 1);
}
void hash_data(X86 *c) {
    auto it = hashes.find(arg(c, 0));
    if (it == hashes.end() || !providers.count(it->second.provider))
        return fail(c, 87);
    if (arg(c, 3))
        return fail(c, 0x80090009);
    if (it->second.finalized)
        return fail(c, 0x8009000b);
    uint32_t p = arg(c, 1), n = arg(c, 2);
    if (n && !range(p, n))
        return fail(c, 87);
    if (n)
        it->second.data.insert(it->second.data.end(), g_mem + p, g_mem + p + n);
    set_eax(c, 1);
}
void get_hash(X86 *c) {
    auto it = hashes.find(arg(c, 0));
    if (it == hashes.end() || !providers.count(it->second.provider))
        return fail(c, 87);
    if (arg(c, 4))
        return fail(c, 0x80090009);
    uint32_t lp = arg(c, 3), p = arg(c, 2), param = arg(c, 1);
    if (!range(lp, 4))
        return fail(c, 87);
    if (param != 1 && param != 2 && param != 4)
        return fail(c, 0x8009000a);
    auto &h = it->second;
    uint32_t n = param == 2 ? digest_size(h.algorithm) : 4;
    uint32_t cap = rd32(lp);
    wr32(lp, n);
    if (!p) {
        set_eax(c, 1);
        return;
    }
    if (cap < n)
        return fail(c, 234);
    if (!range(p, n))
        return fail(c, 87);
    if (param == 1)
        wr32(p, h.algorithm);
    else if (param == 4)
        wr32(p, digest_size(h.algorithm));
    else {
        if (!h.finalized) {
            if (os_digest(h.algorithm,
                          h.data.empty() ? static_cast<const void *>("") : h.data.data(),
                          h.data.size(), h.digest.data()) != n)
                return fail(c, 120);
            h.finalized = true;
            h.data.clear();
        }
        memcpy(g_mem + p, h.digest.data(), n);
    }
    set_eax(c, 1);
}
void destroy_hash(X86 *c) {
    if (!hashes.erase(arg(c, 0)))
        return fail(c, 87);
    set_eax(c, 1);
}
void gen_random(X86 *c) {
    const uint32_t n = arg(c, 1), p = arg(c, 2);
    if (!range(p, n))
        return fail(c, 87);
    if (n && os_random_bytes(g_mem + p, n))
        return fail(c, 0x80090020); // NTE_FAIL
    set_eax(c, 1);
}
void unavailable(X86 *c) {
    fail(c, 120);
}
} // namespace
void crypto_reset() {
    hashes.clear();
    providers.clear();
    next_handle = GUEST_CRYPTO_TOKENS;
}
void crypto_register() {
    static const ImportShim shims[] = {
        {"ADVAPI32.dll", "CryptAcquireContextA", 5, acquire},
        {"ADVAPI32.dll", "CryptAcquireContextW", 5, acquire},
        {"ADVAPI32.dll", "CryptReleaseContext", 2, release},
        {"ADVAPI32.dll", "CryptCreateHash", 5, create_hash},
        {"ADVAPI32.dll", "CryptGenRandom", 3, gen_random},
        {"ADVAPI32.dll", "CryptHashData", 4, hash_data},
        {"ADVAPI32.dll", "CryptGetHashParam", 5, get_hash},
        {"ADVAPI32.dll", "CryptDestroyHash", 1, destroy_hash},
        {"ADVAPI32.dll", "CryptEncrypt", 7, unavailable},
        {"ADVAPI32.dll", "CryptDecrypt", 6, unavailable},
        {"ADVAPI32.dll", "CryptImportKey", 6, unavailable},
        {"ADVAPI32.dll", "CryptExportKey", 6, unavailable},
        {"ADVAPI32.dll", "CryptGenKey", 4, unavailable},
        {"ADVAPI32.dll", "CryptDestroyKey", 1, unavailable},
        {"ADVAPI32.dll", "CryptVerifySignatureA", 6, unavailable},
        {"ADVAPI32.dll", "CryptVerifySignatureW", 6, unavailable},
    };
    imports_register(shims, sizeof(shims) / sizeof(shims[0]));
}
