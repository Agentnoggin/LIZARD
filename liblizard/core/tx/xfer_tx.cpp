// ai: The transfer's sending end (xfer_tx.h): every sender's, the web's too since 2026-11-25 (its JS twin, sim/xfer.mjs
// ai: XferSender and Carousel, line for line until then, deleted).
#include "xfer_tx.h"

#include <algorithm>
#include <set>
#include <atomic>
#include <chrono>
#include <cmath>
#include <numeric>
#include <random>
#include <cstring>
#include <mutex>
#include <new>
#include <stdexcept>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#elif defined(__linux__)
#include <sched.h>
#include <unistd.h>
#include <fstream>
#endif
#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#include <cstdlib>
#endif

extern "C" {
#include "xfer.h"
}

// ai: Threads: natively, and in a wasm build made with them (-pthread: the web's threaded module, Emscripten's pthreads
// ai: over one shared heap, 2026-11-25); the plain wasm module has none, and makes every source block on the caller's thread
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
#define LIZ_TX_THREADS 1
#endif

namespace lizard {

namespace {
constexpr uint32_t PAYLOAD = XFER_PAYLOAD;
constexpr uint32_t CONTROL = XFER_CONTROL, CONTROL_EVERY = 189;   // ai: (63 until 2026-11-21, with the manifest)
uint32_t mix32(uint32_t x) { x ^= x >> 16; x *= 0x85ebca6bu; x ^= x >> 13; x *= 0xc2b2ae35u; x ^= x >> 16; return x; }
// Each pass permutes all 32-bit IDs with four Feistel rounds on 16-bit halves.
// A fresh pass key changes the order when a looping broadcast wraps. The
// reverse permutation locates the requested packet in the disk spill.
uint32_t passKey(uint32_t sbKey, uint64_t pass) { return mix32(sbKey ^ mix32(static_cast<uint32_t>(pass) * 0x85ebca6bu + 0x27d4eb2fu)); }
uint32_t shuffle32(uint32_t key, uint32_t k) {
  uint32_t l = k >> 16, r = k & 0xffffu;
  for (uint32_t i = 0; i < 4; i++) {
    const uint32_t t = r;
    r = l ^ (mix32(key ^ i * 0x9e3779b9u ^ r) & 0xffffu);
    l = t;
  }
  return l << 16 | r;
}
uint32_t unshuffle32(uint32_t key, uint32_t e) {
  uint32_t l = e >> 16, r = e & 0xffffu;
  for (uint32_t i = 4; i-- > 0;) {
    const uint32_t t = l;
    l = r ^ (mix32(key ^ i * 0x9e3779b9u ^ l) & 0xffffu);
    r = t;
  }
  return l << 16 | r;
}
uint32_t esiOf(uint32_t sbKey, uint64_t v) { return shuffle32(passKey(sbKey, v >> XFER_ESI_BITS), static_cast<uint32_t>(v)); }
// Permute the next power of two, walking past unused entries. Each round
// consists of bijections modulo that power, so the walk always returns to
// the requested range. Shared with send_schedule.slang.
uint32_t bounded(uint32_t x, uint32_t n, uint32_t key) {
  if (n <= 1) return 0;
  uint32_t mask = n - 1;
  mask |= mask >> 1; mask |= mask >> 2; mask |= mask >> 4;
  mask |= mask >> 8; mask |= mask >> 16;
  do {
    x = ((x ^ key) * 0x9e3779b1u) & mask;
    x ^= x >> 4;
    x = (x * 0x85ebca6bu + (key >> 16)) & mask;
    x ^= x >> 2;
    x = (x * 0xc2b2ae35u + (key >> 8)) & mask;
    x ^= x >> 1;
  } while (x >= n);
  return x;
}

// ai: The prepare's workers: one a physical core, not a hardware thread (2026-11-06, 1 GiB on the 9950X, 16 cores of
// ai: 2 threads: 16 workers 0.46 s random and 1.09 s compressible, 32 workers 0.62 and 1.18 s at twice the CPU time;
// ai: two source blocks' solves on one core's caches go slower than one). The hardware threads where the system
// ai: does not say; one in the plain wasm module. The threaded one: LIZ_CORES where its page sets it (a browser tells
// ai: hardwareConcurrency alone, its hardware threads; the page knows the architecture: lizard-web/send-worker.mjs), else
// ai: the hardware threads.
unsigned countCores() {
  unsigned n = 0;
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
  n = 1;
#elif defined(__EMSCRIPTEN__)
  const char* e = getenv("LIZ_CORES");
  n = e && *e ? static_cast<unsigned>(atoi(e)) : 0;
#elif defined(_WIN32)
  DWORD bytes = 0;
  GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &bytes);
  std::vector<uint8_t> b(bytes);
  if (bytes && GetLogicalProcessorInformationEx(RelationProcessorCore, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(b.data()), &bytes))
    for (DWORD o = 0; o < bytes; o += reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(b.data() + o)->Size) n++;
#elif defined(__APPLE__)
  int c = 0;
  size_t len = sizeof c;
  if (!sysctlbyname("hw.physicalcpu", &c, &len, nullptr, 0) && c > 0) n = static_cast<unsigned>(c);
#elif defined(__linux__)
  // Count only sibling sets available to this process, including under taskset.
  cpu_set_t allowed;
  const bool pinned = sched_getaffinity(0, sizeof allowed, &allowed) == 0;
  std::set<std::string> cores;
  const long conf = pinned ? CPU_SETSIZE : sysconf(_SC_NPROCESSORS_CONF);
  for (long i = 0; i < conf; i++) {
    if (pinned && !CPU_ISSET(i, &allowed)) continue;
    std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(i) + "/topology/thread_siblings_list");
    std::string list;
    if (f >> list) cores.insert(list);
  }
  n = static_cast<unsigned>(cores.size());
  if (!n && pinned) n = static_cast<unsigned>(CPU_COUNT(&allowed));
#endif
  return n ? n : std::max(1u, std::thread::hardware_concurrency());
}
// ai: the source block size's log2: the caller's, else xfer_sb_log2_for's for the length (XFER_LOG2_MAX past what it holds,
// ai: which the header then refuses)
int pickLog2(uint64_t length, int k) {
  if (k >= 0) return k;
  const int f = xfer_sb_log2_for(length);
  return f < 0 ? XFER_LOG2_MAX : f;
}
// ai: source block c's Wirehair V3 encoder over its own bytes (src/fountain.h)
wh_enc_t* encoderOf(const uint8_t* plain, size_t len, const wh_plan_t* plan) {
  wh_enc_t* e = wh_enc_new(plain, len, plan);
  if (!e) throw std::runtime_error("Wirehair V3 encoder initialization failed");
  return e;
}
// ai: The spill's file (xfer_tx.h): made in dir and unlinked at once (POSIX), deleted on close (Windows), `bytes` long;
// ai: -1 where it cannot be made. Reads and writes at an offset, whole or false. It grows 256 MiB at a time, `stopped`
// ai: asked between (std::runtime_error "cancelled", the file closed): a file system without holes writes the zeros
// ai: (2026-11-16: ecryptfs, about 0.9 s a GiB of the file sent, one call that could not be stopped).
void spillClose(intptr_t f);
intptr_t spillOpen(const std::string& dir, uint64_t bytes, const std::function<bool()>& stopped) {
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
  (void)dir; (void)bytes; (void)stopped;
  return -1;
#else
#if defined(_WIN32)
  static std::atomic<uint32_t> made{0};
  const std::string path = dir + "\\lizard-spill-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(made++) + ".tmp";
  const int wn = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
  std::wstring w(wn > 0 ? wn : 1, L'\0');
  if (wn > 0) MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, w.data(), wn);
  HANDLE h = CreateFileW(w.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                         FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  if (h == INVALID_HANDLE_VALUE) return -1;
  const intptr_t f = reinterpret_cast<intptr_t>(h);
  const auto grow = [h](uint64_t n) {
    LARGE_INTEGER at;
    at.QuadPart = static_cast<LONGLONG>(n);
    return SetFilePointerEx(h, at, nullptr, FILE_BEGIN) && SetEndOfFile(h);
  };
#else
  std::string path = dir + "/lizard-spill-XXXXXX";
  const int fd = mkstemp(path.data());
  if (fd < 0) return -1;
  unlink(path.c_str());
  const intptr_t f = fd;
  const auto grow = [fd](uint64_t n) { return ftruncate(fd, static_cast<off_t>(n)) == 0; };
#endif
  constexpr uint64_t STEP = uint64_t{1} << 28;
  for (uint64_t at = 0; at < bytes;) {
    if (stopped && stopped()) { spillClose(f); throw std::runtime_error("cancelled"); }
    at = std::min(bytes, at + STEP);
    if (!grow(at)) { spillClose(f); return -1; }
  }
  return f;
#endif
}
bool spillIo(intptr_t f, uint64_t at, uint8_t* p, size_t n, bool write) {
#if defined(_WIN32)
  while (n) {
    OVERLAPPED o{};
    o.Offset = static_cast<DWORD>(at);
    o.OffsetHigh = static_cast<DWORD>(at >> 32);
    DWORD done = 0;
    const DWORD want = static_cast<DWORD>(std::min<size_t>(n, 1u << 30));
    const BOOL ok = write ? WriteFile(reinterpret_cast<HANDLE>(f), p, want, &done, &o) : ReadFile(reinterpret_cast<HANDLE>(f), p, want, &done, &o);
    if (!ok || !done) return false;
    p += done; at += done; n -= done;
  }
  return true;
#else
  while (n) {
    const ssize_t k = write ? pwrite(static_cast<int>(f), p, n, static_cast<off_t>(at)) : pread(static_cast<int>(f), p, n, static_cast<off_t>(at));
    if (k <= 0) return false;
    p += k; at += static_cast<uint64_t>(k); n -= static_cast<size_t>(k);
  }
  return true;
#endif
}
void spillClose(intptr_t f) {
#if defined(_WIN32)
  CloseHandle(reinterpret_cast<HANDLE>(f));
#else
  close(static_cast<int>(f));
#endif
}
}  // namespace

