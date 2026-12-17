#include "crypto.h"
#include "../micro-ecc-master/uECC.h"
#include "../SHA-256/sha256.h"
#include <string.h>
#include "vendor/cjson/cJSON.h"

/* Public interoperability key for benchmark messages only, never a production key. */
static const uint8_t web_test_key[]="keystone-web-hmac-public-test-key-v1";
static void web_hmac(const uint8_t* input,size_t n,uint8_t out[32]) {
  uint8_t pad[64],inner[32]; SHA256_CTX s; size_t i;
  memset(pad,0,sizeof(pad)); memcpy(pad,web_test_key,sizeof(web_test_key)-1);
  for(i=0;i<64;++i) pad[i]^=0x36;
  sha256_init(&s); sha256_update(&s,pad,64); sha256_update(&s,input,n); sha256_final(&s,inner);
  for(i=0;i<64;++i) pad[i]^=0x36^0x5c;
  sha256_init(&s); sha256_update(&s,pad,64); sha256_update(&s,inner,32); sha256_final(&s,out);
  sign_wipe(&s,sizeof(s)); sign_wipe(inner,sizeof(inner)); sign_wipe(pad,sizeof(pad));
}
/* Each Worker is sequential; a bounded private arena avoids enclave heap mapping assumptions. */
static union { uint64_t align; uint8_t bytes[512]; } web_json_arena;
static size_t web_json_used;
static void* web_json_alloc(size_t n) {
  size_t aligned=(n+7)&~(size_t)7;
  if(n>sizeof(web_json_arena.bytes) || aligned>sizeof(web_json_arena.bytes)-web_json_used) return NULL;
  void* p=web_json_arena.bytes+web_json_used; web_json_used+=aligned; return p;
}
static void web_json_free(void* p) { (void)p; }
int sign_execute(const uint8_t priv[32],const uint8_t pub[64],const struct sign_request* req,struct sign_response* out) {
  int kind=sign_request_kind(req);
  memset(out->public_key,0,64); memset(out->signature,0,64);
  if(!sign_request_valid(req,req->id)) return 0;
  if(kind==0) {
    memcpy(out->public_key,pub,64);
    return sign_message(priv,req->input,req->input_size,out->signature);
  }
  if(kind==1) {
    uint8_t tag[32]; unsigned i; volatile unsigned different=0;
    web_hmac(req->input,256,tag);
    for(i=0;i<32;++i) different |= tag[i]^req->input[256+i];
    out->signature[0]=different==0; sign_wipe(tag,sizeof(tag)); return 1;
  }
  if(kind==2) {
    cJSON_Hooks hooks={web_json_alloc,web_json_free}; int ok;
    web_json_used=0; cJSON_InitHooks(&hooks);
    cJSON* object=cJSON_CreateObject();
    ok=object && cJSON_AddStringToObject(object,"message","Hello, World!") &&
       cJSON_PrintPreallocated(object,(char*)out->signature,64,0);
    cJSON_Delete(object); sign_wipe(&web_json_arena,sizeof(web_json_arena)); return ok;
  }
  return 0;
}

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
