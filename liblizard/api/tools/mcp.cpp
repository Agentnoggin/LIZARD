// ai: lizard_mcp: LIZARD as a Model Context Protocol server (stdio), on the C API (include/lizard.h) alone, so an agent
// ai: drives the library as an app does: format arithmetic, a frame painted and decoded, a file through the codec and
// ai: the transfer and back, the receive session on a camera (a system camera, a phone, a replay or file as the camera,
// ai: the simulated camera) with its stats, preview and files, and the sender's frames and stream files. Pictures come
// ai: back as PNG images (scaled down to view_side) beside their JSON.
// ai:   lizard_mcp [--assets DIR] [--data DIR] [--cache DIR]
// ai:     --assets: the GPU's kernels and nets (the installed share/lizard; LIZARD_ASSETS; the source tree's out/ where
// ai:     built in it), else the CPU alone; --data: the receive session's folder (LIZARD_DATA; a lizard-mcp folder in the
// ai:     user's cache); --cache: the GPU's pipeline cache (none unless given).
// ai: The protocol: JSON-RPC 2.0, one message a line on stdin and stdout (MCP's stdio transport): initialize, ping,
// ai: tools/list, tools/call. Nothing listens on a port: the server is the child of the agent's host and talks to it
// ai: alone. stdout carries the protocol and nothing else: the process's own stdout is pointed at stderr at the start,
// ai: so a stray print from anything linked lands there.
#include <lizard.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "json.hpp"
#include "lizfile.h"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <io.h>
#define DUP _dup
#define DUP2 _dup2
#define FDOPEN _fdopen
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#define DUP dup
#define DUP2 dup2
#define FDOPEN fdopen
#endif

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

std::string ASSETS, DATA, CACHE;
FILE* OUT = nullptr;   // ai: the protocol's stdout (fd 1 itself points at stderr)
std::mutex outMu;

void send(const json& j) {
  const std::string line = j.dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
  std::lock_guard<std::mutex> g(outMu);
  fwrite(line.data(), 1, line.size(), OUT);
  fflush(OUT);
}

// ---- results -------------------------------------------------------------------------------------------------------

struct Fail { std::string why; };
[[noreturn]] void fail(const std::string& why) { throw Fail{why}; }
std::string lastError() { const char* e = liz_last_error(); return e && *e ? e : "no reason given"; }
int check(int rc, const char* what) { if (rc < 0) fail(std::string(what) + ": " + lastError()); return rc; }

struct Result {
  json content = json::array();
  void text(const std::string& t) { content.push_back({{"type", "text"}, {"text", t}}); }
  void data(const json& j) { text(j.dump(1)); }
  void image(const std::string& png) {
    static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string b;
    b.reserve((png.size() + 2) / 3 * 4);
    for (size_t i = 0; i < png.size(); i += 3) {
      const uint32_t v = uint32_t(uint8_t(png[i])) << 16 | (i + 1 < png.size() ? uint32_t(uint8_t(png[i + 1])) << 8 : 0) |
                         (i + 2 < png.size() ? uint32_t(uint8_t(png[i + 2])) : 0);
      b += B64[v >> 18 & 63]; b += B64[v >> 12 & 63];
      b += i + 1 < png.size() ? B64[v >> 6 & 63] : '=';
      b += i + 2 < png.size() ? B64[v & 63] : '=';
    }
    content.push_back({{"type", "image"}, {"data", b}, {"mimeType", "image/png"}});
  }
};

// ---- pictures ------------------------------------------------------------------------------------------------------

struct Grey { uint32_t w = 0, h = 0; std::vector<uint8_t> px; };

// ai: area-averaged to at most side pixels on the long side (a picture to look at, not to decode)
Grey shrink(const Grey& g, int side) {
  if (side <= 0 || (int(g.w) <= side && int(g.h) <= side)) return g;
  const double f = double(std::max(g.w, g.h)) / side;
  Grey o;
  o.w = std::max<uint32_t>(1, uint32_t(g.w / f)); o.h = std::max<uint32_t>(1, uint32_t(g.h / f));
  o.px.resize(size_t(o.w) * o.h);
  for (uint32_t y = 0; y < o.h; y++) {
    const uint32_t y0 = uint32_t(y * f), y1 = std::max(y0 + 1, std::min(g.h, uint32_t((y + 1) * f)));
    for (uint32_t x = 0; x < o.w; x++) {
      const uint32_t x0 = uint32_t(x * f), x1 = std::max(x0 + 1, std::min(g.w, uint32_t((x + 1) * f)));
      uint64_t s = 0;
      for (uint32_t yy = y0; yy < y1; yy++) for (uint32_t xx = x0; xx < x1; xx++) s += g.px[size_t(yy) * g.w + xx];
      o.px[size_t(y) * o.w + x] = uint8_t(s / (uint64_t(y1 - y0) * (x1 - x0)));
    }
  }
  return o;
}
std::string png(const Grey& g) { return lizard::lizfile::pngOf(g.px.data(), g.w, g.h, g.w); }

void writePicture(const std::string& path, const Grey& g) {
  const std::string ext = fs::u8path(path).extension().u8string();
  std::string why;
  if (ext == ".png") { if (!lizard::lizfile::writePng(path, g.px.data(), g.w, g.h, g.w, why)) fail(why); return; }
  if (ext != ".pgm") fail("an image's path ends .png or .pgm: " + path);
  std::ofstream o(fs::u8path(path), std::ios::binary | std::ios::trunc);
  o << "P5\n" << g.w << " " << g.h << "\n255\n";
  o.write(reinterpret_cast<const char*>(g.px.data()), std::streamsize(g.px.size()));
  if (!o) fail("write " + path);
}

