#include "gpu_schedule.h"
#include "wg.h"
#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace lizard {
static_assert(refresh::MAX < 32, "a refresh mask fits one word");
RefreshLayout::RefreshLayout(const std::vector<int>& places, int codes) {
  slots = uint32_t(places.size()) * codes;
  for (int d : places) delays = std::max(delays, uint32_t(refresh::clampDelay(d)));
  words.push_back(delays);
  if (delays == 1) {
    counts[0] = slots;
    return;
  }
  words.reserve(1 + slots * (1 + delays));
  for (int c = 0; c < codes; ++c) for (int d : places) {
    const unsigned col = refresh::clampDelay(d) - 1;
    words.push_back(1u << col);
    words.insert(words.end(), counts.begin(), counts.begin() + delays);
    ++counts[col];
  }
}
uint32_t RefreshLayout::fresh(uint64_t seq, bool before, uint32_t& due) const {
  if (!before || delays == 1) {
    due = UINT32_MAX;
    return slots;
  }
  uint32_t n = 0;
  due = 0;
  for (uint32_t d = 0; d < delays; ++d) if (counts[d] && refresh::due(d + 1, seq)) {
    due |= 1u << d;
    n += counts[d];
  }
  return n;
}

GpuSchedule::GpuSchedule(wg::Device& device, const std::string& assets, uint32_t slots, uint32_t frames)
    : dev_(device), slots_(slots), capacity_(frames) {
  bgl_ = dev_.createBindGroupLayout({wg::Bind::RO, wg::Bind::RO, wg::Bind::RW, wg::Bind::RW}, "packet schedule");
  pipe_ = dev_.createPipeline(wg::readModule(assets, "send_schedule"), bgl_, "", "packet schedule");
  frames_ = dev_.createBuffer(sizeof(PacketFrame) * frames, wg::STORAGE | wg::COPY_DST, "packet frames", false);
  pattern_ = dev_.createBuffer(std::max<uint32_t>(XFER_BLOCK, 4 * (1 + slots * (refresh::MAX + 1))), wg::STORAGE | wg::COPY_DST, "refresh layout", false);
  history_ = dev_.createBuffer(8 * slots, wg::STORAGE, "held IDs", false);
  ids_ = dev_.createBuffer(8 * slots * frames, wg::STORAGE | wg::COPY_SRC, "scheduled IDs", false);
}

void GpuSchedule::headers(wg::Encoder& e, const XferTx& tx, const std::shared_ptr<wg::Buffer>& out, uint32_t count) {
  // Header-only batches precede every use of the refresh table. Keep this
  // binding alive until reconfiguration even if data starts mid-flight.
  if (!headerGroup_) {
    uint8_t header[XFER_BLOCK];
    xfer_id_put(header, XFER_ID_HEADER);
    xfer_toi_put(header, tx.headerToi());
    std::memcpy(header + XFER_ID_BYTES, tx.header(), XFER_PAYLOAD);
    dev_.writeBuffer(*pattern_, 0, header, sizeof header);
    headerGroup_ = dev_.createBindGroup(bgl_, {frames_, pattern_, history_, out});
  }
  const uint32_t size = slots_ | (count << 16) | 0x40000000u;
  dev_.writeBuffer(*frames_, offsetof(PacketFrame, size), &size, sizeof size);
  e.setPipeline(*pipe_);
  e.setBindGroup(*headerGroup_);
  e.dispatch(slots_ * count);
}

void GpuSchedule::record(wg::Encoder& e, const std::shared_ptr<const RefreshLayout>& layout,
                         PacketFrame* batch, uint32_t count, const std::shared_ptr<wg::Buffer>& testOut) {
  if (!count || count > capacity_ || slots_ != layout->slots) throw std::runtime_error("invalid GPU schedule dimensions");
  const auto& out = testOut ? testOut : ids_;
  if (lastOut_ != out) {
    group_ = dev_.createBindGroup(bgl_, {frames_, pattern_, history_, out});
    lastOut_ = out;
  }
  if (active_ != layout) {
    dev_.writeBuffer(*pattern_, 0, layout->words.data(), 4 * layout->words.size());
    active_ = layout;
  }
  // With all slots fresh, one descriptor covers the entire batch. Limit
  // the relative slot index so multiplying by rounds fits a shader uint.
  const bool compact = layout->delays == 1 && slots_ * count <= 16384;
  batch[0].size = slots_ | (count << 16) | (compact ? 0x80000000u : 0u);
  dev_.writeBuffer(*frames_, 0, batch, (compact ? 1 : count) * sizeof(PacketFrame));
  e.setPipeline(*pipe_);
  e.setBindGroup(*group_);
  const uint32_t lanes = layout->delays == 1 ? slots_ * count : slots_;
  e.dispatch((lanes + 63) / 64);
}
}  // namespace lizard
