// LIZARD's Wirehair V3 profile. All payloads occupy XFER_PAYLOAD bytes on
// the wire. The codec receives the actual length of the final original.
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct wh_enc wh_enc_t;
typedef struct wh_dec wh_dec_t;
typedef struct wh_plan wh_plan_t;

// Reusable immutable plan for full chunks of the same length.
wh_plan_t* wh_plan_new(size_t len);
void wh_plan_free(wh_plan_t* plan);
wh_enc_t* wh_enc_new(const uint8_t* data, size_t len, const wh_plan_t* plan);
void wh_enc_free(wh_enc_t* enc);
int wh_enc_symbol(const wh_enc_t* enc, uint32_t id, uint8_t* out);
int wh_enc_batch(const wh_enc_t* enc, const uint32_t* ids, uint32_t count, uint8_t* out, size_t stride);

// Optional output is ceil(len / XFER_PAYLOAD) whole packets and must outlive dec.
wh_dec_t* wh_dec_new(size_t len, uint8_t* output);
void wh_dec_free(wh_dec_t* dec);
// 0 needs more, 1 complete, negative for a rejected ID or codec error.
int wh_dec_add(wh_dec_t* dec, uint32_t id, const uint8_t* data);
int wh_dec_recover(const wh_dec_t* dec, uint8_t* out);

// The GPU uses one sampler table per chunk geometry. Each solved symbol
// occupies a full padded row. The one-packet profile has a single row.
// Two 64-bit keys, four rule words, then three alternatives of up to
// six draws. Each draw has a 32-bit base, bound and rejection threshold.
enum { WH_GPU_WORDS = 8 + 3 * 6 * 3 };
uint32_t wh_gpu_plan(size_t len, uint32_t words[WH_GPU_WORDS]);
int wh_gpu_rows(const wh_enc_t* enc, uint8_t* out, uint32_t count, size_t stride);
#ifdef __cplusplus
}
#endif