// ai: a binary PGM (P5, 8-bit), or frame `frame` of a .lizard (a replay's or a stream's)
Grey readPicture(const std::string& path, int frame) {
  Grey g;
  const std::string ext = fs::u8path(path).extension().u8string();
  if (ext == ".lizard") {
    std::string why;
    auto r = lizard::lizfile::Reader::open(path, why);
    if (!r) fail(why);
    if (frame < 0 || size_t(frame) >= r->frames().size()) fail(path + " holds " + std::to_string(r->frames().size()) + " frames");
    if (!r->frame(size_t(frame), g.px, why)) fail(why);
    g.w = r->frames()[size_t(frame)].w; g.h = r->frames()[size_t(frame)].h;
    return g;
  }
  std::ifstream f(fs::u8path(path), std::ios::binary);
  if (!f) fail("no " + path);
  auto token = [&]() {
    std::string t;
    for (int c; (c = f.get()) != EOF;) {
      if (c == '#') { while ((c = f.get()) != EOF && c != '\n') {} continue; }
      if (isspace(c)) { if (!t.empty()) break; continue; }
      t += char(c);
    }
    return t;
  };
  if (token() != "P5") fail(path + ": not a binary PGM (P5); PNG and other images go through a session's file camera");
  const long w = atol(token().c_str()), h = atol(token().c_str()), mx = atol(token().c_str());
  if (w <= 0 || h <= 0 || mx != 255) fail(path + ": a PGM of 8-bit grey is read, " + std::to_string(w) + " x " + std::to_string(h) + " max " + std::to_string(mx));
  g.w = uint32_t(w); g.h = uint32_t(h);
  g.px.resize(size_t(w) * h);
  if (!f.read(reinterpret_cast<char*>(g.px.data()), std::streamsize(g.px.size()))) fail(path + ": short");
  return g;
}

// ---- arguments -----------------------------------------------------------------------------------------------------

int intArg(const json& a, const char* k, int def) { return a.contains(k) && a[k].is_number() ? a[k].get<int>() : def; }
double numArg(const json& a, const char* k, double def) { return a.contains(k) && a[k].is_number() ? a[k].get<double>() : def; }
bool boolArg(const json& a, const char* k, bool def) { return a.contains(k) && a[k].is_boolean() ? a[k].get<bool>() : def; }
std::string strArg(const json& a, const char* k, const std::string& def = "") { return a.contains(k) && a[k].is_string() ? a[k].get<std::string>() : def; }

int ringOf(const json& a) {
  const int r = intArg(a, "ring", 128);
  if (r == 64) return 0;
  if (r == 128) return 1;
  if (r == 256) return 2;
  fail("ring is 64, 128 or 256");
}
liz_format formatOf(const json& a) {
  liz_format f{};
  f.blocks = intArg(a, "version", LIZ_BLOCKS_DEFAULT);
  f.ring = ringOf(a);
  f.fps = intArg(a, "fps", 60);
  f.codes = intArg(a, "codes", 1);
  f.qpsk = boolArg(a, "qpsk", false) ? 1 : 0;
  return f;
}
json geometryJson(const liz_geometry& g) {
  return {{"n", g.n}, {"span", g.span}, {"pxm", g.pxm}, {"side", g.side}, {"width", g.width}, {"height", g.height},
          {"gap", g.gap}, {"frame_blocks", g.frame_blocks}};
}
const char* TIER_NAMES[LIZ_TIERS] = {"8-PSK 4/5", "8-PSK 2/3", "QPSK 6/7", "QPSK 3/4", "QPSK 2/3", "QPSK 1/2"};

// ai: a block's id: bytes 0 to 4 the 16-bit source block over the 24-bit symbol, 5 to 10 the 48-bit TOI (little-endian)
uint64_t le(const uint8_t* p, int n) { uint64_t v = 0; for (int i = n - 1; i >= 0; i--) v = v << 8 | p[i]; return v; }

// ai: verified blocks judged against the test stream: a block is the stream's where its payload is its id's
json judge(const uint8_t* v, int count, int& bad) {
  bad = 0;
  json ids = json::array();
  uint8_t want[LIZ_PAYLOAD];
  for (int i = 0; i < count; i++) {
    const uint8_t* b = v + size_t(i) * LIZ_BLOCK;
    const uint64_t id = le(b, 5);
    liz_stream_fill(id, want);
    if (memcmp(want, b + LIZ_ID_BYTES, LIZ_PAYLOAD) != 0) bad++;
    if (i < 8) ids.push_back({{"source_block", id >> 24}, {"symbol", id & 0xffffff}, {"toi", le(b + 5, 6)}});
  }
  return ids;
}

std::string hex(const uint8_t* p, int n) {
  static const char* H = "0123456789abcdef";
  std::string s;
  for (int i = 0; i < n; i++) { s += H[p[i] >> 4]; s += H[p[i] & 15]; }
  return s;
}

// ai: a JSON string from one of the C API's writers (the whole JSON's length back: a larger buffer where it did not fit)
template <typename F>
json jsonFrom(F write) {
  std::vector<char> b(64 << 10);
  for (;;) {
    const size_t n = write(b.data(), b.size());
    if (n < b.size()) { const json j = json::parse(std::string(b.data(), n), nullptr, false); return j.is_discarded() ? json(std::string(b.data(), n)) : j; }
    b.resize(n + 1);
  }
}

// ---- the engines' handles, one of each ----------------------------------------------------------------------------

struct Log {
  std::mutex mu;
  std::deque<std::pair<uint64_t, std::string>> lines;
  uint64_t next = 0;
  void add(const char* line) {
    std::lock_guard<std::mutex> g(mu);
    lines.emplace_back(next++, line);
    while (lines.size() > 4000) lines.pop_front();
  }
  json since(uint64_t from, size_t most) {
    std::lock_guard<std::mutex> g(mu);
    json out = json::array();
    for (auto& [n, l] : lines) if (n >= from) out.push_back(l);
    if (out.size() > most) out.erase(out.begin(), out.begin() + std::ptrdiff_t(out.size() - most));
    return {{"lines", out}, {"next", next}};
  }
};
Log sessionLog;
liz_session* SESSION = nullptr;
liz_sender* SENDER = nullptr;
std::vector<uint8_t> senderBytes;   // ai: the file a sender sends from (liz_sender_new without LIZ_TX_COPY keeps them here)

liz_session* session() { if (!SESSION) fail("no session: session_open first"); return SESSION; }
liz_sender* sender() { if (!SENDER) fail("no sender: sender_new first"); return SENDER; }
void closeSession() { if (SESSION) { liz_session_free(SESSION); SESSION = nullptr; } }
void closeSender() { if (SENDER) { liz_sender_free(SENDER); SENDER = nullptr; } senderBytes.clear(); }

