// TinyASR backend for the ASR shim (Indonesian/Malay Zipformer INT4).
// Models are stored gzip-compressed on disk (`tinyasr-id-ms.tzf.gz` plus the
// companion `tinyasr-silero-vad.onnx.gz`) and inflated in memory for
// tinyasr_load, which copies both buffers. Offline file transcription only;
// see asr_tinyasr.h. macOS/Linux only (not compiled on Windows).
#include "asr_tinyasr.h"
#include "tinyasr.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

typedef struct {
    int64_t t0_ms;
    int64_t t1_ms;
    char   *text;
} HexTinyasrSeg;

struct HexTinyasrState {
    tinyasr_models *models;
    char           *text;
    HexTinyasrSeg  *segs;
    uint32_t        nsegs;
};

static unsigned char *tinyasr_read_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz + 1u);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return NULL; }
    fclose(f);
    buf[sz] = '\0';
    *out_len = (size_t)sz;
    return buf;
}

static unsigned char *tinyasr_gunzip(const unsigned char *in, size_t in_len, size_t *out_len) {
    if (in_len > 0x7fffffffu) return NULL;
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, 31) != Z_OK) return NULL;
    zs.next_in = (Bytef *)(void *)in;
    zs.avail_in = (uInt)in_len;
    size_t cap = in_len * 3u + 65536u;
    unsigned char *buf = (unsigned char *)malloc(cap);
    if (!buf) { inflateEnd(&zs); return NULL; }
    int ret = Z_OK;
    while (ret != Z_STREAM_END) {
        if ((size_t)zs.total_out >= cap) {
            size_t ncap = cap * 2u;
            unsigned char *nb = (unsigned char *)realloc(buf, ncap);
            if (!nb) { free(buf); inflateEnd(&zs); return NULL; }
            buf = nb;
            cap = ncap;
        }
        zs.next_out = buf + (size_t)zs.total_out;
        zs.avail_out = (uInt)(cap - (size_t)zs.total_out);
        ret = inflate(&zs, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) { free(buf); inflateEnd(&zs); return NULL; }
    }
    inflateEnd(&zs);
    *out_len = (size_t)zs.total_out;
    return buf;
}

static bool tinyasr_buf_putc(char **buf, size_t *len, size_t *cap, char c) {
    if (*len + 1u >= *cap) {
        size_t ncap = *cap ? *cap * 2u : 32u;
        char *nb = (char *)realloc(*buf, ncap);
        if (!nb) return false;
        *buf = nb;
        *cap = ncap;
    }
    (*buf)[(*len)++] = c;
    return true;
}

static bool tinyasr_buf_put_utf8(char **buf, size_t *len, size_t *cap, uint32_t cp) {
    if (cp < 0x80u) return tinyasr_buf_putc(buf, len, cap, (char)cp);
    if (cp < 0x800u) {
        return tinyasr_buf_putc(buf, len, cap, (char)(0xc0u | (cp >> 6)))
            && tinyasr_buf_putc(buf, len, cap, (char)(0x80u | (cp & 0x3fu)));
    }
    if (cp < 0x10000u) {
        return tinyasr_buf_putc(buf, len, cap, (char)(0xe0u | (cp >> 12)))
            && tinyasr_buf_putc(buf, len, cap, (char)(0x80u | ((cp >> 6) & 0x3fu)))
            && tinyasr_buf_putc(buf, len, cap, (char)(0x80u | (cp & 0x3fu)));
    }
    return tinyasr_buf_putc(buf, len, cap, (char)(0xf0u | (cp >> 18)))
        && tinyasr_buf_putc(buf, len, cap, (char)(0x80u | ((cp >> 12) & 0x3fu)))
        && tinyasr_buf_putc(buf, len, cap, (char)(0x80u | ((cp >> 6) & 0x3fu)))
        && tinyasr_buf_putc(buf, len, cap, (char)(0x80u | (cp & 0x3fu)));
}

static bool tinyasr_hex4(const char *p, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
        else return false;
    }
    *out = v;
    return true;
}