unsigned physicalCores() {
  static const unsigned n = countCores();
  return n;
}

XferTx::XferTx(const uint8_t* data, size_t length, const std::string& name, int sbLog2, const std::string& spillDir,
               const std::function<bool()>& stopped, bool defer, uint8_t compression)
    : XferTx(data, Reader{}, length, name, sbLog2, spillDir, stopped, defer, compression) {}

XferTx::XferTx(Reader read, uint64_t length, const std::string& name, int sbLog2, const std::string& spillDir,
               const std::function<bool()>& stopped, bool defer, uint8_t compression)
    : XferTx(nullptr, std::move(read), length, name, sbLog2, spillDir, stopped, defer, compression) {}

const uint8_t* XferTx::bytesOf(uint32_t c, std::vector<uint8_t>& buf) const {
  const uint64_t at = uint64_t(c) * size_;
  if (data_) return data_ + at;
  buf.resize(len_[c]);
  if (!read_ || !read_(at, len_[c], buf.data())) throw std::runtime_error("the file could not be read at source block " + std::to_string(c));
  return buf.data();
}

XferTx::XferTx(const uint8_t* data, Reader read, uint64_t length, const std::string& name, int sbLog2, const std::string& spillDir,
               const std::function<bool()>& stopped, bool defer, uint8_t compression)
    : size_(size_t{1} << pickLog2(length, sbLog2)), length_(length), data_(data), read_(std::move(read)) {
  sbLog2 = pickLog2(length, sbLog2);
  xfer_header_t h{};
  if (xfer_header_init(&h, length, sbLog2)) throw std::runtime_error("the file is too large for source blocks of 2^" + std::to_string(sbLog2) + " bytes");
  const uint32_t C = static_cast<uint32_t>((length + size_ - 1) / size_);
  sourceBlocks_ = C;
  len_.resize(C); K_.resize(C); enc_.resize(C);
  for (uint32_t c = 0; c < C; c++) { len_[c] = size_t(std::min<uint64_t>(size_, length - uint64_t(c) * size_)); K_[c] = xfer_symbols(len_[c]); }
  if (C) {
    rounds_ = tailWeight_ = K_.front();
    if (K_.back() < rounds_) {
      // Give every chunk the same loss margin in units of sqrt(K). Giving
      // the margin to the tail alone keeps sending it after it has finished.
      // Normalize to one visit per full chunk per round. Tiny tails still
      // get at least 64 visits per cycle when there are that many rounds.
      const auto target = [](uint32_t k) { return k + 2 * std::sqrt(double(k)); };
      const auto visits = uint32_t(std::ceil(rounds_ * target(K_.back()) / target(rounds_)));
      tailWeight_ = std::min(rounds_, std::max(64u, visits));
    }
  }
  // Only the full chunks share geometry. V3's small direct plans do not
  // materialize the table needed by a GPU stream.
  if (C >= 2 && len_[1] == size_ && size_ > 32 * PAYLOAD) {
    plan_.reset(wh_plan_new(size_));
    if (!plan_) throw std::runtime_error("Wirehair V3 plan initialization failed");
  }
  if (!spillDir.empty() && C) {
    // ai: the spill's slots: three segments a source block of a quarter of its blocks, at least 64
    seg_.resize(C); off_.resize(C); base_.resize(C); segBase_.resize(C); taken_.assign(C, 0);
    have_.reset(new std::atomic<int64_t>[C]);
    uint64_t at = 0;
    for (uint32_t c = 0; c < C; c++) {
      seg_[c] = std::max<uint32_t>(64, (K_[c] + 3) / 4);
      off_[c] = at;
      at += 3ull * seg_[c] * PAYLOAD;
      have_[c] = -1;
    }
    spillDir_ = spillDir;
    spillBytes_ = at;
    if (!defer) {
      spill_ = spillOpen(spillDir, at, stopped);
      if (spill_ < 0) throw std::runtime_error("the spill's file could not be made in " + spillDir);
    }
  }
  {
    // ai: a random seed (the clock mixed in: some C++ libraries' random_device repeats from run to run)
    std::random_device rd;
    seedWith(rd() ^ mix32(static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count())));
  }
  ready_.reset(new std::atomic<uint8_t>[std::max<uint32_t>(C, 1)]());
  const uint32_t W = std::min<uint32_t>(std::max<uint32_t>(C, 1), physicalCores());
  if (C >= 2) {
    // ai: every source block's chaining value first (its own bytes, BLAKE3's wide hash), a thread a physical core, then the
    // ai: root: all the header needs, so the first frame waits on a hash of the file and not on its fountains
    cvs_.resize(32 * size_t{C});
    std::atomic<uint32_t> nc{0}, bad{UINT32_MAX};
    std::atomic<bool> halt{false};
    auto hash = [&] {
      std::vector<uint8_t> buf;   // ai: a source block read (read_), this thread's
      for (uint32_t c; !halt.load(std::memory_order_relaxed) && (c = nc.fetch_add(1, std::memory_order_relaxed)) < C;) {
        if (stopped && stopped()) { halt = true; break; }
        const uint8_t* b = nullptr;
        try { b = bytesOf(c, buf); } catch (const std::exception&) {}
        if (!b || xfer_sb_cv(b, len_[c], c, sbLog2, cvs_.data() + 32 * c)) { uint32_t none = UINT32_MAX; bad.compare_exchange_strong(none, c); }
      }
    };
    std::vector<std::thread> pool;
    for (uint32_t w = 1; w < W; w++) try { pool.emplace_back(hash); } catch (const std::system_error&) { break; }   // ai: a thread refused: fewer do the work
    hash();
    for (auto& t : pool) t.join();
    // ai: a constructor that throws runs no destructor: the spill closed first
    const auto fail = [&](const std::string& why) {
      if (spill_ >= 0) { spillClose(spill_); spill_ = -1; }
      throw std::runtime_error(why);
    };
    if (halt) fail("cancelled");
    if (bad != UINT32_MAX) fail("chaining value of source block " + std::to_string(bad.load()));
    if (xfer_root(cvs_.data(), C, root_)) fail("root");
  } else {
    if (C == 1 && !defer) make(0);
    std::vector<uint8_t> buf;
    xfer_b3_hash(C ? bytesOf(0, buf) : data, size_t(length), root_);
  }
  std::memcpy(h.root, root_, 32);
  // ai: the name a description carries: one past 255 bytes cut in its stem, its extension kept (src/xfer.h xfer_name_cut;
  // ai: a file alone's description always fits its session header
  h.name_len = static_cast<uint8_t>(xfer_name_cut(reinterpret_cast<const uint8_t*>(name.data()), name.size(), h.name));
  h.compression = compression;
  hdr_ = h;
  headed_ = true;
  writeHeader();