std::vector<uint8_t> readFile(const std::string& path) {
  std::ifstream f(fs::u8path(path), std::ios::binary);
  if (!f) fail("no " + path);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// ---- the tools -----------------------------------------------------------------------------------------------------

struct Tool {
  std::string name, description;
  json schema;
  std::function<void(const json&, Result&)> run;
};
// ---- an app's control channel ------------------------------------------------------------------------------------

// ai: A running LIZARD app's control channel (lizard-ui Control.kt: the desktop started with LIZARD_CONTROL=1, the phone
// ai: with debug.lizard.control 1 and `adb forward`): one JSON object a line each way, on the loopback. One link at a
// ai: time, made again where it broke.
struct AppLink {
  std::string host = "127.0.0.1";
  int port = 47240;
#if defined(_WIN32)
  SOCKET fd = INVALID_SOCKET;
  bool open() const { return fd != INVALID_SOCKET; }
  void close() { if (open()) closesocket(fd); fd = INVALID_SOCKET; }
#else
  int fd = -1;
  bool open() const { return fd >= 0; }
  void close() { if (open()) ::close(fd); fd = -1; }
#endif
  std::string buf;

  void connect() {
    close();
    buf.clear();
#if defined(_WIN32)
    static bool wsa = [] { WSADATA d; return WSAStartup(MAKEWORD(2, 2), &d) == 0; }();
    if (!wsa) fail("app: no sockets (WSAStartup)");
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(uint16_t(port));
    if (inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) fail("app: host is an IPv4 address: " + host);
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (!open()) fail("app: no socket");
#if defined(_WIN32)
    DWORD ms = 15000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char*)&ms, sizeof ms);
#else
    timeval tv{15, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
#endif
    if (::connect(fd, (sockaddr*)&a, sizeof a) != 0) {
      close();
      fail("app: nothing listening on " + host + ":" + std::to_string(port) +
           " (the desktop app started with LIZARD_CONTROL=1; the phone's app with `adb shell setprop debug.lizard.control 1` before it starts, then app_connect with adb true)");
    }
  }

  bool sendAll(const std::string& line) {
    for (size_t off = 0; off < line.size();) {
      const auto n = ::send(fd, line.data() + off, int(line.size() - off), 0);
      if (n <= 0) return false;
      off += size_t(n);
    }
    return true;
  }

  // ai: a request's answer, the link made again once where it had broken
  json call(const json& q) {
    for (int attempt = 0; attempt < 2; attempt++) {
      if (!open()) connect();
      if (!sendAll(q.dump() + "\n")) { close(); continue; }
      for (;;) {
        const auto nl = buf.find('\n');
        if (nl != std::string::npos) {
          json a = json::parse(buf.substr(0, nl));
          buf.erase(0, nl + 1);
          if (!a.value("ok", false)) fail("app: " + a.value("error", std::string("refused")));
          return a;
        }
        char tmp[65536];
        const auto n = ::recv(fd, tmp, int(sizeof tmp), 0);
        if (n <= 0) { close(); if (n < 0) fail("app: no answer in 15 s"); break; }
        buf.append(tmp, size_t(n));
      }
    }
    fail("app: the link closed");
  }
} APP;

std::vector<Tool> TOOLS;

json obj(json props, std::vector<std::string> required = {}) {
  json s = {{"type", "object"}, {"properties", props}};
  if (!required.empty()) s["required"] = required;
  return s;
}
json P(const char* type, const char* d) { return {{"type", type}, {"description", d}}; }
json formatProps() {
  return {{"version", P("integer", "the format's version, 1 to 96: 16 x version sub-channels (default 30)")},
          {"ring", P("integer", "the border's ring: 64, 128 (default) or 256 cells a side")},
          {"fps", P("integer", "the pictures a second the word states, 1 to 240 (default 60)")},
          {"codes", P("integer", "1 (default) or 2 symbols side by side")},
          {"qpsk", P("boolean", "the QPSK-only layout (fewer blocks, a cheaper decode); default false, the default senders' layout")}};
}
json withFormat(json more) { json p = formatProps(); for (auto& [k, v] : more.items()) p[k] = v; return p; }