// Parses the JSON string at `p` (opening quote); on success returns the pointer
// just past the closing quote and stores the decoded malloc'd string in *out.
static const char *tinyasr_parse_json_string(const char *p, char **out) {
    char *buf = NULL;
    size_t len = 0, cap = 0;
    if (!p || *p != '"') return NULL;
    p++;
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p;
        if (c != '\\') {
            if (!tinyasr_buf_putc(&buf, &len, &cap, (char)c)) goto fail;
            p++;
            continue;
        }
        p++;
        switch (*p) {
            case '"': if (!tinyasr_buf_putc(&buf, &len, &cap, '"')) goto fail; p++; break;
            case '\\': if (!tinyasr_buf_putc(&buf, &len, &cap, '\\')) goto fail; p++; break;
            case '/': if (!tinyasr_buf_putc(&buf, &len, &cap, '/')) goto fail; p++; break;
            case 'b': if (!tinyasr_buf_putc(&buf, &len, &cap, '\b')) goto fail; p++; break;
            case 'f': if (!tinyasr_buf_putc(&buf, &len, &cap, '\f')) goto fail; p++; break;
            case 'n': if (!tinyasr_buf_putc(&buf, &len, &cap, '\n')) goto fail; p++; break;
            case 'r': if (!tinyasr_buf_putc(&buf, &len, &cap, '\r')) goto fail; p++; break;
            case 't': if (!tinyasr_buf_putc(&buf, &len, &cap, '\t')) goto fail; p++; break;
            case 'u': {
                uint32_t cp = 0;
                if (!tinyasr_hex4(p + 1, &cp)) goto fail;
                p += 5;
                if (cp >= 0xd800u && cp <= 0xdbffu && p[0] == '\\' && p[1] == 'u') {
                    uint32_t lo = 0;
                    if (tinyasr_hex4(p + 2, &lo) && lo >= 0xdc00u && lo <= 0xdfffu) {
                        cp = 0x10000u + ((cp - 0xd800u) << 10) + (lo - 0xdc00u);
                        p += 6;
                    }
                }
                cp = (cp >= 0xd800u && cp <= 0xdfffu) ? 0xfffdU : cp;
                if (!tinyasr_buf_put_utf8(&buf, &len, &cap, cp)) goto fail;
                break;
            }
            default: goto fail;
        }
    }
    if (*p != '"') goto fail;
    p++;
    if (!buf) {
        buf = (char *)malloc(1);
        if (!buf) return NULL;
    }
    buf[len] = '\0';
    *out = buf;
    return p;
fail:
    free(buf);
    return NULL;
}

static void tinyasr_collect_pieces(const char *json, HexTinyasrSeg **arr, uint32_t *n, uint32_t *cap) {
    const char *cur = json;
    while ((cur = strstr(cur, "\"text\"")) != NULL) {
        const char *p = strchr(cur + 6, ':');
        if (!p) break;
        p++;
        while (*p == ' ' || *p == '\t') p++;
        if (*p != '"') { cur = p; continue; }
        char *text = NULL;
        const char *after = tinyasr_parse_json_string(p, &text);
        if (!after) { cur = p + 1; continue; }
        double start = 0.0, end = 0.0;
        const char *sp = strstr(after, "\"start\"");
        if (sp) {
            const char *c = strchr(sp + 7, ':');
            if (c) start = strtod(c + 1, NULL);
        }
        const char *ep = strstr(after, "\"end\"");
        if (ep) {
            const char *c = strchr(ep + 5, ':');
            if (c) end = strtod(c + 1, NULL);
        }
        if (*n >= *cap) {
            uint32_t ncap = *cap ? *cap * 2u : 16u;
            HexTinyasrSeg *na = (HexTinyasrSeg *)realloc(*arr, (size_t)ncap * sizeof(HexTinyasrSeg));
            if (!na) { free(text); break; }
            *arr = na;
            *cap = ncap;
        }
        (*arr)[*n].t0_ms = (int64_t)(start * 1000.0 + (start >= 0.0 ? 0.5 : -0.5));
        (*arr)[*n].t1_ms = (int64_t)(end * 1000.0 + (end >= 0.0 ? 0.5 : -0.5));
        (*arr)[*n].text = text;
        (*n)++;
        cur = after;
    }
}

