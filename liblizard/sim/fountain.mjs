// Wirehair V3 (WHV3K002), the transfer's fountain, for end-to-end runs: liblizard/src/fountain.cpp inside the codec's module
// (liblizard/build.sh), the instance sim/ob.mjs's default build shares. A file's source block is one Wirehair V3 source
// block of 364-byte symbols; a symbol's ESI is the low 32 bits of the bare ID.
import { baseModule, PAYLOAD } from "./ob.mjs";

let M;
export async function init(module) {
  if (!M) M = module ?? await baseModule();
  return M;
}

export class Encoder {
  constructor(message, blockBytes) {
    if (blockBytes !== PAYLOAD) throw new Error(`Expected ${PAYLOAD}-byte transfer symbols`);
    const p = M._malloc(Math.max(1, message.length));
    M.HEAPU8.set(message, p);
    this.h = M._wh_enc_new(p, message.length, 0);
    M._free(p);
    if (!this.h) throw new Error(`Wirehair V3 encoder: ${message.length} B`);
    this.blockBytes = blockBytes; this.buf = M._malloc(blockBytes);
    this.blocks = Math.ceil(message.length / blockBytes);
  }
  // Symbol `id`, blockBytes long (a source symbol past the message zero padded).
  block(id, out = new Uint8Array(this.blockBytes)) {
    if (M._wh_enc_symbol(this.h, id, this.buf)) throw new Error(`Wirehair V3 encode: symbol ${id}`);
    out.set(M.HEAPU8.subarray(this.buf, this.buf + this.blockBytes));
    return out;
  }
  free() { M._wh_enc_free(this.h); M._free(this.buf); }
}

export class Decoder {
  // Systematic and repair IDs occupy the full uint32 range.
  constructor(messageBytes, blockBytes) {
    if (blockBytes !== PAYLOAD) throw new Error(`Expected ${PAYLOAD}-byte transfer symbols`);
    this.h = M._wh_dec_new(messageBytes, 0);
    if (!this.h) throw new Error(`Wirehair V3 decoder: ${messageBytes} B`);
    Object.assign(this, { messageBytes, blockBytes, buf: M._malloc(blockBytes) });
  }
  // true once the block is whole, false for more.
  add(id, bytes) {
    M.HEAPU8.set(bytes.subarray(0, this.blockBytes), this.buf);
    const rc = M._wh_dec_add(this.h, id, this.buf);
    if (rc < 0) throw new Error(`Wirehair V3 decode: symbol ${id}`);
    return rc === 1;
  }
  recover() {
    const p = M._malloc(this.messageBytes);
    if (M._wh_dec_recover(this.h, p)) { M._free(p); throw new Error("Wirehair V3 recover before the block was whole"); }
    const out = M.HEAPU8.slice(p, p + this.messageBytes); M._free(p);
    return out;
  }
  free() { M._wh_dec_free(this.h); M._free(this.buf); }
}