#ifdef LIZ_TX_THREADS
  if (spill_ >= 0) spillThread_ = std::thread([this] { workerStarted(); spiller(); });
#endif
  if (defer && C) return;   // ai: makeOnCpu makes them
  making_ = true;
  if (C < 2) { buildCarousel(); return; }   // ai: made already: its cycle known at once
  // ai: the source blocks made behind the constructor, a worker a physical core; on this thread where no other can start
  // ai: (the plain wasm module has no threads), every source block then before it returns
#ifdef LIZ_TX_THREADS
  for (uint32_t w = 0; w < W; w++) try { workers_.emplace_back([this] { workerStarted(); work(); }); } catch (const std::system_error&) { break; }
#endif
  if (workers_.empty()) { work(); const std::string f = fault(); if (!f.empty()) throw std::runtime_error(f); buildCarousel(); }
}

XferTx::~XferTx() {
  {
    std::lock_guard<std::mutex> l(spillMu_);
    stop_ = true;
  }
  spillCv_.notify_all();
  for (auto& t : workers_) if (t.joinable()) t.join();
  if (maker_.joinable()) maker_.join();   // ai: its spill thread set before it ends, or never
  if (spillThread_.joinable()) spillThread_.join();
  if (spill_ >= 0) spillClose(spill_);
}