void addTools() {
  TOOLS.push_back({"lizard_info", "The library's version, its vector paths and the folders this server uses (the GPU's assets, the session's data).",
    obj(json::object()), [](const json&, Result& r) {
      r.data({{"version", liz_version()}, {"simd", liz_simd() != 0}, {"assets", ASSETS.empty() ? json(nullptr) : json(ASSETS)},
              {"data", DATA}, {"cache", CACHE.empty() ? json(nullptr) : json(CACHE)}, {"session", SESSION != nullptr}, {"sender", SENDER != nullptr}});
    }});

  TOOLS.push_back({"lizard_format", "A format's arithmetic: what it paints (picture, pixels, blocks a frame), its blocks by code rate tier, the display room and camera pixels it needs.",
    obj(formatProps()), [](const json& a, Result& r) {
      const liz_format f = formatOf(a);
      liz_geometry g{};
      check(liz_geometry_of(&f, &g), "geometry");
      int counts[6], slots[6];
      const int blocks = check(liz_tiers_for(f.blocks, f.qpsk, counts, slots), "tiers");
      json tiers = json::array();
      for (int t = 0; t < LIZ_TIERS; t++) if (counts[t]) tiers.push_back({{"rate", TIER_NAMES[t]}, {"blocks", counts[t]}, {"slots_a_block", slots[t]}});
      r.data({{"version", f.blocks}, {"subchannels", f.blocks * LIZ_STEP}, {"ring_cells", liz_ring_cells(f.ring)}, {"geometry", geometryJson(g)},
              {"blocks_a_symbol", blocks}, {"payload_bytes_a_frame", g.frame_blocks * LIZ_PAYLOAD}, {"tiers", tiers},
              {"display_px_a_side", liz_room_for(f.blocks, f.ring)}, {"camera_px_a_side", liz_camera_for(f.blocks, f.ring)},
              {"bytes_a_second_at_fps", double(g.frame_blocks) * LIZ_PAYLOAD * f.fps}});
    }});

  TOOLS.push_back({"lizard_pick", "The largest version that fits a display room of w x h pixels (the senders' pick).",
    obj({{"width", P("number", "the room's pixels across")}, {"height", P("number", "the room's pixels down")},
         {"codes", P("integer", "1 or 2")}, {"ring", P("integer", "64, 128 or 256")}, {"top", P("integer", "the largest version allowed, 1 to 96 (default 96)")}},
        {"width", "height"}), [](const json& a, Result& r) {
      r.data({{"version", check(liz_pick(numArg(a, "width", 0), numArg(a, "height", 0), intArg(a, "codes", 1), ringOf(a), intArg(a, "top", LIZ_MAX_BLOCKS)), "pick")}});
    }});

  TOOLS.push_back({"lizard_paint", "Paint one frame: the test stream's blocks (or a file's transfer) in a format, as the sender's C paints it. Writes it to `out` (.png or .pgm) if given and shows it scaled to view_side.",
    obj(withFormat({{"file", P("string", "a file to send (its transfer's frames); default the test stream")},
                    {"seed", P("integer", "the schedule's seed (default 1): the same seed paints the same frame")},
                    {"frame", P("integer", "which frame of the send, from 0 (default 0)")},
                    {"out", P("string", "a path ending .png or .pgm to write the frame to, full size")},
                    {"view_side", P("integer", "the shown image's long side in pixels (default 512; 0 none)")}})),
    [](const json& a, Result& r) {
      const liz_format f = formatOf(a);
      std::unique_ptr<liz_encoder, void (*)(liz_encoder*)> e(liz_encoder_new(&f), liz_encoder_free);
      if (!e) fail("encoder: " + lastError());
      liz_geometry g{};
      liz_encoder_geometry(e.get(), &g);
      const std::string file = strArg(a, "file");
      std::unique_ptr<liz_tx, void (*)(liz_tx*)> tx(file.empty() ? liz_tx_new_test(1) : liz_tx_new_path(file.c_str(), nullptr, 0), liz_tx_free);
      if (!tx) fail("transfer: " + lastError());
      check(liz_tx_seed(tx.get(), uint32_t(intArg(a, "seed", 1))), "seed");
      const int frame = std::max(0, intArg(a, "frame", 0));
      std::vector<uint8_t> blocks(size_t(g.frame_blocks) * LIZ_BLOCK);
      int data = 0;
      for (int k = 0; k <= frame; k++) data = check(liz_tx_next(tx.get(), g.frame_blocks, blocks.data()), "next");
      Grey pic; pic.w = uint32_t(g.width); pic.h = uint32_t(g.height); pic.px.resize(size_t(g.width) * g.height);
      check(liz_encoder_paint(e.get(), blocks.data(), uint32_t(frame), pic.px.data(), g.width, LIZ_GREY8), "paint");
      const std::string out = strArg(a, "out");
      if (!out.empty()) writePicture(out, pic);
      r.data({{"geometry", geometryJson(g)}, {"data_blocks", data}, {"out", out.empty() ? json(nullptr) : json(out)}});
      const int side = intArg(a, "view_side", 512);
      if (side > 0) r.image(png(shrink(pic, side)));
    }});

  TOOLS.push_back({"lizard_decode", "Decode a captured or painted frame with the reference C decoder (blind: everything from the frame's own border and word). Reads a binary PGM or a frame of a .lizard replay or stream; layout 1 the centre square, 2 the two squares of a 2:1 region, 0 the whole image. Judges the blocks against the test stream.",
    obj({{"path", P("string", "a .pgm (8-bit grey) or a .lizard")}, {"frame", P("integer", "the .lizard's frame (default 0)")},
         {"layout", P("integer", "0 the whole image (default), 1 the centre square, 2 a 2:1 region's two squares")},
         {"view_side", P("integer", "show the image scaled to this long side (default 0, none)")}}, {"path"}),
    [](const json& a, Result& r) {
      const Grey pic = readPicture(strArg(a, "path"), intArg(a, "frame", 0));
      std::unique_ptr<liz_decoder, void (*)(liz_decoder*)> d(liz_decoder_new(0), liz_decoder_free);
      if (!d) fail("decoder: " + lastError());
      std::vector<uint8_t> v(size_t(liz_decoder_max_blocks(d.get())) * LIZ_BLOCK);
      const int layout = intArg(a, "layout", 0);
      int rects[2][4] = {{0, 0, int(pic.w), int(pic.h)}, {}};
      const int nr = layout == 0 ? 1 : check(liz_layout_rects(int(pic.w), int(pic.h), layout, rects), "layout");
      json regions = json::array();
      for (int k = 0; k < nr; k++) {
        liz_decoded o{};
        const auto t0 = std::chrono::steady_clock::now();
        const int n = check(liz_decode(d.get(), pic.px.data() + size_t(rects[k][1]) * pic.w + rects[k][0], rects[k][2], rects[k][3], int(pic.w), LIZ_GREY8, v.data(), &o), "decode");
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        int bad = 0;
        const json ids = judge(v.data(), n, bad);
        json quad = json::array();
        for (float q : o.quad) quad.push_back(q);
        regions.push_back({{"rect", {rects[k][0], rects[k][1], rects[k][2], rects[k][3]}}, {"found", o.found != 0},
                           {"ring", o.ring >= 0 ? json(64 << o.ring) : json(nullptr)}, {"picture_n", o.n}, {"word_read", o.word != 0},
                           {"version", o.blocks}, {"blocks", o.total}, {"verified", n}, {"not_test_stream", bad}, {"first_ids", ids},
                           {"corners", quad}, {"ms", ms}});
      }
      r.data({{"width", pic.w}, {"height", pic.h}, {"regions", regions}});
      const int side = intArg(a, "view_side", 0);
      if (side > 0) r.image(png(shrink(pic, side)));
    }});

  TOOLS.push_back({"lizard_roundtrip", "A file (or random bytes) through the whole chain in-process, one thread: the transfer's blocks painted frame by frame by the C, optional noise and dropped frames, each frame decoded blind and fed to a receiving transfer until the file is whole and its BLAKE3 root verified.",
    obj(withFormat({{"file", P("string", "the file to send; default `bytes` random bytes")},
                    {"bytes", P("integer", "random bytes to send where no file is given (default 100000)")},
                    {"noise", P("number", "gaussian noise added to every pixel, in grey levels (default 0)")},
                    {"drop", P("number", "the share of frames lost before decoding, 0 to 1 (default 0)")},
                    {"max_frames", P("integer", "give up after this many frames (default 2000)")},
                    {"seed", P("integer", "the schedule's, the bytes', the noise's and the drops' seed (default 1)")}})),
    [](const json& a, Result& r) {
      const liz_format f = formatOf(a);
      std::unique_ptr<liz_encoder, void (*)(liz_encoder*)> e(liz_encoder_new(&f), liz_encoder_free);
      if (!e) fail("encoder: " + lastError());
      liz_geometry g{};
      liz_encoder_geometry(e.get(), &g);
      uint64_t rng = 0x9e3779b97f4a7c15ull * uint64_t(intArg(a, "seed", 1) + 1);
      auto next = [&]() { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; };
      auto uni = [&]() { return (next() >> 11) * (1.0 / 9007199254740992.0); };
      const std::string file = strArg(a, "file");
      std::vector<uint8_t> bytes = file.empty() ? std::vector<uint8_t>(size_t(std::max(1, intArg(a, "bytes", 100000)))) : readFile(file);
      if (file.empty()) for (auto& b : bytes) b = uint8_t(next());
      std::unique_ptr<liz_tx, void (*)(liz_tx*)> tx(liz_tx_new(bytes.data(), bytes.size(), file.empty() ? "random.bin" : fs::u8path(file).filename().u8string().c_str(), 0), liz_tx_free);
      if (!tx) fail("transfer: " + lastError());
      check(liz_tx_seed(tx.get(), uint32_t(intArg(a, "seed", 1))), "seed");
      liz_store mem{nullptr, 0};
      std::unique_ptr<liz_rx, void (*)(liz_rx*)> rx(liz_rx_new(&mem), liz_rx_free);
      std::unique_ptr<liz_decoder, void (*)(liz_decoder*)> d(liz_decoder_new(g.n), liz_decoder_free);
      if (!rx || !d) fail(lastError());
      std::vector<uint8_t> blocks(size_t(g.frame_blocks) * LIZ_BLOCK), v(size_t(liz_decoder_max_blocks(d.get())) * LIZ_BLOCK), pic(size_t(g.width) * g.height);
      const double noise = numArg(a, "noise", 0), drop = numArg(a, "drop", 0);
      const int most = intArg(a, "max_frames", 2000);
      int frames = 0, decoded = 0, verifiedFrames = 0;
      uint64_t verified = 0;
      liz_progress p{};
      const auto t0 = std::chrono::steady_clock::now();
      for (; frames < most; frames++) {
        check(liz_tx_next(tx.get(), g.frame_blocks, blocks.data()), "next");
        check(liz_encoder_paint(e.get(), blocks.data(), uint32_t(frames), pic.data(), g.width, LIZ_GREY8), "paint");
        if (drop > 0 && uni() < drop) continue;
        if (noise > 0)
          for (auto& px : pic) {
            const double z = std::sqrt(-2 * std::log(std::max(uni(), 1e-300))) * std::cos(6.283185307179586 * uni());
            px = uint8_t(std::clamp(px + z * noise + 0.5, 0.0, 255.0));
          }
        const int n = check(liz_decode(d.get(), pic.data(), g.width, g.height, g.width, LIZ_GREY8, v.data(), nullptr), "decode");
        decoded++;
        if (n > 0) verifiedFrames++;
        verified += uint64_t(n);
        liz_verdict vd{};
        check(liz_rx_frame(rx.get(), v.data(), n, &vd), "receive");
        liz_rx_progress(rx.get(), &p);
        if (p.done) { frames++; break; }
      }
      liz_tx_info info{};
      liz_tx_info_get(tx.get(), &info);
      const std::string root = liz_rx_meta(rx.get(), LIZ_META_ROOT);
      const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      r.data({{"done", p.done != 0}, {"root_matches", p.done != 0 && root == hex(info.root, 32)}, {"bytes", bytes.size()},
              {"frames_sent", frames}, {"frames_decoded", decoded}, {"frames_with_blocks", verifiedFrames},
              {"blocks_a_frame", g.frame_blocks}, {"verified_a_decoded_frame", decoded ? double(verified) / decoded : 0.0},
              {"source_blocks", p.source_blocks}, {"fraction", p.fraction}, {"seconds", secs},
              {"error", liz_rx_meta(rx.get(), LIZ_META_ERROR)}});
    }});

  // ---- the receive session ----
  TOOLS.push_back({"cameras", "Every camera the receive session can open: the system's (UVC, Media Foundation, AVFoundation; Android's), a phone streaming to this machine, and how to name a replay or file as the camera.",
    obj(json::object()), [](const json&, Result& r) {
      json j = jsonFrom([](char* b, size_t c) { return liz_cameras(b, c); });
      j["also"] = {{"upload:<path>.lizard", "a replay or stream file played as the camera"},
                   {"file:<path>", "an image or video file as the camera (FFmpeg), several paths one a line"},
                   {"sim", "the simulated camera where the environment's LIZ_CAMERA_SIM is set when the server starts"}};
      r.data(j);
    }});

  TOOLS.push_back({"session_open", "Make the receive session (a camera into a receiver into a transfer, as every app's Receive screen) and open a camera. Replaces a session already open.",
    obj({{"camera", P("string", "a camera's id from `cameras`, upload:<path>.lizard, or file:<path>; empty the first listed")},
         {"decoder", P("string", "auto (default), gpu or cpu")}, {"layout", P("string", "1:1 (default) or 2:1")},
         {"data_dir", P("string", "the session's folder (default the server's --data)")},
         {"forget_settings", P("boolean", "hold the camera's settings for this session alone (default true)")}}),
    [](const json& a, Result& r) {
      closeSession();
      const std::string dataDir = strArg(a, "data_dir", DATA), decoder = strArg(a, "decoder", "auto"), layout = strArg(a, "layout", "1:1");
      std::error_code ec;
      fs::create_directories(fs::u8path(dataDir), ec);
      liz_session_config c{};
      c.assets = ASSETS.empty() ? nullptr : ASSETS.c_str();
      c.cache_dir = CACHE.empty() ? nullptr : CACHE.c_str();
      c.data_dir = dataDir.c_str();
      c.decoder = decoder.c_str();
      c.layout = layout.c_str();
      c.forget_settings = boolArg(a, "forget_settings", true) ? 1 : 0;
      c.log = [](void*, const char* line) { sessionLog.add(line); };
      SESSION = liz_session_new(&c);
      if (!SESSION) fail("session: " + lastError());
      liz_session_open(SESSION, strArg(a, "camera").c_str());
      r.data({{"opened", true}, {"data_dir", dataDir}, {"note", "calls run in order on the session's thread: read session_stats for the phase"}});
    }});

  TOOLS.push_back({"session_start", "Start the camera's stream into the receiver.",
    obj({{"mode", P("string", "the camera's kept mode (default), an index into session_camera's modes, or WxH@fps")}}),
    [](const json& a, Result& r) { liz_session_start(session(), strArg(a, "mode").c_str()); r.text("asked to start"); }});
  TOOLS.push_back({"session_stop", "Stop the camera's stream (the receiver and its transfer stay).", obj(json::object()),
    [](const json&, Result& r) { liz_session_stop(session()); r.text("asked to stop"); }});
  TOOLS.push_back({"session_set", "Set a camera control (zoom, exposure in us, gain, focus or any control session_camera lists, or mode: an index), or put it back to the camera's automatic.",
    obj({{"control", P("string", "the control's name")}, {"value", P("number", "its value")}, {"automatic", P("boolean", "the camera's automatic instead (default false)")}}, {"control"}),
    [](const json& a, Result& r) { liz_session_set(session(), strArg(a, "control").c_str(), numArg(a, "value", 0), boolArg(a, "automatic", false) ? 1 : 0); r.text("set"); }});
  TOOLS.push_back({"session_reconfigure", "Another decoder or crop: the receiver made again on the transfer in hand, which goes on.",
    obj({{"decoder", P("string", "auto, gpu or cpu")}, {"layout", P("string", "1:1 or 2:1")}}),
    [](const json& a, Result& r) { liz_session_reconfigure(session(), strArg(a, "decoder", "auto").c_str(), strArg(a, "layout", "1:1").c_str()); r.text("asked"); }});
  TOOLS.push_back({"session_settings", "The session's decoding settings: the phase lock, smart decoding (the LDPC's learned stop), the GPU's batch cap, Save replays and the largest file.",
    obj({{"phase_lock", P("boolean", "the phase lock where the camera can delay a capture")}, {"smart_decoding", P("boolean", "the learned stop (true) or the classical decode")},
         {"batch_cap", P("integer", "the most frames a GPU launch takes, 1 to 32; 0 the batcher's")}, {"save_replays", P("boolean", "record a replay while the camera reads")},
         {"largest_file", P("number", "refuse a file over this many bytes (0 the format's limit)")}}),
    [](const json& a, Result& r) {
      liz_session* s = session();
      json done = json::object();
      if (a.contains("phase_lock")) { liz_session_phase_lock(s, boolArg(a, "phase_lock", true)); done["phase_lock"] = a["phase_lock"]; }
      if (a.contains("smart_decoding")) { liz_session_smart_decoding(s, boolArg(a, "smart_decoding", true)); done["smart_decoding"] = a["smart_decoding"]; }
      if (a.contains("batch_cap")) { liz_session_batch_cap(s, intArg(a, "batch_cap", 0)); done["batch_cap"] = a["batch_cap"]; }
      if (a.contains("save_replays")) { liz_session_replays(s, boolArg(a, "save_replays", false), "{\"app\":\"lizard_mcp\"}"); done["save_replays"] = a["save_replays"]; }
      if (a.contains("largest_file")) { liz_session_file_limit(s, (long long)numArg(a, "largest_file", 0), 0); done["largest_file"] = a["largest_file"]; }
      r.data(done);
    }});
  TOOLS.push_back({"session_stats", "The receiver's and the session's stats: the phase (idle, starting, loading, on, error) and why, the camera's rates, blocks, goodput, the transfer's progress and the file kept.",
    obj(json::object()), [](const json&, Result& r) { liz_session* s = session(); r.data(jsonFrom([s](char* b, size_t c) { return liz_session_stats(s, b, c); })); }});
  TOOLS.push_back({"session_camera", "The camera open: its info, modes, controls, the mode streaming and its kept settings.",
    obj(json::object()), [](const json&, Result& r) { liz_session* s = session(); r.data(jsonFrom([s](char* b, size_t c) { return liz_session_camera(s, b, c); })); }});
  TOOLS.push_back({"session_preview", "The newest frame's crop as the decoder reads it, as an image.",
    obj({{"view_side", P("integer", "its long side in pixels (default 512)")}}), [](const json& a, Result& r) {
      const int side = std::max(16, intArg(a, "view_side", 512));
      Grey g;
      g.px.resize(size_t(side) * side);
      uint64_t seq = 0;
      if (!liz_session_preview(session(), 0, side, g.px.data(), g.px.size(), &g.w, &g.h, &seq)) { r.text("no frame yet"); return; }
      g.px.resize(size_t(g.w) * g.h);
      r.data({{"frame", seq}, {"width", g.w}, {"height", g.h}});
      r.image(png(g));
    }});
  TOOLS.push_back({"session_log", "The session's log lines (its camera, receiver and decoder), from `since` (the `next` an earlier call gave).",
    obj({{"since", P("integer", "the first line's number (default 0)")}, {"most", P("integer", "at most this many, the newest (default 200)")}}),
    [](const json& a, Result& r) { r.data(sessionLog.since(uint64_t(std::max(0, intArg(a, "since", 0))), size_t(std::max(1, intArg(a, "most", 200))))); }});
  TOOLS.push_back({"session_forget", "Let go of the transfer in hand and its file (clear), or of an unfinished transfer by its root.",
    obj({{"root", P("string", "an unfinished transfer's root or folder id; empty clears the transfer in hand")}}), [](const json& a, Result& r) {
      const std::string root = strArg(a, "root");
      if (root.empty()) liz_session_clear(session()); else liz_session_forget(session(), root.c_str());
      r.text("asked");
    }});
  TOOLS.push_back({"session_close", "Close the session: the camera stopped and closed, a recording replay written, the receiver let go.",
    obj(json::object()), [](const json&, Result& r) { closeSession(); r.text("closed"); }});
  TOOLS.push_back({"files", "The session folder's received files not yet placed (kept/) and its unfinished transfers.",
    obj({{"data_dir", P("string", "the folder (default the server's --data)")}}), [](const json& a, Result& r) {
      const std::string d = strArg(a, "data_dir", DATA);
      r.data({{"kept", jsonFrom([&](char* b, size_t c) { return liz_kept(d.c_str(), b, c); })},
              {"unfinished", jsonFrom([&](char* b, size_t c) { return liz_partials(d.c_str(), b, c); })}});
    }});

  // ---- the sender ----
  TOOLS.push_back({"sender_new", "Make the sender (as the apps' Send): a file's transfer, or the test stream. Replaces a sender already made. Configure it next.",
    obj({{"file", P("string", "the file to send; default the test stream")}, {"name", P("string", "the name its description carries (default the file's)")},
         {"seed", P("integer", "a file's schedule seed, so a send repeats (default random; the test stream has no schedule)")}}), [](const json& a, Result& r) {
      const std::string file = strArg(a, "file");
      if (file.empty() && a.contains("seed")) fail("seed: the test stream has no schedule to seed; give a file");
      closeSender();
      if (!file.empty()) senderBytes = readFile(file);
      const std::string name = strArg(a, "name", file.empty() ? "" : fs::u8path(file).filename().u8string());
      SENDER = liz_sender_new(file.empty() ? nullptr : senderBytes.data(), senderBytes.size(), name.c_str(), 0);
      if (!SENDER) fail("sender: " + lastError());
      if (a.contains("seed")) check(liz_sender_seed(SENDER, uint32_t(intArg(a, "seed", 0))), "seed");
      r.data({{"made", true}, {"bytes", senderBytes.size()}, {"test_stream", file.empty()}});
    }});
  TOOLS.push_back({"sender_configure", "The format the sender paints, on the CPU, the GPU or auto (the GPU where its first frames match the C). A re-pick keeps the transfer.",
    obj(withFormat({{"painter", P("string", "auto (default), gpu or cpu")}, {"threads", P("integer", "CPU painters (default 2)")},
                    {"refresh", {{"type", "array"}, {"items", {{"type", "integer"}}}, {"description", "six Refresh delays, 1 to 30, by tier (8-PSK 4/5, 8-PSK 2/3, 6/7, 3/4, 2/3, 1/2)"}}}})),
    [](const json& a, Result& r) {
      const liz_format f = formatOf(a);
      const std::string p = strArg(a, "painter", "auto");
      const int painter = p == "gpu" ? LIZ_PAINTER_GPU : p == "cpu" ? LIZ_PAINTER_CPU : LIZ_PAINTER_AUTO;
      check(liz_sender_configure(sender(), &f, painter, intArg(a, "threads", 2), ASSETS.empty() ? nullptr : ASSETS.c_str(), nullptr), "configure");
      if (a.contains("refresh") && a["refresh"].is_array() && a["refresh"].size() == LIZ_TIERS) {
        int every[LIZ_TIERS];
        for (int t = 0; t < LIZ_TIERS; t++) every[t] = a["refresh"][size_t(t)].get<int>();
        check(liz_sender_refresh(sender(), every), "refresh");
      }
      liz_geometry g{};
      liz_sender_geometry(sender(), &g);
      r.data({{"geometry", geometryJson(g)}});
    }});
  TOOLS.push_back({"sender_take", "The sender's next frame in order (as a screen takes it), shown scaled and written to `out` if given.",
    obj({{"out", P("string", "a .png or .pgm path for the full frame")}, {"view_side", P("integer", "the shown image's long side (default 512; 0 none)")},
         {"skip", P("integer", "frames taken and dropped first (default 0)")}}), [](const json& a, Result& r) {
      liz_sender* s = sender();
      liz_geometry g{};
      check(liz_sender_geometry(s, &g), "geometry (configure first)");
      Grey pic; pic.w = uint32_t(g.width); pic.h = uint32_t(g.height); pic.px.resize(size_t(g.width) * g.height);
      const int skip = std::max(0, intArg(a, "skip", 0));
      for (int k = 0; k <= skip; k++) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!liz_sender_take(s, pic.px.data(), g.width, LIZ_GREY8)) {
          if (std::chrono::steady_clock::now() > until) fail("no frame painted in 10 s");
          std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
      }
      const std::string out = strArg(a, "out");
      if (!out.empty()) writePicture(out, pic);
      r.data({{"geometry", geometryJson(g)}, {"out", out.empty() ? json(nullptr) : json(out)}});
      const int side = intArg(a, "view_side", 512);
      if (side > 0) r.image(png(shrink(pic, side)));
    }});
  TOOLS.push_back({"sender_stats", "The sender's stats: painter, frames painted ahead, the transfer's source blocks, cycle and pass, Refresh, errors.",
    obj(json::object()), [](const json&, Result& r) { const char* s = liz_sender_stats(sender()); const json j = json::parse(s ? s : "{}", nullptr, false); r.data(j.is_discarded() ? json(s ? s : "") : j); }});
  TOOLS.push_back({"sender_export", "Export a stream file (.lizard, LIZARD stream 1): the configured sender's frames painted ahead, which any receiver's upload camera decodes and a player loops. Blocks until written.",
    obj({{"path", P("string", "the .lizard to write")}, {"frames", P("integer", "frames (0: 2.5 cycles of the file's blocks; the test stream needs a count)")},
         {"level", P("integer", "zstd level (default 1)")}}, {"path"}), [](const json& a, Result& r) {
      const int n = check(liz_sender_export(sender(), strArg(a, "path").c_str(), intArg(a, "frames", 0), intArg(a, "level", 1), nullptr, nullptr), "export");
      r.data({{"frames", n}, {"path", strArg(a, "path")}});
    }});
  TOOLS.push_back({"sender_close", "Let the sender go.", obj(json::object()), [](const json&, Result& r) { closeSender(); r.text("closed"); }});

  // ---- the apps, through their control channel (lizard-ui Control.kt) ----
  TOOLS.push_back({"app_connect", "Connect to a running LIZARD app's control channel (off unless asked: the desktop app started with LIZARD_CONTROL=1, "
                   "the phone's after `adb shell setprop debug.lizard.control 1` and an app restart). With adb, forwards the phone's port first. Returns the app's state.",
    obj({{"port", P("integer", "the local port (default 47240)")}, {"adb", P("boolean", "run `adb forward` to the phone first")},
         {"serial", P("string", "the phone's adb serial where several are attached")}, {"device_port", P("integer", "the app's port on the phone (default 47240)")}}),
    [](const json& a, Result& r) {
      APP.close();
      APP.port = intArg(a, "port", 47240);
      if (a.value("adb", false)) {
        const std::string serial = strArg(a, "serial");
        for (char c : serial) if (!isalnum(uint8_t(c)) && !strchr("._:-", c)) fail("serial: letters, digits and . _ : - alone");
        const std::string cmd = "adb " + (serial.empty() ? std::string() : "-s " + serial + " ") + "forward tcp:" + std::to_string(APP.port) +
                                " tcp:" + std::to_string(intArg(a, "device_port", 47240));
        if (std::system(cmd.c_str()) != 0) fail("adb forward failed: " + cmd);
      }
      r.data(APP.call({{"op", "state"}})["state"]);
    }});
  TOOLS.push_back({"app_state", "The app's screen and what it shows: Home's lists; Send's or Receive's state, its details block and every settings fold "
                   "as data (each setting's type, title, value, options or range, and whether it is greyed).", obj(json::object()),
    [](const json&, Result& r) { r.data(APP.call({{"op", "state"}})["state"]); }});
  TOOLS.push_back({"app_go", "Go to a screen, as its buttons do (leaving Send stops a send; entering Receive starts its camera).",
    obj({{"screen", P("string", "home, send or receive")}}, {"screen"}),
    [](const json& a, Result& r) { r.data(APP.call({{"op", "go"}, {"screen", strArg(a, "screen")}})["state"]); }});
  TOOLS.push_back({"app_set", "Change a setting on the screen shown, by its title as app_state lists it, as a tap does: chips by an option's label, "
                   "a slider by its number, a text field by its text, Colours by {ink, paper}; \"Refresh\" six delays and \"Shares\" six numbers (or null) for the Band.",
    obj({{"title", P("string", "the setting's title")}, {"value", {{"description", "its new value"}}}}, {"title", "value"}),
    [](const json& a, Result& r) { r.data(APP.call({{"op", "set"}, {"title", strArg(a, "title")}, {"value", a.contains("value") ? a["value"] : json()}})["state"]); }});
  TOOLS.push_back({"app_press", "Press a button on the screen shown: start, stop, ok (close a popup), full, home, other (the swap), access, "
                   "kept:<label> (a received file's action), a button's label; on Home send, receive or exit (the desktop's).",
    obj({{"what", P("string", "what to press")}}, {"what"}),
    [](const json& a, Result& r) { r.data(APP.call({{"op", "press"}, {"what", strArg(a, "what")}})["state"]); }});
  TOOLS.push_back({"app_stats", "The app's raw stats: its receive session's (the receiver's, the camera's, the lock's) and its sender's, as the native side wrote them.",
    obj(json::object()), [](const json&, Result& r) { json s = APP.call({{"op", "stats"}}); s.erase("ok"); r.data(s); }});
  TOOLS.push_back({"app_shot", "A picture of the app's window (the phone's; the desktop app gives none).", obj(json::object()),
    [](const json&, Result& r) {
      const json s = APP.call({{"op", "shot"}});
      r.content.push_back({{"type", "image"}, {"data", s.value("png", std::string())}, {"mimeType", "image/png"}});
    }});
  TOOLS.push_back({"app_files", "Hand files to the app as its own ways in do: to Send (a broadcast), or to Receive's File camera (the desktop's).",
    obj({{"paths", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "absolute paths on the app's machine"}}}, {"to", P("string", "send (default) or receive")}}, {"paths"}),
    [](const json& a, Result& r) { r.data(APP.call({{"op", "files"}, {"paths", a.value("paths", json::array())}, {"to", strArg(a, "to", "send")}})["state"]); }});
}

