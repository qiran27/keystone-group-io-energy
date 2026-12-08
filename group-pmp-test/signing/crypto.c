#include "crypto.h"
#include "../micro-ecc-master/uECC.h"
#include "../SHA-256/sha256.h"
#include <string.h>

struct sign_hash { uECC_HashContext base; SHA256_CTX sha; uint8_t scratch[128]; };
static void hash_init(const uECC_HashContext* c) { sha256_init(&((struct sign_hash*)c)->sha); }
static void hash_update(const uECC_HashContext* c, const uint8_t* p, unsigned n) {
  sha256_update(&((struct sign_hash*)c)->sha, p, n);
}
static void hash_finish(const uECC_HashContext* c, uint8_t* p) { sha256_final(&((struct sign_hash*)c)->sha, p); }
static void digest(const uint8_t* p, size_t n, uint8_t out[32]) {
  SHA256_CTX s; sha256_init(&s); sha256_update(&s, p, n); sha256_final(&s, out); sign_wipe(&s, sizeof(s));
}
void sign_wipe(void* p, size_t n) {
  volatile uint8_t* v = (volatile uint8_t*)p;
  while (n--) *v++ = 0;
}
int sign_derive_key(const uint8_t* material, size_t n, uint8_t priv[32], uint8_t pub[64]) {
  unsigned i;
  /* Never fall back to Host /dev/urandom. The board's entropy and boot root
   * still need production validation. Deterministic signing lacks blinding. */
  uECC_set_rng(NULL);
  for (i = 0; i < 256; ++i) {
    SHA256_CTX s;
    uint8_t counter = (uint8_t)i;
    static const uint8_t domain[] = "keystone-transit-benchmark-p256-v1";
    sha256_init(&s); sha256_update(&s, domain, sizeof(domain));
    sha256_update(&s, material, n); sha256_update(&s, &counter, 1);
    sha256_final(&s, priv); sign_wipe(&s, sizeof(s));
    if (uECC_compute_public_key(priv, pub, uECC_secp256r1())) return 1;
  }
  sign_wipe(priv, 32); return 0;
}
int sign_message(const uint8_t priv[32], const uint8_t* p, size_t n, uint8_t sig[64]) {
  uint8_t hash[32];
  struct sign_hash h;
  int ok;
  memset(&h, 0, sizeof(h));
  h.base.init_hash = hash_init; h.base.update_hash = hash_update; h.base.finish_hash = hash_finish;
  h.base.block_size = 64; h.base.result_size = 32; h.base.tmp = h.scratch;
  uECC_set_rng(NULL);
  digest(p, n, hash);
  ok = uECC_sign_deterministic(priv, hash, sizeof(hash), &h.base, sig, uECC_secp256r1());
  sign_wipe(hash, sizeof(hash)); sign_wipe(&h, sizeof(h)); return ok;
}
int sign_verify(const uint8_t pub[64], const uint8_t* p, size_t n, const uint8_t sig[64]) {
  uint8_t hash[32];
  digest(p, n, hash);
  return uECC_valid_public_key(pub, uECC_secp256r1()) &&
      uECC_verify(pub, hash, sizeof(hash), sig, uECC_secp256r1());
}
