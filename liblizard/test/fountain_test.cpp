// LIZARD's Wirehair V3 packet contract, including the sender and receiver.
#include "xfer_tx.h"
#include "xfer_rx_core.h"
#include "store.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <memory>
#include <vector>

namespace {
using namespace lizard;
using Bytes = std::vector<uint8_t>;
constexpr unsigned T = XFER_PAYLOAD;
void require(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "Wirehair V3 test failed: %s\n", what);
    std::exit(1);
  }
}
Bytes source(size_t len) {
  Bytes b(len);
  uint32_t s = 7;
  for (auto& x : b) {
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    x = static_cast<uint8_t>(s);
  }
  return b;
}

void packets(size_t len) {
  const auto data = source(len);
  const auto k = xfer_symbols(len);
  std::unique_ptr<wh_plan_t, decltype(&wh_plan_free)> plan(k > 1 ? wh_plan_new(len) : nullptr, wh_plan_free);
  require(k == 1 || plan, "plan");
  std::unique_ptr<wh_enc_t, decltype(&wh_enc_free)> enc(wh_enc_new(data.data(), len, plan.get()), wh_enc_free);
  require(enc != nullptr, "encoder");
  std::array<uint8_t, T> one{};
  const uint32_t ids[] = {0, k - 1, k, k + 1, 0xffffffu, 0x1000000u, 0x80000000u, UINT32_MAX, 0};
  Bytes batch(std::size(ids) * XFER_BLOCK, 0xab);
  require(!wh_enc_batch(enc.get(), ids, std::size(ids), batch.data(), XFER_BLOCK), "mixed batch");
  for (size_t i = 0; i < std::size(ids); ++i) {
    auto* record = batch.data() + i * XFER_BLOCK;
    require(!wh_enc_symbol(enc.get(), ids[i], one.data()) && !std::memcmp(record, one.data(), T), "batch equality");
    require(std::all_of(record + T, record + XFER_BLOCK, [](uint8_t b) { return b == 0xab; }), "stride padding");
    if (ids[i] < k || k == 1) {
      const size_t offset = k == 1 ? 0 : size_t(ids[i]) * T;
      const size_t n = std::min<size_t>(len - offset, T);
      require(!std::memcmp(one.data(), data.data() + offset, n) &&
              std::all_of(one.begin() + n, one.end(), [](uint8_t b) { return b == 0; }), "systematic or repeated payload");
    }
  }
  uint32_t tab[WH_GPU_WORDS];
  const auto rows = wh_gpu_plan(len, tab);
  {
    Bytes gpu(size_t(rows) * 384);
    require(rows && !wh_gpu_rows(enc.get(), gpu.data(), rows, 384), "GPU row export");
    if (k > UINT16_MAX) require(rows > UINT16_MAX, "wide GPU plan");
  }
  for (bool external : {false, true}) {
    Bytes out(size_t(k) * T);
    std::unique_ptr<wh_dec_t, decltype(&wh_dec_free)> dec(wh_dec_new(len, external ? out.data() : nullptr), wh_dec_free);
    require(dec && wh_dec_recover(dec.get(), out.data()) < 0, "incomplete decoder");
    int rc = 0;
    for (uint32_t i = 0; i < k + 16 && !rc; ++i) {
      const uint32_t id = external ? XFER_ESI_MASK - i : k - i - 1;
      require(!wh_enc_symbol(enc.get(), id, one.data()), "packet");
      rc = wh_dec_add(dec.get(), id, one.data());
      require(rc >= 0, "ingest");
      if (!i && k > 1) require(!wh_dec_add(dec.get(), id, one.data()), "duplicate");
    }
    require(rc == 1 && !wh_dec_recover(dec.get(), out.data()) && std::equal(data.begin(), data.end(), out.begin()), "recovery");
  }
}

void highIds() {
  const auto data = source(4 * T);
  XferTx tx(data.data(), data.size(), "wide.bin");
  tx.waitMade();
  XferRxCore rx(memoryStore(0));
  XferJudge judge;
  uint8_t packet[XFER_BLOCK];
  auto deliver = [&](const uint8_t* block) { rx.block(block); };
  const xfer_id_t header = XFER_ID_HEADER;
  tx.blocks(&header, 1, packet);
  judge.take(packet, deliver);
  // All repairs share the low 24 bits. A truncated store or distinct-ID
  // count would leave the receiver with only one usable packet.
  for (uint32_t s : {UINT32_MAX, 0xffffffu, 0x80ffffffu, 0x01ffffffu, 0x7fffffffu, 0x02ffffffu, 0x10ffffffu, 0x03ffffffu}) {
    const xfer_id_t id = xfer_id(0, s);
    require(tx.blocks(&id, 1, packet) == 1 && xfer_id_get(packet) == id && xfer_toi_get(packet) == tx.toi(), "wide packet");
    require(judge.take(packet, deliver) && !judge.take(packet, deliver), "deduplication uses all 32 bits");
  }
  require(rx.data() && *rx.data() == data, "recovery from wide packet IDs");
}