// ---- the protocol --------------------------------------------------------------------------------------------------

const char* PROTOCOLS[] = {"2025-06-18", "2025-03-26", "2024-11-05"};

json handle(const std::string& method, const json& params) {
  if (method == "initialize") {
    std::string v = PROTOCOLS[0];
    if (params.contains("protocolVersion") && params["protocolVersion"].is_string())
      for (const char* p : PROTOCOLS) if (params["protocolVersion"] == p) v = p;
    return {{"protocolVersion", v}, {"capabilities", {{"tools", {{"listChanged", false}}}}},
            {"serverInfo", {{"name", "lizard"}, {"version", liz_version()}}},
            {"instructions", "LIZARD: a luminance-only animated 2D barcode carrying files over a screen and a camera. "
                             "lizard_format and lizard_pick for format arithmetic; lizard_paint and lizard_decode for one frame; lizard_roundtrip "
                             "for a file through the whole chain in-process; session_* for the receive session on a camera (session_open, "
                             "session_start, then session_stats and session_preview; files for what it received); sender_* for the sender's "
                             "frames and stream files; app_* to drive a running app (app_connect first). Versions 1 to 96 (16 sub-channels each), rings 64, 128 and 256."}};
  }
  if (method == "ping") return json::object();
  if (method == "tools/list") {
    json list = json::array();
    for (auto& t : TOOLS) list.push_back({{"name", t.name}, {"description", t.description}, {"inputSchema", t.schema}});
    return {{"tools", list}};
  }
  if (method == "tools/call") {
    const std::string name = params.value("name", "");
    const json args = params.contains("arguments") && params["arguments"].is_object() ? params["arguments"] : json::object();
    for (auto& t : TOOLS) {
      if (t.name != name) continue;
      Result r;
      try {
        t.run(args, r);
        return {{"content", r.content}, {"isError", false}};
      } catch (const Fail& f) {
        return {{"content", json::array({{{"type", "text"}, {"text", f.why}}})}, {"isError", true}};
      } catch (const std::exception& e) {
        return {{"content", json::array({{{"type", "text"}, {"text", std::string("failed: ") + e.what()}}})}, {"isError", true}};
      }
    }
    throw std::invalid_argument("no tool " + name);
  }
  throw std::out_of_range(method);
}

