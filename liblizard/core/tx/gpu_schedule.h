#pragma once
#include "refresh.h"
#include "xfer_tx.h"
#include <array>
#include <memory>
#include <vector>

namespace wg { struct Buffer; struct BindGroupLayout; struct Pipeline; struct BindGroup; struct Device; struct Encoder; }

namespace lizard {

// Built once per change in refresh settings. A column counts the places
// before this slot that have the same delay. The GPU sums due columns to
// find a slot's rank among the frame's new packets, independently of peers.
struct RefreshLayout {
  explicit RefreshLayout(const std::vector<int>& places, int codes);
  uint32_t fresh(uint64_t seq, bool before, uint32_t& due) const;
  std::vector<uint32_t> words;
  std::array<uint32_t, refresh::MAX> counts{};
  uint32_t slots = 0, delays = 1;
};

class GpuSchedule {
 public:
  GpuSchedule(wg::Device& device, const std::string& assets, uint32_t slots, uint32_t frames);
  // Files use the scheduler's compact ID buffer. The test stream writes
  // three header words straight into the painter's BLOCKS buffer.
  // Until the rows are ready, broadcast only the constant session header.
  void headers(wg::Encoder& e, const XferTx& tx, const std::shared_ptr<wg::Buffer>& out, uint32_t count);
  void record(wg::Encoder& e, const std::shared_ptr<const RefreshLayout>& layout,
              PacketFrame* batch, uint32_t count, const std::shared_ptr<wg::Buffer>& testOut = {});
  const std::shared_ptr<wg::Buffer>& ids() const { return ids_; }
 private:
  wg::Device& dev_;
  uint32_t slots_, capacity_;
  std::shared_ptr<wg::BindGroupLayout> bgl_;
  std::shared_ptr<wg::Pipeline> pipe_;
  std::shared_ptr<wg::Buffer> frames_, pattern_, history_, ids_, lastOut_;
  std::shared_ptr<wg::BindGroup> group_, headerGroup_;
  std::shared_ptr<const RefreshLayout> active_;
};
}  // namespace lizard
