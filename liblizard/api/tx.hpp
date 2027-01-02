// Private transfer handle shared by the C API and the web sender's
// packet scheduler. Ownership stays with liz_tx_free.
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include "xfer_tx.h"

struct liz_tx {
  std::vector<uint8_t> owned;
  std::unique_ptr<lizard::XferTx> x;   // ai: null for the test stream
  uint32_t next = 0;    // ai: the test stream's next bare id
  uint64_t toi = 1;     // ai: and its TOI (48 bits)
  bool made = false;    // ai: its first frame made (its TOI then fixed)
  uint64_t length = 0;
  std::vector<xfer_id_t> ids;
};
