#include "fountain.h"
extern "C" {
#include "xfer.h"
}
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <new>
#include <wirehair/wirehair.hpp>
#include "wh3_internal.hpp"

namespace wirehair::v3 {
const void* lizard_column_slots(const Wh3EncoderBase&) noexcept;
}

namespace {
constexpr uint32_t T = XFER_PAYLOAD;
constexpr uint64_t profile = 0x574856334b303032ULL;  // WHV3K002
static_assert(profile == WIREHAIR_V3_PROFILE_DEFAULT);
static_assert(((1u << XFER_LOG2_MAX) + T - 1) / T <= WIREHAIR_V3_MAX_BLOCKS);
constexpr uint32_t seed = 0;  // independent of the sender's 32-bit permutation
bool valid(size_t n) { return n && n <= (size_t{1} << XFER_LOG2_MAX); }
uint32_t symbols(size_t n) { return static_cast<uint32_t>((n + T - 1) / T); }
bool describe(size_t n, wirehair::Descriptor& d) {
  return wirehair_v3_descriptor_init(&d, profile, n, T, seed) == WirehairV3_Success;
}
}

struct wh_plan { wirehair::Plan plan; };
struct wh_enc {
  wirehair::Encoder codec;
  uint32_t k;
  std::array<uint8_t,T> single;
};
struct wh_dec {
  wirehair::Decoder codec;
  uint32_t k, len;
  bool done = false;
  uint8_t* external;
  std::array<uint8_t,T> single;
};

wh_plan_t* wh_plan_new(size_t len) {
  if (!valid(len) || len <= T) return nullptr;
  auto p = std::unique_ptr<wh_plan>(new(std::nothrow) wh_plan);
  WirehairV3PlanOptions opts{};
  opts.prefix_repair_cache = UINT32_MAX;  // shuffled IDs, no sequential prefix
  if (!p || p->plan.init(symbols(len), seed, opts, profile) != WirehairV3_Success) return nullptr;
  return p.release();
}
void wh_plan_free(wh_plan_t* p) { delete p; }

wh_enc_t* wh_enc_new(const uint8_t* data, size_t len, const wh_plan_t* plan) {
  if (!data || !valid(len)) return nullptr;
  auto e = std::unique_ptr<wh_enc>(new(std::nothrow) wh_enc);
  if (!e) return nullptr;
  e->k = symbols(len);
  if (e->k == 1) {
    std::memcpy(e->single.data(), data, len);
    std::memset(e->single.data()+len, 0, T-len);
  } else {
    // Tiny shared plans store a direct matrix instead of the solved rows
    // consumed by the GPU. The standalone encoder always materializes rows.
    const auto* shared = plan && e->k > wirehair::v3::WH3_DIRECT_W_MAX_K ? &plan->plan : nullptr;
    wirehair::Descriptor d{};
    if (!describe(len, d) || e->codec.init(d, {data,len}, {}, shared) != WirehairV3_Success) return nullptr;
  }
  return e.release();
}
void wh_enc_free(wh_enc_t* e) { delete e; }

int wh_enc_symbol(const wh_enc_t* e, uint32_t id, uint8_t* out) {
  if (!e || !out) return -1;
  if (e->k == 1) {
    std::memcpy(out, e->single.data(), T);
    return 0;
  }
  uint32_t written;
  if (e->codec.emit_packet(id, {out,T}, &written) != WirehairV3_Success) return -1;
  if (written < T) std::memset(out+written, 0, T-written);
  return 0;
}

int wh_enc_batch(const wh_enc_t* e, const uint32_t* ids, uint32_t n, uint8_t* out, size_t stride) {
  if (!e || !ids || !out || stride < T || n > SIZE_MAX/stride) return -1;
  for (uint32_t i=0; i<n;) {
    if (e->k == 1 || ids[i] < e->k) {
      if (wh_enc_symbol(e, ids[i], out+i*stride)) return -1;
      ++i;
      continue;
    }
    uint32_t j=i;
    while (j<n && ids[j]>=e->k) ++j;
    if (e->codec.emit_repairs({ids+i,j-i}, {out+i*stride,(j-i)*stride}, stride) != WirehairV3_Success) return -1;
    i=j;
  }
  return 0;
}