void XferTx::makeOnCpu(Sink sink) {
  if (!sourceBlocks_ || making_.exchange(true)) return;
  sink_ = std::move(sink);
#ifdef LIZ_TX_THREADS
  try { maker_ = std::thread([this] { makeAll(); }); return; } catch (const std::system_error&) {}
#endif
  makeAll();   // ai: no thread (the plain wasm module, or one refused): every source block here
}

// ai: makeOnCpu's: the spill's file first where a folder was given (grown here, off the configuring thread; the
// ai: destructor's stop ends its growth), then a worker a physical core, this thread one of them
void XferTx::makeAll() {
  if (!sink_ && !spillDir_.empty() && spill_ < 0) {
    intptr_t f = -1;
    try { f = spillOpen(spillDir_, spillBytes_, [this] { return stop_.load(); }); } catch (const std::exception&) { return; }   // ai: stopped
    if (f < 0) {
      std::lock_guard<std::mutex> l(faultMu_);
      if (fault_.empty()) fault_ = "the spill's file could not be made in " + spillDir_;
      return;
    }
    std::lock_guard<std::mutex> l(spillMu_);
    spill_ = f;
#ifdef LIZ_TX_THREADS
    spillThread_ = std::thread([this] { spiller(); });
#endif
  }
  [[maybe_unused]] const uint32_t W = std::min<uint32_t>(sourceBlocks_, physicalCores());   // ai: (the plain wasm module has no pool)
  std::vector<std::thread> pool;
#ifdef LIZ_TX_THREADS
  for (uint32_t w = 1; w < W; w++) try { pool.emplace_back([this] { work(); }); } catch (const std::system_error&) { break; }
#endif
  work();
  for (auto& t : pool) t.join();
}



