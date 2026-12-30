// Internal interface between asr_shim.c and the TinyASR backend
// (asr_tinyasr.c). Opaque state; not part of the public hex_host ABI.
#ifndef HEX_HOST_ASR_TINYASR_H
#define HEX_HOST_ASR_TINYASR_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct HexTinyasrState HexTinyasrState;

// Loads the gzip-compressed TinyASR model at `path` plus its
// `tinyasr-silero-vad.onnx.gz` companion from the same directory, inflated in
// memory. Returns NULL on failure with a message in `err` (when provided).
HexTinyasrState *hex_tinyasr_load(const char *path, uint32_t n_threads, char *err, size_t err_cap);

void hex_tinyasr_free(HexTinyasrState *st);
void hex_tinyasr_clear(HexTinyasrState *st);

// Offline transcription mirroring hex_asr_shim_transcribe semantics:
// >= 0 = composed text length (copied to `out` when it fits; fetch the full
// text via hex_tinyasr_text), -2 = aborted, -1 = error (message in `out`,
// its length in out_meta[0]).
int64_t hex_tinyasr_transcribe(HexTinyasrState *st, const atomic_bool *abort_flag,
                               const float *pcm, size_t n_samples,
                               const uint8_t *lang, size_t lang_len,
                               uint64_t *out_meta, size_t meta_cap, uint8_t *out, size_t out_cap);

const char *hex_tinyasr_text(const HexTinyasrState *st);
uint64_t hex_tinyasr_text_len(const HexTinyasrState *st);
uint32_t hex_tinyasr_seg_count(const HexTinyasrState *st);
bool hex_tinyasr_seg(const HexTinyasrState *st, uint32_t idx, int64_t *t0_ms, int64_t *t1_ms, const char **text);

#endif // HEX_HOST_ASR_TINYASR_H