void extra() {
  // Wirehair v3.0.2 reference vector class3_double_needmore_k_plus_2.
  const auto data = source(4 * T);
  XferTx tx(data.data(), data.size(), "rank.bin");
  tx.waitMade();
  XferRxCore rx(memoryStore(0));
  XferProgress p;
  for (uint32_t id : {16141u, 26352u, 14771u, 4u, 27882u, 5u}) {
    xfer_id_t ids[] = {XFER_ID_HEADER, xfer_id(0, id)};
    uint8_t blocks[2 * XFER_BLOCK];
    require(tx.blocks(ids, 2, blocks) == 1, "header and repair");
    rx.block(blocks);
    rx.block(blocks + XFER_BLOCK);
    rx.progress(p);
    require(p.done == (id == 5) && p.rejected == 0, "decoder waits through K+1");
  }
  require(p.over == 1 && rx.data() && *rx.data() == data, "K+2 completes the same solve");
}

// Compare the spill path, batched frames and a single-packet encoder over
// multiple cycles, including a one-byte tail and a shared full-chunk plan.
void frames() {
  const auto data = source((2u << 18) + 1);
  XferTx tx(data.data(), data.size(), "test", 18);
  XferTx disk(data.data(), data.size(), "test", 18, ".");
  require(disk.reseed(tx.seed()), "schedule");
  tx.waitMade();
  disk.waitMade();
  require(tx.fault().empty() && disk.fault().empty(), "file encoders");
  XferRxCore rx(memoryStore(0));
  constexpr int n = 37;
  xfer_id_t a[n], b[n];
  Bytes packet(n * XFER_BLOCK), spilled(packet.size()), ref(T);
  for (int frame = 0; frame < 96; ++frame) {
    tx.frameIds(a, n);
    disk.frameIds(b, n);
    require(std::equal(a, a + n, b), "spill schedule");
    require(tx.blocks(a, n, packet.data()) == disk.blocks(b, n, spilled.data()) && packet == spilled, "spill bytes");
    for (int j = 0; j < n; ++j) {
      tx.block(a[j], ref.data());
      const auto* record = packet.data() + j * XFER_BLOCK;
      require(xfer_id_get(record) == a[j], "frame preserves packet and chunk IDs");
      require(!std::memcmp(record + XFER_ID_BYTES, ref.data(), T), "single and batched packets");
      if (frame % 4) rx.block(record);
    }
  }
  require(rx.data() && *rx.data() == data, "file reconstructed after loss");
}
// A cycle has exactly one visit per full chunk per round, plus the
// normalized short-chunk weight, even when a frame straddles its end.
void schedule() {
  for (unsigned tail : {1u, 1u << 17, 1u << 18}) {
    const auto file = source((3u << 18) + tail);
    XferTx tx(file.data(), file.size(), "order.bin", 18);
    require(tx.reseed(0x76204a94u), "seed before scheduling");
    tx.waitMade();
    const uint32_t last = tail == 1 ? 64 : tail == (1u << 17) ? 372 : 721;
    const uint32_t cycle = 3 * 721 + last;
    std::vector<xfer_id_t> packets;
    const uint32_t sizes[] = {0, 1, 2, 17, 73, 256, 767, 768};
    for (size_t f = 0; packets.size() < 5 * cycle; ++f) {
      uint32_t n = std::min<uint32_t>(sizes[f % std::size(sizes)], 5 * cycle - packets.size());
      const auto plan = tx.reserveFrame(n);
      uint32_t data = 0;
      for (uint32_t i = 0; i < n; ++i) {
        const auto id = plan.id(i);
        if (id == XFER_ID_HEADER) continue;
        require(xfer_id_sbn(id) < 4, "scheduled chunk in bounds");
        packets.push_back(id);
        ++data;
      }
      require(data == plan.data && n - data <= 1, "frame accounting");
    }
    std::sort(packets.begin(), packets.end());
    require(std::adjacent_find(packets.begin(), packets.end()) == packets.end(), "no repeated IDs within a pass");
    std::array<unsigned, 4> visits{};
    for (auto id : packets) ++visits[xfer_id_sbn(id)];
    require(visits == std::array<unsigned,4>{3605,3605,3605,5 * last}, "weighted visits across variable frames");
  }
}
}  // namespace

int main() {
  require(!wh_dec_new(0, nullptr) && !wh_dec_new((1u << 26) + 1, nullptr), "chunk bounds");
  for (unsigned len : {1u, T, T + 1, 2*T, 32*T, 33*T, 1024*T, 1024*T + 1, 1u << 24, 1u << 25, 1u << 26}) packets(len);
  highIds();
  extra();
  frames();
  schedule();
}