bool XferTx::setSender(const std::string& sender) {
  if (frame_) return false;
  hdr_.sender_len = static_cast<uint8_t>(xfer_sender_cut(reinterpret_cast<const uint8_t*>(sender.data()), sender.size(), hdr_.name_len, hdr_.sender));
  if (headed_) writeHeader();
  return true;
}

bool XferTx::reseed(uint32_t seed) {
  if (frame_) return false;
  std::lock_guard<std::mutex> l(spillMu_);
  seedWith(seed);
  // ai: the spill's segments made from the old seed's first symbols: made again from the new
  if (spill_ >= 0)
    for (uint32_t c = 0; c < sourceBlocks_; c++)
      if (have_[c] >= 0 && segBase_[c] != base_[c]) {
        have_[c] = -1;
        asks_.push_back({c, 0}); asks_.push_back({c, 1});
      }
  spillCv_.notify_all();
  return true;
}

// ai: Source block c's permutation key mix32(seed ^ (c + 1) 0x9e3779b1);
// Round order and frame order are indexed directly by their counters.
// ai: the session's TOI from it (writeHeader, sessionToi); the file's TOI its description's (writeHeader, once the root is known)
void XferTx::seedWith(uint32_t seed) {
  seed_s_ = seed;
  for (uint32_t c = 0; c < base_.size(); c++) base_[c] = mix32(seed ^ (c + 1) * 0x9e3779b1u);
  if (headed_) writeHeader();
}

// ai: The session's TOI as every sender draws it (sessionToi): from the send's seed,
// ai: mix32(seed ^ 0x3c6ef372) in its high 24 bits and mix32(seed ^ 0x165667b1) in its low 24, 0 taken as 1, and one past
// ai: the file's where it is that.
xfer_toi_t sessionToi(uint32_t seed, xfer_toi_t avoid) {
  xfer_toi_t t = xfer_toi_t(mix32(seed ^ 0x3c6ef372u) & 0xffffffu) << 24 | (mix32(seed ^ 0x165667b1u) & 0xffffffu);
  if (!t) t = 1;
  if (t == avoid) t = t % XFER_TOI_MASK + 1;
  return t;
}

// ai: The session header (src/xfer.h): the file's description (its own map), under the
// ai: session's TOI (the seed's), and the file's TOI from the description's bytes (xfer_toi_of). A new seed's rewrites
// ai: the header; the file's TOI is the same whatever the seed.
void XferTx::writeHeader() {
  uint8_t e[XFER_DESC_LONGEST];
  const int n = xfer_desc_write(&hdr_, e);
  if (n < 0) throw std::runtime_error("a file makes no description");
  toi_ = xfer_toi_of(e, size_t(n));
  desc_ = std::make_unique<XferDesc>(std::vector<uint8_t>(e, e + n), sessionToi(seed_s_, toi_));
  std::memcpy(header_, desc_->header, PAYLOAD);
}

xfer_toi_t XferTx::headerToi() const { return desc_ ? desc_->toi : toi_; }

XferDesc::XferDesc(std::vector<uint8_t> desc, xfer_toi_t t) : toi(t), bytes(std::move(desc)) {
  if (xfer_session_write(header, bytes.data(), bytes.size())) throw std::runtime_error("session header refused");
}

void XferDesc::block(xfer_id_t id, uint8_t* out) const {
  if (xfer_id_sbn(id) == CONTROL && !xfer_id_esi(id)) std::memcpy(out, header, PAYLOAD); else std::memset(out, 0, PAYLOAD);
}