std::string defaultData() {
  if (const char* d = getenv("LIZARD_DATA")) return d;
#if defined(_WIN32)
  if (const char* l = getenv("LOCALAPPDATA")) return std::string(l) + "\\lizard-mcp";
#else
  if (const char* x = getenv("XDG_CACHE_HOME")) return std::string(x) + "/lizard-mcp";
  if (const char* h = getenv("HOME")) return std::string(h) + "/.cache/lizard-mcp";
#endif
  return (fs::temp_directory_path() / "lizard-mcp").u8string();
}

}  // namespace

int main(int argc, char** argv) {
  // ai: the protocol's own stdout, then fd 1 pointed at stderr: anything printed by what is linked goes to the log
  OUT = FDOPEN(DUP(1), "wb");
  DUP2(2, 1);
  DATA = defaultData();
  if (const char* a = getenv("LIZARD_ASSETS")) ASSETS = a;
#ifdef LIZ_ASSETS
  if (ASSETS.empty() && fs::exists(fs::u8path(LIZ_ASSETS "/setup"))) ASSETS = LIZ_ASSETS;
#endif
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string k = argv[i];
    if (k == "--assets") ASSETS = argv[i + 1];
    else if (k == "--data") DATA = argv[i + 1];
    else if (k == "--cache") CACHE = argv[i + 1];
    else { fprintf(stderr, "lizard_mcp: unknown %s (--assets DIR, --data DIR, --cache DIR)\n", argv[i]); return 2; }
  }
  addTools();
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line.empty()) continue;
    const json m = json::parse(line, nullptr, false);
    if (m.is_discarded() || !m.is_object()) { send({{"jsonrpc", "2.0"}, {"id", nullptr}, {"error", {{"code", -32700}, {"message", "parse error"}}}}); continue; }
    const bool request = m.contains("id");
    const std::string method = m.value("method", "");
    if (method.empty()) continue;   // ai: a response to nothing this server asked
    try {
      const json result = handle(method, m.contains("params") ? m["params"] : json::object());
      if (request) send({{"jsonrpc", "2.0"}, {"id", m["id"]}, {"result", result}});
    } catch (const std::out_of_range&) {
      if (request) send({{"jsonrpc", "2.0"}, {"id", m["id"]}, {"error", {{"code", -32601}, {"message", "no method " + method}}}});
    } catch (const std::invalid_argument& e) {
      if (request) send({{"jsonrpc", "2.0"}, {"id", m["id"]}, {"error", {{"code", -32602}, {"message", e.what()}}}});
    }
  }
  closeSender();
  closeSession();
  return 0;
}