wh_dec_t* wh_dec_new(size_t len, uint8_t* output) {
  if (!valid(len)) return nullptr;
  auto d = std::unique_ptr<wh_dec>(new(std::nothrow) wh_dec);
  if (!d) return nullptr;
  d->len = static_cast<uint32_t>(len);
  d->k = symbols(len);
  d->external = output;
  if (d->k > 1) {
    wirehair::Descriptor desc{};
    WirehairV3DecoderOptions opts{};
    opts.max_extra_repairs = 1024;
    if (output) {
      opts.external_output_buf = output;
      opts.external_output_bytes = size_t(d->k)*T;
    }
    if (!describe(len, desc) || d->codec.init(desc, opts) != WirehairV3_Success) return nullptr;
  }
  return d.release();
}
void wh_dec_free(wh_dec_t* d) { delete d; }
int wh_dec_add(wh_dec_t* d, uint32_t id, const uint8_t* data) {
  if (!d || !data) return -1;
  if (d->done) return 1;
  if (d->k == 1) {
    std::memcpy(d->external ? d->external : d->single.data(), data, d->len);
  } else {
    const uint32_t size = id == d->k-1 ? d->len - (d->k-1)*T : T;
    const auto result = d->codec.push_packet(id, {data,size});
    if (result == WirehairV3_NeedMore) return 0;
    if (result != WirehairV3_Success) return -static_cast<int>(result);
  }
  d->done = true;
  return 1;
}
int wh_dec_recover(const wh_dec_t* d, uint8_t* out) {
  if (!d || !d->done || !out) return -1;
  if (d->external) {
    if (out != d->external) std::memcpy(out, d->external, d->len);
  } else if (d->k == 1) {
    std::memcpy(out, d->single.data(), d->len);
  } else {
    wirehair::View data;
    if (d->codec.message_view(data) != WirehairV3_Success || data.size() != d->len) return -1;
    std::memcpy(out, data.data(), data.size());
  }
  return 0;
}

uint32_t wh_gpu_plan(size_t len, uint32_t* tab) {
  using namespace wirehair::v3;
  if (!tab || !valid(len)) return 0;
  std::fill_n(tab, WH_GPU_WORDS, 0u);
  if (len <= T) return 1;
  Wh3PcParams pm{};
  // Each 12-bit half of a sampler draw times the bound must fit a uint32.
  if (!wh3_get_pc_params(symbols(len), &pm) || pm.n >= (1u << 20)) return 0;
  Wh3PrfKeys keys{};
  wh3_derive_prf_keys_konly(profile, seed, pm.k, *select_wh3_kernels(WirehairV3Isa_Auto), &keys);
  for (uint64_t key : {keys.sup_k0,keys.sup_k1}) {
    *tab++ = static_cast<uint32_t>(key);
    *tab++ = static_cast<uint32_t>(key >> 32);
  }
  // The shader implements these two WHV3K002 draw layouts only.
  const auto& r = pm.rule;
  if (!((r.max_supp_deg == 5 && r.draw_w == 24) || (r.max_supp_deg == 6 && r.draw_w == 20))) return 0;
  *tab++ = r.max_supp_deg;
  *tab++ = r.sel_t0;
  *tab++ = r.sel_t1;
  *tab++ = r.draw_w;
  for (unsigned a : {r.d0_a,r.d1_a,r.d2_a}) {
    for (unsigned i=0; i<r.max_supp_deg; ++i) {
      const uint32_t base = i < a ? 0 : pm.a;
      const uint32_t bound = (i < a ? pm.a - a : pm.p - r.max_supp_deg) + i + 1;
      tab[3*i] = base;
      tab[3*i+1] = bound;
      tab[3*i+2] = (1u<<r.draw_w) % bound;
    }
    tab += 18;
  }
  return pm.n;
}

int wh_gpu_rows(const wh_enc_t* enc, uint8_t* out, uint32_t count, size_t stride) {
  using namespace wirehair::v3;
  static_assert(T == 364);
  if (!enc || !out || stride < T || count > SIZE_MAX / stride) return -1;
  if (enc->k == 1) {
    if (count != 1) return -1;
    std::memcpy(out, enc->single.data(), T);
    std::memset(out+T, 0, stride-T);
    return 0;
  }
  const auto& e = *reinterpret_cast<const Wh3EncoderBase*>(enc->codec.native_handle());
  if (e.pm.n != count || e.use_direct_w || e.num_strips_64 != 6 || e.tail_bytes != 12) return -1;
  const auto* slots = lizard_column_slots(e);
  const auto* wide = e.use_u32 ? static_cast<const uint32_t*>(slots) : nullptr;
  const auto* narrow = e.use_u32 ? nullptr : static_cast<const uint16_t*>(slots);
  for (uint32_t i=0; i<count; ++i, out+=stride) {
    const uint32_t row = wide ? wide[i] : narrow ? narrow[i] : i;
    for (uint32_t s=0; s<6; ++s)
      std::memcpy(out+64*s, e.d_table_64+64*(s*count+row), s==5 ? 32 : 64);
    std::memcpy(out+352, &e.d_tail[row], 12);
    std::memset(out+T, 0, stride-T);
  }
  return 0;
}