// ai: Source block c: a Wirehair V3 encoder over its bytes (a source block of one block too: K = 1). Its slots written, then ready_.
void XferTx::make(uint32_t c) {
  std::unique_ptr<wh_enc_t, EncFree> enc;
  {
    std::vector<uint8_t> buf;   // ai: the source block read (read_), let go once its encoder is made
    enc.reset(encoderOf(bytesOf(c, buf), len_[c], len_[c] == size_ ? plan_.get() : nullptr));
  }
  if (sink_) {
    // ai: the GPU streams its blocks (gpu_stream.h): the encoder handed over, then let go
    if (!sink_(c, enc.get())) throw std::runtime_error("stopped");
  } else if (spill_ >= 0) {
    // ai: the spill: segments 0 and 1 written, the encoder let go; a seed given meanwhile (reseed) makes them again
    uint32_t base;
    { std::lock_guard<std::mutex> l(spillMu_); base = base_[c]; }
    writeSegment(c, enc.get(), 0, base);
    writeSegment(c, enc.get(), 1, base);
    std::lock_guard<std::mutex> l(spillMu_);
    segBase_[c] = base;
    if (base == base_[c]) have_[c] = 1;
    else { asks_.push_back({c, 0}); asks_.push_back({c, 1}); }
    spillCv_.notify_all();
  } else enc_[c] = std::move(enc);
  ready_[c].store(1, std::memory_order_release);
  made_.fetch_add(1, std::memory_order_acq_rel);
}

// ai: A worker: the next source block until none is left; a failure is kept (the first) and stops every worker
void XferTx::work() {
  for (uint32_t c; !stop_.load(std::memory_order_relaxed) && (c = next_.fetch_add(1, std::memory_order_relaxed)) < sourceBlocks_;) {
    try { make(c); } catch (const std::exception& e) {
      std::lock_guard<std::mutex> l(faultMu_);
      if (fault_.empty()) fault_ = "source block " + std::to_string(c) + ": " + e.what();
      stop_ = true;
    }
  }
}

void XferTx::waitMade() {
  for (auto& t : workers_) if (t.joinable()) t.join();
  if (maker_.joinable()) maker_.join();
  const std::string f = fault();
  if (!f.empty()) throw std::runtime_error(f);
}

std::string XferTx::fault() const {
  std::lock_guard<std::mutex> l(faultMu_);
  return fault_;
}

uint32_t XferTx::cycleWhenMade() const {
  if (!sourceBlocks_ || !made()) return 0;
  return (sourceBlocks_ - 1) * rounds_ + tailWeight_;
}

void XferTx::buildCarousel() {
  carouselBuilt_ = true;
  const uint32_t cycle = cycleWhenMade();
  // ai: the session header on a control slot about every eighth of a cycle (frameIds), CONTROL_EVERY data blocks apart
  // ai: at most
  every_ = std::max<uint32_t>(1, std::min<uint32_t>(CONTROL_EVERY, cycle / 8));
  since_ = UINT32_MAX;
  cycle_ = cycle;
}

void XferTx::EncFree::operator()(wh_enc_t* e) const { wh_enc_free(e); }

// ai: Segment n of source block c (its symbols esiOf(base, v) for v in [n seg, (n + 1) seg)) into slot n mod 3
void XferTx::writeSegment(uint32_t c, const wh_enc_t* enc, uint64_t n, uint32_t base) {
  const uint32_t L = seg_[c];
  std::vector<uint8_t> buf(static_cast<size_t>(L) * PAYLOAD);
  std::vector<uint32_t> ids(L);
  for (uint32_t k = 0; k < L; k++) ids[k] = esiOf(base, n * L + k);
  if (wh_enc_batch(enc, ids.data(), L, buf.data(), PAYLOAD))
    throw std::runtime_error("Wirehair V3 spill emission failed");
  if (!spillIo(spill_, off_[c] + (n % 3) * L * uint64_t{PAYLOAD}, buf.data(), buf.size(), true))
    throw std::runtime_error("the spill's file could not be written");
}

