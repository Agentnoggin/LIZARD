// A value every lane of the workgroup reads after one lane wrote it to workgroup memory: a barrier, the read, a
// barrier (the next write waits for every read).
__generic<T> [ForceInline] T uniformLoad(__ref groupshared T v) {
  __target_switch {
  case wgsl: __intrinsic_asm "workgroupUniformLoad(&($0))";
  default: { GroupMemoryBarrierWithGroupSync(); T r = v; GroupMemoryBarrierWithGroupSync(); return r; }
  }
}
#define UNIFORM_LOAD(DECL, SRC) DECL = uniformLoad(SRC);
// The workgroup's storage-buffer writes visible to its every lane, with the barrier (device scope: RADV did not show a
// workgroup-scope storage barrier's writes to the other lanes, 2026-11-16)
#define STORAGE_BARRIER DeviceMemoryBarrierWithGroupSync();
