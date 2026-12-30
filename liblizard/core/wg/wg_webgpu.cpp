// ai: wg over the browser's WebGPU (Emscripten's emdawnwebgpu port; 2026-12-28). wg.h's rules are WebGPU's own, so
// ai: queue writes, zeroed new objects and a dispatch seeing what came before it are the API's, with no head, fills or
// ai: barriers of ours. Nothing here waits: a browser's WebGPU answers through the thread's event loop, and every
// ai: callback is AllowSpontaneous, so it runs there once the host's step has returned (one thread: the device's).
// ai: A submit's Ticket holds a state its callbacks update: the queue's work done, and the maps of the MAP_READ
// ai: buffers the command buffer wrote (Encoder::reads, each mapped as the command buffer is submitted, WebGPU
// ai: answering after the work; its bytes copied into the buffer's host copy, then unmapped). done() is both; read()
// ai: hands the host copy over. A MAP_WRITE buffer is host memory over a plain GPU buffer, written to it as a copy
// ai: reads it (a queue write, before the submit that holds the copy).
// ai: The features asked for where the adapter offers them: timestamp-query, shader-f16 (the f16 and int8 variants) and
// ai: subgroups (the -sg ones: the classifier's shuffles by 1 and 2, any subgroup size of 4 up, WebGPU's least); int8's
// ai: packed dot product WGSL's own language feature (its bytes kept four to a u32, so no 8-bit storage); no int16.
#include "wg.h"
#include <webgpu/webgpu.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>