static char *tinyasr_compose_text(const HexTinyasrSeg *segs, uint32_t n) {
    char *buf = NULL;
    size_t len = 0, cap = 0;
    for (uint32_t i = 0; i < n; i++) {
        const char *t = segs[i].text;
        if (!t || !*t) continue;
        if (len > 0 && buf[len - 1] != ' ' && buf[len - 1] != '\n' && t[0] != ' ' && t[0] != '\n') {
            if (!tinyasr_buf_putc(&buf, &len, &cap, ' ')) goto fail;
        }
        for (const char *p = t; *p; p++) {
            if (!tinyasr_buf_putc(&buf, &len, &cap, *p)) goto fail;
        }
    }
    if (!buf) {
        buf = (char *)malloc(1);
        if (!buf) return NULL;
    }
    buf[len] = '\0';
    return buf;
fail:
    free(buf);
    return NULL;
}

static void tinyasr_set_err(char *err, size_t err_cap, const char *msg) {
    if (!err || err_cap == 0) return;
    size_t n = strlen(msg);
    if (n >= err_cap) n = err_cap - 1u;
    memcpy(err, msg, n);
    err[n] = '\0';
}

static int64_t tinyasr_fail(uint64_t *out_meta, size_t meta_cap, uint8_t *out, size_t out_cap, const char *msg) {
    size_t n = strlen(msg);
    size_t w = n < out_cap ? n : out_cap;
    if (out && w > 0) memcpy(out, msg, w);
    if (out_meta && meta_cap >= 1u) out_meta[0] = n;
    return -1;
}

void hex_tinyasr_clear(HexTinyasrState *st) {
    if (!st) return;
    free(st->text);
    st->text = NULL;
    for (uint32_t i = 0; i < st->nsegs; i++) free(st->segs[i].text);
    free(st->segs);
    st->segs = NULL;
    st->nsegs = 0;
}

void hex_tinyasr_free(HexTinyasrState *st) {
    if (!st) return;
    hex_tinyasr_clear(st);
    if (st->models) tinyasr_free(st->models);
    free(st);
}

HexTinyasrState *hex_tinyasr_load(const char *path, uint32_t n_threads, char *err, size_t err_cap) {
    unsigned char *gz = NULL, *vgz = NULL, *asr = NULL, *vad = NULL;
    size_t gz_len = 0, vgz_len = 0, asr_len = 0, vad_len = 0;
    char vad_path[4096];
    const char *slash = strrchr(path, '/');
    int wn;
    if (slash) {
        wn = snprintf(vad_path, sizeof(vad_path), "%.*s/tinyasr-silero-vad.onnx.gz", (int)(slash - path), path);
    } else {
        wn = snprintf(vad_path, sizeof(vad_path), "tinyasr-silero-vad.onnx.gz");
    }
    if (wn < 0 || (size_t)wn >= sizeof(vad_path)) {
        tinyasr_set_err(err, err_cap, "TinyASR model path too long");
        return NULL;
    }
    gz = tinyasr_read_file(path, &gz_len);
    if (!gz) {
        tinyasr_set_err(err, err_cap, "could not read TinyASR model file");
        return NULL;
    }
    vgz = tinyasr_read_file(vad_path, &vgz_len);
    if (!vgz) {
        tinyasr_set_err(err, err_cap, "TinyASR voice-activity model is missing (re-download TinyASR Indonesian)");
        free(gz);
        return NULL;
    }
    asr = tinyasr_gunzip(gz, gz_len, &asr_len);
    vad = tinyasr_gunzip(vgz, vgz_len, &vad_len);
    free(gz);
    free(vgz);
    if (!asr || !vad) {
        tinyasr_set_err(err, err_cap, "TinyASR model file is corrupted (gzip inflate failed)");
        free(asr);
        free(vad);
        return NULL;
    }
    tinyasr_models *m = tinyasr_load(asr, asr_len, vad, vad_len, err, err_cap);
    free(asr);
    free(vad);
    if (!m) {
        if (err && err_cap > 0 && err[0] == '\0') tinyasr_set_err(err, err_cap, "tinyasr_load failed");
        return NULL;
    }
    tinyasr_set_threads(m, n_threads);
    HexTinyasrState *st = (HexTinyasrState *)calloc(1, sizeof(*st));
    if (!st) {
        tinyasr_free(m);
        tinyasr_set_err(err, err_cap, "out of memory");
        return NULL;
    }
    st->models = m;
    return st;
}

