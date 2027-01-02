// CPU workers solve each source block once and upload its Wirehair V3 rows at 384-byte stride.
// Shared-memory devices receive the rows directly, discrete devices through staging slots.
// send_wh_blocks.slang samples and XORs the rows for each ID, writing directly to the painter's
// BLOCKS or returning payloads for the CPU painter. Continuous sends keep the IDs on the device.
// ai: Memory: the file's symbols must fit one buffer and a share of the device's memory (a quarter where the device
// ai: shares the system's, a half on a discrete one; create says why not), else the CPU's path (its spill past RAM).
// ai: Threads: create anywhere; put on any thread (a worker; on a discrete GPU it waits for a free slot and for its copy:
// ai: Device::copyOnQueue2, under the device's locks, its queue the presenter's too);
// ai: selfTest, blocks and host on the device's recording thread (wg.h) alone.
#pragma once
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

extern "C" {
#include "fountain.h"
#include "xfer.h"
}

namespace wg { struct Device; struct Buffer; struct BindGroupLayout; struct Pipeline; struct BindGroup; struct Encoder; }

namespace lizard {

class GpuStream {
 public:
  // ai: the file as the transfer cuts it: source blocks of sbBytes but the last, `controls` control payloads (the header)
  struct File { size_t length = 0, sbBytes = 0; uint32_t sourceBlocks = 0, controls = 0; };
  // ai: Throws std::runtime_error saying why the device cannot hold the file.
  static std::unique_ptr<GpuStream> create(wg::Device& dev, const std::string& assets, const File& file);
  ~GpuStream();
  GpuStream(const GpuStream&) = delete;
  GpuStream& operator=(const GpuStream&) = delete;

  // Before the first upload, compare GPU headers and payloads with the CPU
  // for source packets and repairs up to UINT32_MAX. A mismatch selects CPU encoding.
  std::string selfTest();
  // ai: Source block c solved (a worker's): its intermediate symbols written into SYM in place where the device shares the
  // ai: system's memory, else into a free slot (waiting for one), copied onto the device on its second queue and waited
  // ai: for. False where the stream stopped (its destructor). Throws where a copy failed, its own or another worker's
  // ai: (the first failure fails the stream: every put after throws its reason).
  bool put(uint32_t c, const wh_enc_t* enc);
  void stop();    // ai: a put waiting for a slot returns false, and every put after (the sender's teardown)
  bool done();    // ai: every source block's symbols on the device
  // Consume scheduled IDs directly on the device. The control payload
  // and high TOI words are constant for the lifetime of the transfer.
  void blocks(wg::Encoder& enc, const std::shared_ptr<wg::Buffer>& out, const std::shared_ptr<wg::Buffer>& scheduled,
              uint32_t n, const class XferTx& tx);
  // ai: The recording thread's, once done(): data ids' payloads (364 B each) into out, a submission of its own.
  void host(const xfer_id_t* ids, uint32_t n, uint8_t* out);
  uint64_t symbolBytes() const { return symBytes_; }

 private:
  explicit GpuStream(wg::Device& dev) : dev_(dev) {}
  // ai: the blocks' dispatch over a set of SYM, TAB and CHUNKS (the file's, or the self-test's) into out
  void record(wg::Encoder& enc, const std::shared_ptr<wg::Buffer>& sym, const std::shared_ptr<wg::Buffer>& tab, const std::shared_ptr<wg::Buffer>& sourceBlocks,
              const std::shared_ptr<wg::Buffer>& out, const std::shared_ptr<wg::Buffer>& idBuffer, uint32_t n, uint32_t ctl, uint32_t nsb, uint32_t controls);
  void ids(const uint8_t* blocks, uint32_t n, size_t stride);

  wg::Device& dev_;
  File f_;
  std::vector<uint32_t> idw_;   // ai: the ids as written
  uint32_t toiHi_[2] = {};      // ai: the file's TOI's high 32 bits and the session header's (bytes 8 to 11), PAR's words 4 and 5
  bool uma_ = false;            // ai: the device shares the system's memory: SYM host-visible, written in place
  std::once_flag symOnce_;      // ai: SYM made by the first worker
  uint64_t symBytes_ = 0;
  uint32_t lMax_ = 0, ctl_ = 0, total_ = 0;   // ai: total_: the source blocks on the device
  std::vector<uint32_t> base_, len_;   // ai: source block c's first symbol in SYM, its L
  std::shared_ptr<wg::BindGroupLayout> bgl_;
  std::shared_ptr<wg::Pipeline> pipe_;
  std::shared_ptr<wg::Buffer> sym_, tab_, sourceBlocks_, ids_, par_, out_, outRd_, lastSym_, lastOut_, lastIds_;
  std::shared_ptr<wg::BindGroup> group_;
  bool headerReady_ = false;
  // ai: the upload slots (host-visible, lMax_ symbols of 384 B each) and their source blocks (-1 free), the source blocks on the
  // ai: device, under mu_
  std::vector<std::shared_ptr<wg::Buffer>> slot_;
  std::vector<int64_t> slotOf_;
  uint32_t onDevice_ = 0;
  bool stop_ = false;
  std::string failed_;   // ai: the first copy's failure (put)
  std::mutex mu_;
  std::condition_variable cv_;
};

}  // namespace lizard