// ai: The spill's thread: each segment asked for, in order: the source block's encoder made again from the mapped file, the
// ai: segment written, the encoder let go; a failure is the transfer's (fault) and stops it
void XferTx::spiller() {
  for (;;) {
    std::pair<uint32_t, uint64_t> a;
    uint32_t base;
    {
      std::unique_lock<std::mutex> l(spillMu_);
      spillCv_.wait(l, [&] { return stop_.load() || !asks_.empty(); });
      if (stop_) return;
      a = asks_.front();
      asks_.pop_front();
      base = base_[a.first];
    }
    const uint32_t c = a.first;
    try {
      std::vector<uint8_t> buf;
      std::unique_ptr<wh_enc_t, EncFree> enc(encoderOf(bytesOf(c, buf), len_[c], len_[c] == size_ ? plan_.get() : nullptr));
      buf = {};
      writeSegment(c, enc.get(), a.second, base);
    } catch (const std::exception& x) {
      {
        std::lock_guard<std::mutex> l(faultMu_);
        if (fault_.empty()) fault_ = "source block " + std::to_string(c) + ": " + x.what();
      }
      std::lock_guard<std::mutex> l(spillMu_);
      stop_ = true;
      spillCv_.notify_all();
      return;
    }
    std::lock_guard<std::mutex> l(spillMu_);
    segBase_[c] = base;
    if (base == base_[c] && static_cast<int64_t>(a.second) > have_[c]) have_[c] = static_cast<int64_t>(a.second);
    spillCv_.notify_all();
  }
}

// ai: A symbol of source block c named: the spill's count, and entering segment n (n >= 1) the segment after asked for (a
// ai: segment's airtime ahead; segments 0 and 1 are make's)
void XferTx::took(uint32_t c) {
  if (spill_ < 0) return;
  const uint64_t v = taken_[c]++;
  if (v && v % seg_[c] == 0) {
    std::lock_guard<std::mutex> l(spillMu_);
    asks_.push_back({c, v / seg_[c] + 1});
    spillCv_.notify_all();
  }
}

PacketFrame PacketFrame::test(uint64_t first, xfer_toi_t object, uint32_t fresh) {
  PacketFrame p;
  p.roundLo = uint32_t(first); p.roundHi = uint32_t(first >> 32);
  p.tailLo = uint32_t(object); p.tailHi = uint32_t(object >> 32);
  p.data = p.fresh = fresh;
  return p;
}

PacketFrame XferTx::reserveFrame(uint32_t fresh) {
  PacketFrame p;
  p.fresh = fresh;
  p.rounds = std::max(1u, rounds_);
  p.weight = tailWeight_;
  p.full = sourceBlocks_ ? sourceBlocks_ - 1 : 0;
  p.seed = seed_s_;
  p.toi = (uint32_t(toi_) & 0xffffu) | (uint32_t(headerToi()) << 16);
  if (!fresh) return p;
  p.frame = uint32_t(frame_++);
  if (!sourceBlocks_) return p;
  if (!carouselBuilt_ && made()) buildCarousel();
  if (!carouselBuilt_) return p;

  // Keep the header interval odd so a camera seeing every other frame
  // sees the header in both phases. The shader chooses its actual slot.
  const uint32_t per = std::max(1u, fresh - 1);
  const uint32_t period = ((every_ + per - 1) / per) | 1u;
  const bool control = (since_ == UINT32_MAX || ++since_ >= period) && fresh > 1;
  if (control) since_ = 0;
  p.data = fresh - uint32_t(control);
  // With a fixed frame size the GPU can derive every later header in
  // the batch from its period and distance to the next control slot.
  if (fresh > 1) p.due = period | ((control ? 0u : period - since_) << 16);

  // Completed rounds r consume floor(r * cycle / rounds) data slots.
  // Split at a cycle boundary first to avoid overflow for long broadcasts.
  const uint32_t cycle = p.full * rounds_ + tailWeight_;
  const uint64_t cycles = cursor_ / cycle, pos = cursor_ % cycle;
  const uint64_t r = ((pos + 1) * rounds_ - 1) / cycle;
  const uint64_t scaled = r * tailWeight_;
  const uint64_t round = cycles * rounds_ + r, tail = cycles * tailWeight_ + scaled / rounds_;
  p.roundLo = uint32_t(round); p.roundHi = uint32_t(round >> 32);
  p.tailLo = uint32_t(tail); p.tailHi = uint32_t(tail >> 32);
  p.phase = uint32_t(scaled % rounds_);
  p.offset = uint32_t(pos - r * p.full - scaled / rounds_);
  cursor_ += p.data;
  return p;
}

xfer_id_t PacketFrame::id(uint32_t rank) const {
  if (!rounds) return ((uint64_t(roundHi) << 32) | roundLo) + rank;
  if (!data) return XFER_ID_HEADER;
  const uint32_t slot = bounded(rank, fresh, mix32((frame + 1) * 0x9e3779b1u ^ seed));
  if (slot == data) return XFER_ID_HEADER;
  const uint64_t x = uint64_t(offset) + slot;
  const uint64_t delta = ((x + 1) * rounds - 1 - phase) / (full * rounds + weight);
  const uint64_t scaled = phase + delta * weight;
  const uint64_t tails = scaled / rounds;
  const uint32_t n = full + uint32_t(scaled % rounds + weight >= rounds);
  const uint32_t index = uint32_t(x - delta * full - tails);
  const uint64_t round = ((uint64_t(roundHi) << 32) | roundLo) + delta;
  const uint32_t c = bounded(index, n, mix32(seed ^ uint32_t(round) ^ 0x5bd1e995u));
  const uint64_t v = c == full ? ((uint64_t(tailHi) << 32) | tailLo) + tails : round;
  return xfer_id(c, esiOf(mix32(seed ^ (c + 1) * 0x9e3779b1u), v));
}