int64_t hex_tinyasr_transcribe(HexTinyasrState *st, const atomic_bool *abort_flag,
                               const float *pcm, size_t n_samples,
                               const uint8_t *lang, size_t lang_len,
                               uint64_t *out_meta, size_t meta_cap, uint8_t *out, size_t out_cap) {
    // One language per recognition; anything but exact "ms" means Indonesian
    // (covers "auto"/""/"en" fallbacks from the settings language resolver).
    const char *use_lang = "id";
    if (lang && lang_len == 2u) {
        unsigned char a = lang[0], b = lang[1];
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + ('a' - 'A'));
        if (a == 'm' && b == 's') use_lang = "ms";
    }
    hex_tinyasr_clear(st);
    char err[512] = {0};
    tinyasr_file *f = tinyasr_file_new(st->models, use_lang, 4u, err, sizeof(err));
    if (!f) return tinyasr_fail(out_meta, meta_cap, out, out_cap, err[0] ? err : "tinyasr_file_new failed");
    HexTinyasrSeg *segs = NULL;
    uint32_t nsegs = 0, segcap = 0;
    size_t off = 0;
    int aborted = 0;
    while (off < n_samples) {
        if (abort_flag && atomic_load_explicit(abort_flag, memory_order_acquire)) { aborted = 1; break; }
        size_t chunk = n_samples - off;
        if (chunk > 160000u) chunk = 160000u;
        tinyasr_file_push(f, pcm + off, chunk);
        const char *json;
        while ((json = tinyasr_file_next(f)) != NULL) tinyasr_collect_pieces(json, &segs, &nsegs, &segcap);
        off += chunk;
    }
    if (!aborted) {
        tinyasr_file_finish(f);
        const char *json;
        while ((json = tinyasr_file_next(f)) != NULL) tinyasr_collect_pieces(json, &segs, &nsegs, &segcap);
        if (abort_flag && atomic_load_explicit(abort_flag, memory_order_acquire)) aborted = 1;
    }
    tinyasr_file_free(f);
    if (aborted) {
        for (uint32_t i = 0; i < nsegs; i++) free(segs[i].text);
        free(segs);
        return -2;
    }
    char *text = tinyasr_compose_text(segs, nsegs);
    if (!text) {
        for (uint32_t i = 0; i < nsegs; i++) free(segs[i].text);
        free(segs);
        return tinyasr_fail(out_meta, meta_cap, out, out_cap, "out of memory");
    }
    st->segs = segs;
    st->nsegs = nsegs;
    st->text = text;
    size_t len = strlen(text);
    if (len > 0 && len <= out_cap && out) memcpy(out, text, len);
    return (int64_t)len;
}

const char *hex_tinyasr_text(const HexTinyasrState *st) {
    return st ? st->text : NULL;
}

uint64_t hex_tinyasr_text_len(const HexTinyasrState *st) {
    return (st && st->text) ? (uint64_t)strlen(st->text) : 0u;
}

uint32_t hex_tinyasr_seg_count(const HexTinyasrState *st) {
    return st ? st->nsegs : 0u;
}

bool hex_tinyasr_seg(const HexTinyasrState *st, uint32_t idx, int64_t *t0_ms, int64_t *t1_ms, const char **text) {
    if (!st || idx >= st->nsegs) return false;
    if (t0_ms) *t0_ms = st->segs[idx].t0_ms;
    if (t1_ms) *t1_ms = st->segs[idx].t1_ms;
    if (text) *text = st->segs[idx].text;
    return true;
}
