#ifndef KEYSTONE_TRANSIT_BENCH_CRYPTO_H
#define KEYSTONE_TRANSIT_BENCH_CRYPTO_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void sign_wipe(void* p, size_t n);
int sign_derive_key(const uint8_t* material, size_t n, uint8_t private_key[32], uint8_t public_key[64]);
int sign_message(const uint8_t private_key[32], const uint8_t* input, size_t n, uint8_t signature[64]);
int sign_verify(const uint8_t public_key[64], const uint8_t* input, size_t n, const uint8_t signature[64]);
#ifdef __cplusplus
}
#endif
#endif