void XferTx::frameIds(xfer_id_t* out, int n) {
  if (n <= 0) return;
  const auto p = reserveFrame(uint32_t(n));
  for (int k = 0; k < n; ++k) {
    out[k] = p.id(k);
    if (spill_ >= 0 && xfer_id_sbn(out[k]) != CONTROL) took(xfer_id_sbn(out[k]));
  }
}

int XferTx::blocks(const xfer_id_t* ids, int count, uint8_t* out) const {
  // Keep adjacent repairs together for Wirehair's vector sampler. A batch
  // needs count * stride bytes after the first header, so leave the final
  // record to the single-packet path. No scratch payloads or extra copies.
  uint32_t symbols[128];
  int data = 0;
  for (int i = 0; i < count;) {
    const uint32_t c = xfer_id_sbn(ids[i]);
    int n = 1;
    if (c < sourceBlocks_ && spill_ < 0) {
      while (n < 128 && n < count - i - 1 && xfer_id_sbn(ids[i + n]) == c) ++n;
    }
    for (int j = 0; j < n; ++j) {
      const auto id = ids[i + j];
      uint8_t* record = out + j * XFER_BLOCK;
      xfer_id_put(record, id);
      xfer_toi_put(record, toiFor(id));
      symbols[j] = xfer_id_esi(id);
    }
    if (n == 1) block(ids[i], out + XFER_ID_BYTES);
    else if (wh_enc_batch(enc_[c].get(), symbols, n, out + XFER_ID_BYTES, XFER_BLOCK))
      throw std::runtime_error("Wirehair V3 packet emission failed");
    if (c < sourceBlocks_) data += n;
    i += n;
    out += n * XFER_BLOCK;
  }
  return data;
}

void XferTx::block(xfer_id_t id, uint8_t* out) const {
  const uint32_t c = xfer_id_sbn(id), s = xfer_id_esi(id);
  if (c == CONTROL) {
    if (s != 0) { std::memset(out, 0, PAYLOAD); return; }
    std::memcpy(out, header_, PAYLOAD);   // ai: the file's
    return;
  }
  if (c >= sourceBlocks_ || !ready_[c].load(std::memory_order_acquire)) { std::memset(out, 0, PAYLOAD); return; }
  if (spill_ >= 0) {
    // ai: the spill: the symbol's count v (the newest named with id s: its place in the last named's pass, or in the
    // ai: pass before where that comes after the last named; a frame's ids are all of its last segment or the one
    // ai: before), its segment n, read from slot n mod 3 once written. An id named twice in those segments (once either
    // ai: side of a pass's end: each pass names every id) maps to its later naming, the same ESI and so the same bytes,
    // ai: in a segment still kept (research/build/idorder-2026-11-15/spill_map_check.cpp).
    const uint64_t last = taken_[c] - 1, p = last >> XFER_ESI_BITS;
    uint64_t v = p << XFER_ESI_BITS | unshuffle32(passKey(base_[c], p), s);
    if (v > last && p) v = (p - 1) << XFER_ESI_BITS | unshuffle32(passKey(base_[c], p - 1), s);
    const uint64_t n = v / seg_[c];
    {
      std::unique_lock<std::mutex> l(spillMu_);
      spillCv_.wait(l, [&] { return stop_.load() || have_[c] >= static_cast<int64_t>(n); });
      if (have_[c] < static_cast<int64_t>(n)) { std::memset(out, 0, PAYLOAD); return; }   // ai: stopped (a failure is fault()'s): zeros
    }
    if (!spillIo(spill_, off_[c] + ((n % 3) * seg_[c] + v % seg_[c]) * uint64_t{PAYLOAD}, out, PAYLOAD, false)) std::memset(out, 0, PAYLOAD);
    return;
  }
  if (!enc_[c]) { std::memset(out, 0, PAYLOAD); return; }
  if (wh_enc_symbol(enc_[c].get(), s, out)) throw std::runtime_error("Wirehair V3 packet emission failed");
}


std::string XferTx::rootHex() const {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (uint8_t b : root_) { s += d[b >> 4]; s += d[b & 15]; }
  return s;
}

uint32_t XferTx::sourceSymbols() const {
  uint32_t n = 0;
  for (uint32_t k : K_) n += k;
  return n;
}

}  // namespace lizard