namespace wg {
namespace {
double steadyMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
WGPUStringView sv(const std::string& s) { return {s.data(), s.size()}; }
std::string str(WGPUStringView v) { return v.data ? std::string(v.data, v.length == WGPU_STRLEN ? strlen(v.data) : v.length) : ""; }
WGPUDevice D(const Device* d) { return (WGPUDevice)d->mtl; }
WGPUQueue Q(const Device* d) { return (WGPUQueue)d->queue; }
WGPUBuffer B(const Buffer& b) { return (WGPUBuffer)b.mtl; }
uint64_t up4(uint64_t n) { return (n + 3) & ~3ull; }
uint64_t bytesOf(const Buffer& b) { return up4(std::max<uint64_t>(b.size, 16)); }

// ai: what openWebGPU made, for the next Device::create
struct Opened {
  WGPUInstance inst = nullptr;
  WGPUAdapter adapter = nullptr;
  WGPUDevice device = nullptr;
  WGPULimits lim = WGPU_LIMITS_INIT;
  bool timestamps = false, f16 = false, subgroups = false, dot = false;
  std::function<void(const std::string&)> done;
};
Opened* OPEN = nullptr;
// ai: the device the callbacks report to (one at a time; the uncaptured-error and loss callbacks carry no Device)
Device* THE = nullptr;
int errors = 0;
std::function<void()> WAKE;   // ai: webgpuOnAnswer's
// ai: A pipeline made (createPipeline) is compiled in the browser's GPU process before the queue goes past it, so the
// ai: first submit after one waits on its compile: on a cold shader cache seconds (the iGPU's first trial form past the
// ai: 4 s bound, 2026-12-29, 0.9 s warm). The next submit after any is preceded by a fence (a work-done callback with
// ai: nothing new on the queue), which answers once the GPU process has taken everything before it, the compiles
// ai: with it. Every submit queues behind those compiles, so no submit's hang clock runs while a fence is out: it
// ai: starts at the later of its submit and the last fence's answer (fencesClear), so the bound counts the GPU's work.
bool pipelinesMade = false;
int fencesOut = 0;
double fencesClear = 0;
void answered() { if (WAKE) WAKE(); }

void sync(const Buffer& b) { if (b.mapped && (b.usage & MAP_WRITE)) wgpuQueueWriteBuffer(Q(b.dev), B(b), 0, b.mapped, up4(b.size)); }
WGPUCommandEncoder CE(Encoder& e) { return (WGPUCommandEncoder)e.cb; }
void endOpen(Encoder& e) {
  if (e.open) { wgpuComputePassEncoderEnd((WGPUComputePassEncoder)e.enc); wgpuComputePassEncoderRelease((WGPUComputePassEncoder)e.enc); }
  e.enc = nullptr; e.open = 0; e.bound = false;
}
WGPUComputePassEncoder pass(Encoder& e) {
  if (!e.pipe || !e.group) throw Error("a dispatch before its pipeline or group");
  if (!e.open) { e.enc = wgpuCommandEncoderBeginComputePass(CE(e), nullptr); e.open = 1; e.bound = false; }
  auto p = (WGPUComputePassEncoder)e.enc;
  if (!e.bound) {
    wgpuComputePassEncoderSetPipeline(p, (WGPUComputePipeline)e.pipe->mtl);
    wgpuComputePassEncoderSetBindGroup(p, 0, (WGPUBindGroup)e.group->res.at(0), 0, nullptr);
    e.bound = true;
  }
  e.commands++;
  return p;
}
// ai: a MAP_READ destination, mapped as the command buffer is submitted (once a command buffer)
void wrote(Encoder& e, const Buffer& d) {
  if ((d.usage & MAP_READ) && std::find(e.reads.begin(), e.reads.end(), &d) == e.reads.end()) e.reads.push_back(const_cast<Buffer*>(&d));
}
WGPUTexelCopyTextureInfo at(const Texture& t, uint32_t layer, uint32_t y = 0) {
  WGPUTexelCopyTextureInfo i = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  i.texture = (WGPUTexture)t.mtl; i.origin = {0, y, layer}; i.aspect = WGPUTextureAspect_All;
  return i;
}

// ai: A submit's state, shared by its Ticket and its callbacks (a Ticket dropped before they answer leaves it to them).
struct Submitted {
  bool work = false, failed = false;
  int maps = 0;
};
using Shared = std::shared_ptr<Submitted>;
// ai: a map's answer: the bytes into the buffer's host copy, then unmapped. An answer other than success (the buffer
// ai: destroyed while it was mapping, the device lost) touches no buffer: it may be gone.
struct MapCall { Shared s; Buffer* b; uint64_t n; };
void mapped(WGPUMapAsyncStatus st, WGPUStringView, void* u, void*) {
  auto* m = (MapCall*)u;
  if (st == WGPUMapAsyncStatus_Success) {
    memcpy(m->b->mapped, wgpuBufferGetConstMappedRange(B(*m->b), 0, (size_t)m->n), (size_t)m->n);
    wgpuBufferUnmap(B(*m->b));
    m->b->mapping--;
  } else m->s->failed = true;
  m->s->maps--;
  delete m;
  answered();
}

// ai: the limits the decoder's kernels and buffers need, at the adapter's own (WebGPU's defaults are below them)
WGPULimits asked(const WGPULimits& a) {
  WGPULimits l = WGPU_LIMITS_INIT;
  l.maxStorageBuffersPerShaderStage = a.maxStorageBuffersPerShaderStage;
  l.maxComputeInvocationsPerWorkgroup = a.maxComputeInvocationsPerWorkgroup;
  l.maxComputeWorkgroupSizeX = a.maxComputeWorkgroupSizeX;
  l.maxComputeWorkgroupSizeY = a.maxComputeWorkgroupSizeY;
  l.maxComputeWorkgroupStorageSize = a.maxComputeWorkgroupStorageSize;
  l.maxComputeWorkgroupsPerDimension = a.maxComputeWorkgroupsPerDimension;
  l.maxStorageBufferBindingSize = a.maxStorageBufferBindingSize;
  l.maxBufferSize = a.maxBufferSize;
  l.maxTextureArrayLayers = a.maxTextureArrayLayers;
  return l;
}
void opened(const std::string& why) {
  auto done = std::move(OPEN->done);
  if (!why.empty()) {
    if (OPEN->adapter) wgpuAdapterRelease(OPEN->adapter);
    if (OPEN->inst) wgpuInstanceRelease(OPEN->inst);
    delete OPEN; OPEN = nullptr;
  }
  done(why);
}
}  // namespace

int webgpuErrors() { return errors; }
void webgpuOnAnswer(std::function<void()> wake) { WAKE = std::move(wake); }

void openWebGPU(std::function<void(const std::string& error)> done) {
  if (OPEN) { done("a WebGPU device is already being asked for"); return; }
  OPEN = new Opened();
  OPEN->done = std::move(done);
  OPEN->inst = wgpuCreateInstance(nullptr);
  if (!OPEN->inst) return opened("no WebGPU here");
  WGPURequestAdapterOptions ao = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
  ao.powerPreference = WGPUPowerPreference_HighPerformance;
  WGPURequestAdapterCallbackInfo ac = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
  ac.mode = WGPUCallbackMode_AllowSpontaneous;
  ac.callback = [](WGPURequestAdapterStatus st, WGPUAdapter a, WGPUStringView m, void*, void*) {
    if (st != WGPURequestAdapterStatus_Success || !a) return opened("no WebGPU adapter: " + str(m));
    OPEN->adapter = a;
    wgpuAdapterGetLimits(a, &OPEN->lim);
    WGPULimits ask = asked(OPEN->lim);
    WGPUDeviceDescriptor dd = WGPU_DEVICE_DESCRIPTOR_INIT;
    dd.requiredLimits = &ask;
    static WGPUFeatureName want[3];
    size_t nw = 0;
    OPEN->timestamps = wgpuAdapterHasFeature(a, WGPUFeatureName_TimestampQuery);
    OPEN->f16 = wgpuAdapterHasFeature(a, WGPUFeatureName_ShaderF16);
    OPEN->subgroups = wgpuAdapterHasFeature(a, WGPUFeatureName_Subgroups);
    OPEN->dot = wgpuInstanceHasWGSLLanguageFeature(OPEN->inst, WGPUWGSLLanguageFeatureName_Packed4x8IntegerDotProduct);
    if (OPEN->timestamps) want[nw++] = WGPUFeatureName_TimestampQuery;
    if (OPEN->f16) want[nw++] = WGPUFeatureName_ShaderF16;
    if (OPEN->subgroups) want[nw++] = WGPUFeatureName_Subgroups;
    dd.requiredFeatureCount = nw; dd.requiredFeatures = want;
    dd.uncapturedErrorCallbackInfo.callback = [](WGPUDevice const*, WGPUErrorType t, WGPUStringView m, void*, void*) {
      if (errors++ < 12 && THE) THE->log("WebGPU error " + std::to_string((int)t) + ": " + str(m).substr(0, 900));
    };
    dd.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    dd.deviceLostCallbackInfo.callback = [](WGPUDevice const*, WGPUDeviceLostReason r, WGPUStringView m, void*, void*) {
      if (THE && r != WGPUDeviceLostReason_Destroyed) { THE->lost = true; THE->log("WebGPU device lost: " + str(m)); }
      answered();
    };
    WGPURequestDeviceCallbackInfo dc = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    dc.mode = WGPUCallbackMode_AllowSpontaneous;
    dc.callback = [](WGPURequestDeviceStatus st, WGPUDevice d, WGPUStringView m, void*, void*) {
      if (st != WGPURequestDeviceStatus_Success || !d) return opened("no WebGPU device: " + str(m));
      OPEN->device = d;
      opened("");
    };
    wgpuAdapterRequestDevice(a, &dd, dc);
  };
  wgpuInstanceRequestAdapter(OPEN->inst, &ao, ac);
}

std::string Device::autoId(char kind) { return std::string("n") + kind + std::to_string(nextId++); }
bool Device::has(const char*) const { return false; }

std::unique_ptr<Device> Device::create(const std::string&, bool, std::function<void(const std::string&)> log, const DeviceExtras&) {
  if (!OPEN || !OPEN->device) throw Error("no WebGPU device asked for (openWebGPU)");
  auto d = std::make_unique<Device>();
  d->log = log ? log : [](const std::string&) {};
  const WGPULimits& lim = OPEN->lim;
  WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
  wgpuAdapterGetInfo(OPEN->adapter, &info);
  d->name = str(info.vendor) + " " + str(info.architecture) + " " + str(info.description);
  d->driver = "WebGPU";
  d->vendorId = info.vendorID; d->deviceId = info.deviceID;
  d->kind = info.adapterType == WGPUAdapterType_DiscreteGPU ? Kind::Discrete : info.adapterType == WGPUAdapterType_IntegratedGPU ? Kind::Integrated
          : info.adapterType == WGPUAdapterType_CPU ? Kind::Cpu : Kind::Other;
  wgpuAdapterInfoFreeMembers(info);
  d->mtl = OPEN->device;
  d->queue = wgpuDeviceGetQueue(OPEN->device);
  d->features.timestamps = OPEN->timestamps;
  d->features.f16 = d->features.storage16 = OPEN->f16;
  d->features.subgroupShuffle = OPEN->subgroups;
  d->features.int8 = d->features.dot = OPEN->dot;
  wgpuAdapterRelease(OPEN->adapter);
  wgpuInstanceRelease(OPEN->inst);
  delete OPEN; OPEN = nullptr;
  auto& L = d->limits;
  // ai: WebGPU states no memory size: the device's budget is the decoder's own (FrontHalf's), held to the buffer limit
  L.maxBufferSize = lim.maxBufferSize; L.maxStorageBufferRange = lim.maxStorageBufferBindingSize; L.deviceLocalBytes = 4ull << 30;
  L.maxComputeSharedMemorySize = lim.maxComputeWorkgroupStorageSize; L.maxPerStageStorageBuffers = lim.maxStorageBuffersPerShaderStage;
  L.maxImageArrayLayers = lim.maxTextureArrayLayers; L.maxComputeWorkGroupInvocations = lim.maxComputeInvocationsPerWorkgroup;
  L.maxUniformBufferRange = lim.maxUniformBufferBindingSize; L.minStorageAlign = lim.minStorageBufferOffsetAlignment;
  L.minUniformAlign = lim.minUniformBufferOffsetAlignment;
  if (const char* h = getenv("LIZ_HANG_MS")) d->hangMs = (uint32_t)atoi(h);
  else d->hangMs = d->kind == Kind::Cpu ? 0 : HANG_MS;
  THE = d.get();
  d->log("device " + d->name + ": " + std::to_string(L.maxPerStageStorageBuffers) + " storage buffers, " + std::to_string(L.maxComputeWorkGroupInvocations) +
         " lanes, " + std::to_string(L.maxComputeSharedMemorySize) + " B shared" + (d->features.timestamps ? ", timestamps" : "") +
         (d->features.f16 ? ", f16" : "") + (d->features.subgroupShuffle ? ", subgroups" : "") + (d->features.dot ? ", packed dot" : ""));
  return d;
}
Device::~Device() {
  if (THE == this) THE = nullptr;
  if (linear) wgpuSamplerRelease((WGPUSampler)linear);
  if (queue) wgpuQueueRelease(Q(this));
  if (mtl) { wgpuDeviceDestroy(D(this)); wgpuDeviceRelease(D(this)); }
}
// ai: WebGPU destroys an object in use once the work submitted before it is done, so a teardown needs no wait
void Device::waitIdle() {}
void Device::loadCache(const std::string&) {}
void Device::saveCache() {}
void Device::flushMapped(Buffer&) {}
void Device::flush() {}
void Device::waitQueue2() {}

std::shared_ptr<Buffer> Device::createBuffer(uint64_t size, uint32_t usage, const std::string& tag, bool) {
  auto b = std::make_shared<Buffer>();
  b->dev = this; b->size = size; b->usage = usage; b->id = tag.empty() ? autoId('b') : tag;
  const uint64_t len = bytesOf(*b);
  WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
  bd.label = sv(b->id); bd.size = len;
  bd.usage = (usage & MAP_READ) ? (WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst) : ((usage & ~(uint32_t)MAP_WRITE) | WGPUBufferUsage_CopyDst | WGPUBufferUsage_CopySrc);
  b->mtl = wgpuDeviceCreateBuffer(D(this), &bd);
  if (!b->mtl) throw OutOfMemory("no WebGPU buffer of " + std::to_string(size) + " B");
  if (usage & (MAP_READ | MAP_WRITE)) {
    b->mapped = (uint8_t*)calloc(1, (size_t)len);
    if (!b->mapped) { wgpuBufferRelease(B(*b)); b->mtl = nullptr; throw OutOfMemory("no host copy of " + std::to_string(size) + " B"); }
  }
  allocated += size;
  return b;
}
Buffer::~Buffer() {
  if (!dev || !mtl) return;
  dev->allocated -= size;
  free(mapped);
  wgpuBufferDestroy((WGPUBuffer)mtl);
  wgpuBufferRelease((WGPUBuffer)mtl);
}

std::shared_ptr<Texture> Device::createTexture(uint32_t w, uint32_t h, uint32_t layers, const std::string& tag, bool) {
  auto t = std::make_shared<Texture>();
  t->dev = this; t->w = w; t->h = h; t->layers = layers; t->id = tag.empty() ? autoId('t') : tag;
  WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
  td.label = sv(t->id); td.size = {w, h, layers}; td.format = WGPUTextureFormat_R8Unorm; td.dimension = WGPUTextureDimension_2D;
  td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc;
  t->mtl = wgpuDeviceCreateTexture(D(this), &td);
  if (!t->mtl) throw OutOfMemory("no WebGPU texture of " + std::to_string(w) + " x " + std::to_string(h) + " x " + std::to_string(layers));
  allocated += (uint64_t)w * h * layers;
  return t;
}
Texture::~Texture() { if (!dev || !mtl) return; dev->allocated -= (uint64_t)w * h * layers; wgpuTextureDestroy((WGPUTexture)mtl); wgpuTextureRelease((WGPUTexture)mtl); }

// ai: a layout's WebGPU objects (its bind group layout and the pipeline layout over it), kept by its address: wg.h's
// ai: struct has no field for them off Vulkan
namespace {
struct LayoutObjects { WGPUBindGroupLayout group; WGPUPipelineLayout pipe; };
std::unordered_map<const BindGroupLayout*, LayoutObjects>& layouts() { static std::unordered_map<const BindGroupLayout*, LayoutObjects> m; return m; }
std::unordered_map<const QuerySet*, WGPUQuerySet>& sets() { static std::unordered_map<const QuerySet*, WGPUQuerySet> m; return m; }
}  // namespace

std::shared_ptr<BindGroupLayout> Device::createBindGroupLayout(const std::vector<Bind>& entries, const std::string& tag) {
  auto L = std::make_shared<BindGroupLayout>();
  L->dev = this; L->entries = entries; L->id = tag.empty() ? autoId('L') : tag;
  std::vector<WGPUBindGroupLayoutEntry> es;
  es.reserve(entries.size());
  for (size_t i = 0; i < entries.size(); i++) {
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = (uint32_t)i; e.visibility = WGPUShaderStage_Compute;
    switch (entries[i]) {
      case Bind::Tex: e.texture.sampleType = WGPUTextureSampleType_Float; e.texture.viewDimension = WGPUTextureViewDimension_2DArray; break;
      case Bind::RO: e.buffer.type = WGPUBufferBindingType_ReadOnlyStorage; break;
      case Bind::RW: e.buffer.type = WGPUBufferBindingType_Storage; break;
      case Bind::Uniform: e.buffer.type = WGPUBufferBindingType_Uniform; break;
      case Bind::Sampler: e.sampler.type = WGPUSamplerBindingType_Filtering; break;
    }
    es.push_back(e);
  }
  WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
  ld.label = sv(L->id); ld.entryCount = es.size(); ld.entries = es.data();
  auto g = wgpuDeviceCreateBindGroupLayout(D(this), &ld);
  WGPUPipelineLayoutDescriptor pd = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
  pd.bindGroupLayoutCount = 1; pd.bindGroupLayouts = &g;
  layouts()[L.get()] = {g, wgpuDeviceCreatePipelineLayout(D(this), &pd)};
  return L;
}
BindGroupLayout::~BindGroupLayout() {
  auto it = layouts().find(this);
  if (it == layouts().end()) return;
  wgpuBindGroupLayoutRelease(it->second.group); wgpuPipelineLayoutRelease(it->second.pipe);
  layouts().erase(it);
}

// ai: <folder>/name.wgsl, the folder "wgsl" unless named (gen's out/wgsl)
Module readModule(const Read& read, const std::string& name, const std::string& folder) {
  auto src = read((folder.empty() ? std::string("wgsl") : folder) + "/" + name + ".wgsl");
  if (src.empty()) throw Error("no WGSL for " + name);
  Module m; m.name = name; m.msl.assign(src.begin(), src.end()); m.entry = "main";
  return m;
}
Module readModule(const std::string& dir, const std::string& name) {
  return readModule([&](const std::string& rel) {
    std::ifstream f(std::filesystem::u8path(dir + "/" + rel), std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  }, name);
}

std::shared_ptr<Pipeline> Device::createPipeline(const Module& m, std::shared_ptr<BindGroupLayout> bgl, const std::string& tag, const std::string& label, const std::vector<uint32_t>& spec) {
  if (!spec.empty()) throw Error("specialisation constants on WebGPU: not in this backend");
  auto p = std::make_shared<Pipeline>();
  p->dev = this; p->bgl = bgl; p->id = tag.empty() ? autoId('p') : tag; p->label = label;
  WGPUShaderSourceWGSL w = WGPU_SHADER_SOURCE_WGSL_INIT;
  w.code = sv(m.msl);
  WGPUShaderModuleDescriptor sd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
  sd.nextInChain = &w.chain; sd.label = sv(m.name);
  auto sm = wgpuDeviceCreateShaderModule(D(this), &sd);
  const std::string lab = p->id + " " + label;
  WGPUComputePipelineDescriptor cd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
  cd.label = sv(lab); cd.layout = layouts().at(bgl.get()).pipe; cd.compute.module = sm; cd.compute.entryPoint = sv(m.entry);
  p->mtl = wgpuDeviceCreateComputePipeline(D(this), &cd);
  pipelinesMade = true;
  wgpuShaderModuleRelease(sm);
  return p;
}
Pipeline::~Pipeline() { if (mtl) wgpuComputePipelineRelease((WGPUComputePipeline)mtl); }

std::shared_ptr<BindGroup> Device::createBindGroup(std::shared_ptr<BindGroupLayout> bgl, const std::vector<Resource>& entries, const std::string& tag) {
  auto g = std::make_shared<BindGroup>();
  g->dev = this; g->bgl = bgl; g->id = tag.empty() ? autoId('g') : tag;
  const size_t ns = (size_t)std::count(bgl->entries.begin(), bgl->entries.end(), Bind::Sampler);
  if (entries.size() + ns != bgl->entries.size())
    throw Error("bind group on " + bgl->id + ": " + std::to_string(entries.size()) + " entries for " + std::to_string(bgl->entries.size() - ns));
  std::vector<WGPUBindGroupEntry> es;
  std::vector<WGPUTextureView> views;
  es.reserve(bgl->entries.size());
  for (size_t i = 0, k = 0; i < bgl->entries.size(); i++) {
    WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
    e.binding = (uint32_t)i;
    if (bgl->entries[i] == Bind::Sampler) {
      if (!linear) {
        WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;   // ai: bilinear, clamped to the edge (both address modes' default)
        sd.magFilter = sd.minFilter = WGPUFilterMode_Linear;
        linear = wgpuDeviceCreateSampler(D(this), &sd);
      }
      e.sampler = (WGPUSampler)linear;
      es.push_back(e);
      continue;
    }
    if (bgl->entries[i] == Bind::Tex) {
      WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
      vd.dimension = WGPUTextureViewDimension_2DArray;
      views.push_back(wgpuTextureCreateView((WGPUTexture)entries[k].tex->mtl, &vd));
      e.textureView = views.back();
    } else { e.buffer = B(*entries[k].buf); e.size = WGPU_WHOLE_SIZE; }
    es.push_back(e);
    k++;
  }
  WGPUBindGroupDescriptor gd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
  gd.label = sv(g->id); gd.layout = layouts().at(bgl.get()).group; gd.entryCount = es.size(); gd.entries = es.data();
  g->res.push_back(wgpuDeviceCreateBindGroup(D(this), &gd));
  for (auto v : views) wgpuTextureViewRelease(v);
  return g;
}
BindGroup::~BindGroup() { if (!res.empty() && res[0]) wgpuBindGroupRelease((WGPUBindGroup)res[0]); }

std::shared_ptr<QuerySet> Device::createQuerySet(uint32_t count, const std::string& tag) {
  auto q = std::make_shared<QuerySet>();
  q->dev = this; q->count = count; q->id = tag;
  if (features.timestamps) {
    WGPUQuerySetDescriptor qd = WGPU_QUERY_SET_DESCRIPTOR_INIT;
    qd.type = WGPUQueryType_Timestamp; qd.count = count;
    sets()[q.get()] = wgpuDeviceCreateQuerySet(D(this), &qd);
  }
  return q;
}
QuerySet::~QuerySet() { auto it = sets().find(this); if (it != sets().end()) { wgpuQuerySetDestroy(it->second); wgpuQuerySetRelease(it->second); sets().erase(it); } }

void Device::writeBuffer(Buffer& b, uint64_t off, const void* data, uint64_t size) {
  if (off + size > b.size) throw Error("writeBuffer past " + b.id);
  upload(b, off, data, size);
}
// ai: a queue write, its length rounded up to WebGPU's 4 bytes (the tail's last word padded with zeros)
void Device::upload(Buffer& b, uint64_t off, const void* data, uint64_t size) {
  if (off + size > b.size) throw Error("upload past " + b.id);
  const uint64_t whole = size & ~3ull;
  if (whole) wgpuQueueWriteBuffer(Q(this), B(b), off, data, (size_t)whole);
  if (size & 3) { uint32_t last = 0; memcpy(&last, (const uint8_t*)data + whole, size & 3); wgpuQueueWriteBuffer(Q(this), B(b), off + whole, &last, 4); }
}
Encoder Device::encoder() { Encoder e; e.dev = this; e.cb = wgpuDeviceCreateCommandEncoder(D(this), nullptr); return e; }
Encoder::Encoder(Encoder&& o) noexcept { *this = std::move(o); }
Encoder& Encoder::operator=(Encoder&& o) noexcept {
  if (this == &o) return *this;
  if (cb) { endOpen(*this); wgpuCommandEncoderRelease(CE(*this)); }
  dev = o.dev; cb = o.cb; enc = o.enc; open = o.open; group = o.group; bound = o.bound; commands = o.commands; inPass = o.inPass;
  passQs = o.passQs; passEnd = o.passEnd; reset = std::move(o.reset); reads = std::move(o.reads); pipe = o.pipe;
  o.cb = o.enc = nullptr; o.open = 0;
  return *this;
}
Encoder::~Encoder() { if (cb) { endOpen(*this); wgpuCommandEncoderRelease(CE(*this)); } }
void Encoder::hazard() { commands++; }
void Encoder::beginComputePass(QuerySet* qs, int begin, int end) {
  inPass = true; passQs = qs; passEnd = end;
  if (!qs || !sets().count(qs) || (begin < 0 && end < 0)) return;
  endOpen(*this);
  WGPUPassTimestampWrites w = WGPU_PASS_TIMESTAMP_WRITES_INIT;
  w.querySet = sets().at(qs);
  if (begin >= 0) w.beginningOfPassWriteIndex = (uint32_t)begin;
  if (end >= 0) w.endOfPassWriteIndex = (uint32_t)end;
  WGPUComputePassDescriptor cd = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
  cd.timestampWrites = &w;
  enc = wgpuCommandEncoderBeginComputePass(CE(*this), &cd); open = 1; bound = false;
}
void Encoder::endPass() { inPass = false; passQs = nullptr; endOpen(*this); }
void Encoder::setPipeline(const Pipeline& p) { if (pipe != &p) bound = false; pipe = &p; }
void Encoder::setBindGroup(const BindGroup& g) { if (group != &g) bound = false; group = &g; }
void Encoder::dispatch(uint32_t x, uint32_t y, uint32_t z) { if (x && y && z) wgpuComputePassEncoderDispatchWorkgroups(pass(*this), x, y, z); }
void Encoder::dispatchAlongside(uint32_t x, uint32_t y, uint32_t z) { dispatch(x, y, z); }
void Encoder::dispatchIndirect(const Buffer& b, uint64_t o) { wgpuComputePassEncoderDispatchWorkgroupsIndirect(pass(*this), B(b), o); }
void Encoder::dispatchIndirectAlongside(const Buffer& b, uint64_t o) { dispatchIndirect(b, o); }
void Encoder::copyBufferToBuffer(const Buffer& s, uint64_t so, const Buffer& d, uint64_t o, uint64_t n) {
  if (!n) return;
  endOpen(*this); sync(s); commands++;
  wgpuCommandEncoderCopyBufferToBuffer(CE(*this), B(s), so, B(d), o, up4(n));
  wrote(*this, d);
}
// ai: r8 rows of any width: the host's own bytes through the queue (no row alignment there), a device buffer's a row a
// ai: copy (WebGPU's 256-byte row pitch holds for a copy of more than one row alone)
void Encoder::copyBufferToTexture(const Buffer& s, uint64_t off, uint32_t stride, const Texture& t, uint32_t layer, uint32_t w, uint32_t h) {
  endOpen(*this); commands++;
  const uint32_t row = stride ? stride : w;
  if (s.mapped) {
    auto i = at(t, layer);
    WGPUTexelCopyBufferLayout l = {0, row, h};
    WGPUExtent3D e = {w, h, 1};
    wgpuQueueWriteTexture(Q(dev), &i, s.mapped + off, (size_t)row * (h - 1) + w, &l, &e);
    return;
  }
  for (uint32_t y = 0; y < h; y++) {
    auto i = at(t, layer, y);
    WGPUTexelCopyBufferInfo b = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    b.buffer = B(s); b.layout.offset = off + (uint64_t)y * row;
    WGPUExtent3D e = {w, 1, 1};
    wgpuCommandEncoderCopyBufferToTexture(CE(*this), &b, &i, &e);
  }
}
void Encoder::copyTextureToTexture(const Texture& s, uint32_t sl, const Texture& d, uint32_t dl, uint32_t w, uint32_t h) {
  endOpen(*this); commands++;
  auto a = at(s, sl), b = at(d, dl);
  WGPUExtent3D e = {w, h, 1};
  wgpuCommandEncoderCopyTextureToTexture(CE(*this), &a, &b, &e);
}
// ai: rows of w bytes: in one copy where w is WebGPU's 256-byte pitch, else a row a copy
void Encoder::copyTextureToBuffer(const Texture& s, uint32_t layer, uint32_t w, uint32_t h, const Buffer& d, uint64_t off) {
  endOpen(*this); commands++;
  const bool whole = w % 256 == 0;
  for (uint32_t y = 0; y < h; y += whole ? h : 1) {
    auto i = at(s, layer, y);
    WGPUTexelCopyBufferInfo b = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    b.buffer = B(d); b.layout.offset = off + (uint64_t)y * w;
    if (whole) { b.layout.bytesPerRow = w; b.layout.rowsPerImage = h; }
    WGPUExtent3D e = {w, whole ? h : 1, 1};
    wgpuCommandEncoderCopyTextureToBuffer(CE(*this), &i, &b, &e);
  }
  wrote(*this, d);
}
void Encoder::clearBuffer(const Buffer& b, uint64_t o, uint64_t n) {
  if (n == ~0ull) n = b.size - o;
  if (!n) return;
  endOpen(*this); commands++;
  wgpuCommandEncoderClearBuffer(CE(*this), B(b), o, up4(n));
}
void Encoder::resolveQuerySet(const QuerySet& q, uint32_t first, uint32_t n, const Buffer& d, uint64_t o) {
  auto it = sets().find(&q);
  if (it == sets().end()) { clearBuffer(d, o, 8ull * n); return; }
  endOpen(*this); commands++;
  wgpuCommandEncoderResolveQuerySet(CE(*this), it->second, first, n, B(d), o);
  wrote(*this, d);
}

std::shared_ptr<Ticket> Device::submit(Encoder& e) {
  if (e.inPass) throw Error("submit with a pass open");
  if (lost) throw Lost("the device is lost");
  endOpen(e);
  auto t = std::make_shared<Ticket>();
  t->dev = this;
  auto cb = wgpuCommandEncoderFinish(CE(e), nullptr);
  wgpuCommandEncoderRelease(CE(e)); e.cb = nullptr;
  auto s = std::make_shared<Submitted>();
  if (pipelinesMade) {
    pipelinesMade = false;
    fencesOut++;
    WGPUQueueWorkDoneCallbackInfo fi = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
    fi.mode = WGPUCallbackMode_AllowSpontaneous;
    fi.callback = [](WGPUQueueWorkDoneStatus, WGPUStringView, void*, void*) {
      if (!--fencesOut) fencesClear = steadyMs();
      answered();
    };
    wgpuQueueOnSubmittedWorkDone(Q(this), fi);
  }
  wgpuQueueSubmit(Q(this), 1, &cb);
  wgpuCommandBufferRelease(cb);
  WGPUQueueWorkDoneCallbackInfo ci = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
  ci.mode = WGPUCallbackMode_AllowSpontaneous;
  ci.userdata1 = new Shared(s);
  ci.callback = [](WGPUQueueWorkDoneStatus st, WGPUStringView, void* u, void*) {
    auto* p = (Shared*)u;
    (*p)->work = true;
    if (st != WGPUQueueWorkDoneStatus_Success) (*p)->failed = true;
    delete p;
    answered();
  };
  wgpuQueueOnSubmittedWorkDone(Q(this), ci);
  for (Buffer* b : e.reads) {
    if (b->mapping) throw Error("a map of " + b->id + " asked for while one is pending");
    const uint64_t n = bytesOf(*b);
    WGPUBufferMapCallbackInfo mc = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    mc.mode = WGPUCallbackMode_AllowSpontaneous;
    mc.userdata1 = new MapCall{s, b, n};
    mc.callback = mapped;
    b->mapping++; s->maps++;
    wgpuBufferMapAsync(B(*b), WGPUMapMode_Read, 0, (size_t)n, mc);
  }
  e.reads.clear();
  t->cb = new Shared(std::move(s));
  t->t0 = steadyMs();
  return t;
}
bool Ticket::done() {
  if (finished) return true;
  const Submitted& s = **(Shared*)cb;
  if (dev->lost) throw Lost("the device is lost");
  if (s.work && !s.maps) {
    if (s.failed) { dev->lost = true; throw Lost("a submit or its read-back failed"); }
    finished = true;
    return true;
  }
  if (dev->hangMs && !fencesOut && steadyMs() - std::max(t0, fencesClear) > dev->hangMs) hung();
  return false;
}
// ai: a browser has no blocking wait: a caller waits only for a ticket done() has passed
void Ticket::wait() { if (!done()) throw Error("a blocking wait on WebGPU, for a submit not yet done"); }
void Ticket::hung() { dev->lost = true; throw Lost("a submit not done in " + std::to_string(dev->hangMs) + " ms"); }
Ticket::~Ticket() { delete (Shared*)cb; }
// ai: one queue: a copy submitted on it is ordered after everything before it, so the copy needs no wait of its own
void Device::copyOnQueue2(const Buffer& s, uint64_t so, const Buffer& d, uint64_t o, uint64_t n) { Encoder e = encoder(); e.copyBufferToBuffer(s, so, d, o, n); submit(e); }

const uint8_t* Device::read(Buffer& b, uint64_t off, uint64_t size) {
  if (!(b.usage & MAP_READ)) throw Error("read of " + b.id + ", which is not MAP_READ");
  if (b.mapping) throw Error("read of " + b.id + " before its submit is done");
  if (off + size > bytesOf(b)) throw Error("read past " + b.id);
  return b.mapped + off;
}
}  // namespace wg
