// ai: The sender's blocks made on the GPU (gpu_stream.h), its kernel gpu/slang/src/send_wh_blocks.slang.
#include "gpu_stream.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <stdexcept>

#include "gpu_painter.h"
#include "xfer_tx.h"
#include "send_plan.h"
#include "wg.h"

namespace lizard {

namespace {
constexpr uint32_t T = XFER_PAYLOAD, SB = send::BLOCK_BYTES;
// ai: the upload slots: a source block's symbols each, the workers waiting for one while the recording thread copies
constexpr uint32_t SLOTS = 4;
std::string mb(uint64_t b) { return std::to_string((b + (1u << 19)) >> 20); }

struct Plan {
  std::array<uint32_t, WH_GPU_WORDS> tab{};
  uint32_t rows, k;
  explicit Plan(size_t len) : rows(wh_gpu_plan(len, tab.data())), k(xfer_symbols(len)) {
    if (!rows) throw std::runtime_error("no Wirehair V3 plan for " + std::to_string(len) + " bytes");
  }
};
std::vector<uint32_t> tabOf(const std::vector<Plan>& plans) {
  std::vector<uint32_t> tab;
  tab.reserve(WH_GPU_WORDS * plans.size());
  for (const auto& p : plans) tab.insert(tab.end(), p.tab.begin(), p.tab.end());
  return tab;
}
void spread(const wh_enc_t* enc, uint32_t rows, uint8_t* out) {
  if (wh_gpu_rows(enc, out, rows, SB)) throw std::runtime_error("invalid Wirehair V3 row layout");
}
}  // namespace

std::unique_ptr<GpuStream> GpuStream::create(wg::Device& d, const std::string& assets, const File& f) {
  if (!f.sourceBlocks || !f.sbBytes) throw std::runtime_error("no source blocks");
  checkSendTree(assets);
  std::unique_ptr<GpuStream> s(new GpuStream(d));
  s->f_ = f;
  // ai: row count for each source block (a file has at most two lengths: the full source blocks', a short last one's)
  std::map<size_t, uint32_t> planOf;
  std::vector<Plan> plans;
  std::vector<uint32_t> ch;
  uint64_t nsym = 0;
  s->total_ = f.sourceBlocks;
  for (uint32_t c = 0; c < s->total_; c++) {
    const size_t cl = std::min(f.sbBytes, f.length - size_t{c} * f.sbBytes);
    auto it = planOf.find(cl);
    if (it == planOf.end()) {
      it = planOf.emplace(cl, static_cast<uint32_t>(plans.size())).first;
      plans.emplace_back(cl);
    }
    const uint32_t L = plans[it->second].rows;
    s->base_.push_back(static_cast<uint32_t>(nsym));
    s->len_.push_back(L);
    s->lMax_ = std::max(s->lMax_, L);
    ch.insert(ch.end(), {static_cast<uint32_t>(nsym), it->second * WH_GPU_WORDS});
    nsym += L;
  }
  s->ctl_ = static_cast<uint32_t>(nsym);
  nsym += f.controls;
  s->symBytes_ = nsym * SB;
  // Integrated GPUs write directly to SYM. On discrete GPUs only one
  // staging slot per concurrent chunk can be in use.
  s->uma_ = d.kind != wg::Kind::Discrete;
  const uint32_t slotCount = s->uma_ ? 0 : std::min(SLOTS, s->total_);
  const uint64_t slots = uint64_t{slotCount} * s->lMax_ * SB;
  const wg::Limits& Lm = d.limits;
  const uint64_t range = std::min<uint64_t>(Lm.maxStorageBufferRange, Lm.maxBufferSize ? Lm.maxBufferSize : UINT64_MAX);
  // ai: the kernel indexes SYM's vec4u in 32 bits: 24 a symbol
  if (nsym * (SB / 16) >= (uint64_t{1} << 32) || s->symBytes_ > range)
    throw std::runtime_error("the file's symbols (" + mb(s->symBytes_) + " MB) pass the device's largest buffer (" + mb(range) + " MB)");
  // ai: a quarter of the memory where the device shares the system's (an integrated GPU, a phone's), a half on its own
  const uint64_t share = Lm.deviceLocalBytes / (d.kind == wg::Kind::Discrete ? 2 : 4);
  if (s->symBytes_ + slots > share) throw std::runtime_error("the file's symbols (" + mb(s->symBytes_) + " MB) pass the GPU's share of its memory (" + mb(share) + " MB)");
  s->bgl_ = d.createBindGroupLayout({wg::Bind::RO, wg::Bind::RO, wg::Bind::RO, wg::Bind::RO, wg::Bind::RW, wg::Bind::RO}, "wh blocks");
  s->pipe_ = d.createPipeline(wg::readModule(assets, "send_whBlocks"), s->bgl_, "", "wh blocks");
  // ai: SYM is made by the first worker (put): host-visible, zeroed by wg as a host buffer is, where the device shares
  // ai: the system's memory, which takes a while for a large file and is not the configuring thread's (a phone's main one)
  const auto up = [&](const std::vector<uint32_t>& v, const char* id) {
    auto b = d.createBuffer(std::max<size_t>(16, 4 * v.size()), wg::STORAGE | wg::COPY_DST, id, v.empty());
    d.upload(*b, 0, v.data(), 4 * v.size());
    return b;
  };
  s->tab_ = up(tabOf(plans), "wh TAB");
  s->sourceBlocks_ = up(ch, "wh CHUNKS");
  s->par_ = d.createBuffer(32, wg::STORAGE | wg::COPY_DST, "wh PAR", false);
  for (uint32_t i = 0; i < slotCount; i++) s->slot_.push_back(d.createBuffer(uint64_t{s->lMax_} * SB, wg::STORAGE | wg::MAP_WRITE, "wh SLOT", false));
  s->slotOf_.assign(s->slot_.size(), -1);
  return s;
}

GpuStream::~GpuStream() { stop(); }

void GpuStream::stop() {
  {
    std::lock_guard<std::mutex> l(mu_);
    stop_ = true;
  }
  cv_.notify_all();
}

// ai: Source block c (a worker's). Where the device shares the system's memory (a phone, an integrated GPU) SYM is host-visible
// ai: and the worker writes the source block's symbols straight into it: no copy and no wait (the GPU reads them in the encodes
// ai: after every source block was handed over; a host write is visible to a submission after it). On a discrete GPU, its
// ai: symbols into a free slot, then copied into SYM on the device's second queue (Device::copyOnQueue2: the receiver's
// ai: camera ingest takes that queue on its own device, a sender's is free), the copy waited for here and the slot
// ai: freed: the painting thread never touches the upload, and the copy runs beside the painting on the GPU (where the
// ai: family has one queue, queue2 is the queue and the copy goes in turn, under its lock as the ingest's does). Same
// ai: family, so SYM needs no ownership transfer; a data encode comes after every source block's copy finished (the
// ai: transfer names no data block before every sink returned), and wg begins every command buffer with a barrier.
bool GpuStream::put(uint32_t c, const wh_enc_t* enc) {
  if (c >= total_) throw std::runtime_error("source block index out of range");
  auto& d = dev_;
  std::call_once(symOnce_, [&] { sym_ = d.createBuffer(symBytes_, wg::STORAGE | (uma_ ? wg::MAP_WRITE : wg::COPY_DST), "wh SYM", false); });
  if (!sym_) throw std::runtime_error("no SYM");
  if (uma_) {
    {
      std::lock_guard<std::mutex> l(mu_);
      if (stop_) return false;
    }
    spread(enc, len_[c], sym_->mapped + uint64_t{base_[c]} * SB);
    std::lock_guard<std::mutex> l(mu_);
    onDevice_++;
    return true;
  }
  size_t s;
  {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait(l, [&] { return stop_ || !failed_.empty() || std::find(slotOf_.begin(), slotOf_.end(), -1) != slotOf_.end(); });
    if (stop_) return false;
    if (!failed_.empty()) throw std::runtime_error(failed_);
    s = static_cast<size_t>(std::find(slotOf_.begin(), slotOf_.end(), -1) - slotOf_.begin());
    slotOf_[s] = c;
  }
  try {
    spread(enc, len_[c], slot_[s]->mapped);
    d.copyOnQueue2(*slot_[s], 0, *sym_, uint64_t{base_[c]} * SB, uint64_t{len_[c]} * SB);
  } catch (const std::exception& e) {
    // ai: a copy that failed fails the stream: every put waiting for a slot, and every put after, throws its reason, so
    // ai: the transfer's fault reaches the sender (until 2026-11-17 the slot was lost and nothing else knew: four lost,
    // ai: the other workers waited for one for ever and the send hung). The slot stays taken: a copy submitted and not
    // ai: finished may still read it (wg's rule for a hung submit).
    {
      std::lock_guard<std::mutex> l(mu_);
      if (failed_.empty()) failed_ = e.what();
    }
    cv_.notify_all();
    throw;
  }
  {
    std::lock_guard<std::mutex> l(mu_);
    slotOf_[s] = -1;
    onDevice_++;
  }
  cv_.notify_all();
  return true;
}

bool GpuStream::done() {
  std::lock_guard<std::mutex> l(mu_);
  return onDevice_ == total_;
}

// Only the self-test and CPU painter readback need explicit host IDs.
// Both wait for completion before the scratch buffer can grow.
void GpuStream::ids(const uint8_t* bl, uint32_t n, size_t stride) {
  auto& d = dev_;
  if (!ids_ || ids_->size < 8ull * n) {
    ids_ = d.createBuffer(8ull * n, wg::STORAGE | wg::COPY_DST, "wh IDS", false);
    group_.reset();
  }
  idw_.resize(2 * size_t{n});
  uint32_t* ip = idw_.data();
  for (uint32_t i = 0; i < n; i++) {
    const uint8_t* p = bl + i * stride;
    const xfer_id_t id = xfer_id_get(p);
    const xfer_toi_t toi = xfer_toi_get(p);
    // The GPU receives the first eight wire bytes per packet. The last
    // four bytes are shared by all packets of the file or session.
    ip[2 * i] = xfer_id_esi(id);
    ip[2 * i + 1] = xfer_id_sbn(id) | (uint32_t(toi) << 16);
    toiHi_[xfer_id_sbn(id) == XFER_CONTROL] = uint32_t(toi >> 16);
  }
  d.writeBuffer(*ids_, 0, idw_.data(), 8ull * n);
}

void GpuStream::record(wg::Encoder& enc, const std::shared_ptr<wg::Buffer>& sym, const std::shared_ptr<wg::Buffer>& tab, const std::shared_ptr<wg::Buffer>& sourceBlocks,
                       const std::shared_ptr<wg::Buffer>& out, const std::shared_ptr<wg::Buffer>& idBuffer, uint32_t n, uint32_t ctl, uint32_t nsb, uint32_t controls) {
  if (!group_ || out != lastOut_ || sym != lastSym_ || idBuffer != lastIds_) {
    group_ = dev_.createBindGroup(bgl_, {sym, idBuffer, tab, sourceBlocks, out, par_});
    lastIds_ = idBuffer;
    lastOut_ = out;
    lastSym_ = sym;
  }
  const uint32_t pb[8] = {n, ctl, nsb, controls, toiHi_[0], toiHi_[1], 0, 0};
  dev_.writeBuffer(*par_, 0, pb, sizeof pb);
  enc.setPipeline(*pipe_);
  enc.setBindGroup(*group_);
  enc.dispatch((n + 1) / 2);
}

void GpuStream::blocks(wg::Encoder& enc, const std::shared_ptr<wg::Buffer>& out, const std::shared_ptr<wg::Buffer>& scheduled,
                       uint32_t n, const XferTx& tx) {
  if (!headerReady_) {
    if (!done()) throw std::runtime_error("GPU packet scheduled before row upload");
    uint8_t row[SB] = {};
    std::memcpy(row, tx.header(), XFER_PAYLOAD);
    dev_.writeBuffer(*sym_, uint64_t{ctl_} * SB, row, SB);
    headerReady_ = true;
  }
  toiHi_[0] = uint32_t(tx.toi() >> 16);
  toiHi_[1] = uint32_t(tx.headerToi() >> 16);
  record(enc, sym_, tab_, sourceBlocks_, out, scheduled, n, ctl_, total_, f_.controls);
}

void GpuStream::host(const xfer_id_t* idv, uint32_t n, uint8_t* out) {
  if (!n) return;
  if (!done()) throw std::runtime_error("a data block named before every source block's symbols were on the device");
  auto& d = dev_;
  if (!out_ || out_->size < uint64_t{SB} * n) {
    out_ = d.createBuffer(uint64_t{SB} * n, wg::STORAGE | wg::COPY_SRC, "wh OUT", false);
    outRd_ = d.createBuffer(uint64_t{SB} * n, wg::MAP_READ | wg::COPY_DST, "wh OUT read");
  }
  std::vector<uint8_t> bl(size_t{n} * XFER_ID_BYTES);
  for (uint32_t i = 0; i < n; i++) {
    if (xfer_id_sbn(idv[i]) == XFER_CONTROL) throw std::runtime_error("host() makes data blocks alone");
    xfer_id_put(bl.data() + size_t{i} * XFER_ID_BYTES, idv[i]);
  }
  ids(bl.data(), n, XFER_ID_BYTES);
  auto e = d.encoder();
  e.beginComputePass();
  record(e, sym_, tab_, sourceBlocks_, out_, ids_, n, ctl_, total_, f_.controls);
  e.endPass();
  e.copyBufferToBuffer(*out_, 0, *outRd_, 0, uint64_t{SB} * n);
  d.submit(e)->wait();
  const uint8_t* r = d.read(*outRd_, 0, uint64_t{SB} * n);
  for (uint32_t i = 0; i < n; i++) std::memcpy(out + size_t{i} * T, r + size_t{i} * SB + XFER_ID_BYTES, T);
}

std::string GpuStream::selfTest() {
  try {
    auto& d = dev_;
    // Exercise the six- and five-column samplers, including the last short original.
    for (size_t bytes : {100000u, 372737u}) {
      std::vector<uint8_t> data(bytes);
      std::mt19937 g(7);
      for (auto& b : data) b = static_cast<uint8_t>(g());
      std::unique_ptr<wh_enc_t, void (*)(wh_enc_t*)> enc(wh_enc_new(data.data(), data.size(), nullptr), wh_enc_free);
      if (!enc) return "the self-test's encoder";
      const Plan q(data.size());
      std::vector<uint8_t> sym(size_t{q.rows} * SB);
      spread(enc.get(), q.rows, sym.data());
      auto symB = d.createBuffer(sym.size(), wg::STORAGE | wg::COPY_DST, "wh SELF SYM", false);
      d.upload(*symB, 0, sym.data(), sym.size());
      const std::vector<uint32_t> tab = tabOf({q}), ch = {0, 0};
      auto tabB = d.createBuffer(4 * tab.size(), wg::STORAGE | wg::COPY_DST, "wh SELF TAB", false);
      d.upload(*tabB, 0, tab.data(), 4 * tab.size());
      auto chB = d.createBuffer(8, wg::STORAGE | wg::COPY_DST, "wh SELF CHUNKS", false);
      d.upload(*chB, 0, ch.data(), 8);
      // ai: the first source symbols, the last, K, K + 1 and on, the old boundary and the full 32-bit range
      std::vector<xfer_id_t> esi;
      for (uint32_t k = 0; k < 64; k++) esi.push_back(xfer_id(0, k));
      for (uint32_t k : {q.k - 1, q.k, q.k + 1, q.k + 1000, 0xffffffu, 0x1000000u, 0x80000000u, UINT32_MAX}) esi.push_back(xfer_id(0, k));
      const uint32_t n = static_cast<uint32_t>(esi.size());
      std::vector<uint8_t> bl(size_t{n} * XFER_ID_BYTES);
      for (uint32_t i = 0; i < n; i++) {
        auto* packet = bl.data() + size_t{i} * XFER_ID_BYTES;
        xfer_id_put(packet, esi[i]);
        xfer_toi_put(packet, 0xfedcba987654ull);
      }
      ids(bl.data(), n, XFER_ID_BYTES);
      auto outB = d.createBuffer(uint64_t{SB} * n, wg::STORAGE | wg::COPY_SRC, "wh SELF OUT", false);
      auto rd = d.createBuffer(uint64_t{SB} * n, wg::MAP_READ | wg::COPY_DST, "wh SELF read");
      auto e = d.encoder();
      e.beginComputePass();
      record(e, symB, tabB, chB, outB, ids_, n, 0, 1, 0);
      e.endPass();
      e.copyBufferToBuffer(*outB, 0, *rd, 0, uint64_t{SB} * n);
      d.submit(e)->wait();
      group_.reset();   // ai: its group named the self-test's buffers
      const uint8_t* r = d.read(*rd, 0, uint64_t{SB} * n);
      uint8_t want[T];
      uint32_t bad = 0;
      for (uint32_t i = 0; i < n; i++) {
        if (wh_enc_symbol(enc.get(), xfer_id_esi(esi[i]), want)) return "Wirehair V3 self-test packet";
        bad += std::memcmp(want, r + size_t{i} * SB + XFER_ID_BYTES, T) != 0 || std::memcmp(bl.data() + size_t{i} * XFER_ID_BYTES, r + size_t{i} * SB, XFER_ID_BYTES) != 0;
      }
      if (bad) return "Wirehair V3 GPU mismatch (" + std::to_string(bad) + " of " + std::to_string(n) + ")";
    }
    return "";
  } catch (const std::exception& x) {
    return std::string("the GPU's Wirehair V3 blocks: ") + x.what();
  }
}

}  // namespace lizard
