/* Retro-Go dynamic ROM loader for Lefony OS (HP Prime G2).
 * Scans the app's private Lefony NAND storage (root and "roms/" if present)
 * for .gb .gbc .nes .sms .gg .sg .col .gw .md .gen .bin .smd files and builds
 * the in-memory np_roms table expected by retrogo/src/main.c.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lf_fs.h"
#include "romtable.h"

/* Reserve enough of the 8 MiB foreground heap for emulators + framebuffer + saves */
#define RG_LEFONY_ROM_BUDGET (5500u * 1024u)

static const struct {
  const char *ext;
  uint8_t system;
} EXT[] = {
  {"gb", RG_SYS_GB},   {"gbc", RG_SYS_GBC}, {"nes", RG_SYS_NES},
  {"sms", RG_SYS_SMS}, {"gg", RG_SYS_GG},   {"sg", RG_SYS_SG},
  {"col", RG_SYS_CV},  {"gw", RG_SYS_GW},   {"md", RG_SYS_MD},
  {"gen", RG_SYS_MD},  {"bin", RG_SYS_MD},  {"smd", RG_SYS_MD},
};

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static bool same(const char *a, const char *b, size_t n) {
  for (size_t i = 0; i < n; i++)
    if (lower((unsigned char)a[i]) != lower((unsigned char)b[i])) return false;
  return !b[n];
}

static const char *base_name(const char *path) {
  const char *slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

static uint8_t system_of(const char *file, size_t *name_len) {
  size_t n = strlen(file);
  size_t dot = n;
  while (dot > 0 && file[dot - 1] != '.') dot--;
  if (dot < 2) return 0;
  for (size_t i = 0; i < sizeof(EXT) / sizeof(EXT[0]); i++) {
    if (same(file + dot, EXT[i].ext, n - dot)) {
      *name_len = dot - 1;
      return EXT[i].system;
    }
  }
  return 0;
}

static void wr32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static uint32_t rd32(const uint8_t *p) {
  return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool room(uint8_t **out, uint32_t *cap, uint32_t need) {
  if (need <= *cap) return true;
  uint32_t next = need * 2;
  uint8_t *m = (uint8_t *)realloc(*out, next);
  if (!m) return false;
  *out = m;
  *cap = next;
  return true;
}

static uint8_t *lz4_unpack(const uint8_t *d, uint32_t n, uint32_t *out_n) {
  if (n < 7 || rd32(d) != 0x184D2204u) return NULL;
  uint8_t flg = d[4], b;
  uint32_t i = 7 + (flg & 0x08 ? 8 : 0) + (flg & 0x01 ? 4 : 0), cap = 0, len = 0;
  uint8_t *out = NULL;
  while (i + 4 <= n) {
    uint32_t bn = rd32(d + i);
    i += 4;
    if (!bn) break;
    bool raw = (bn >> 31) != 0;
    bn &= 0x7FFFFFFFu;
    if (bn > n - i) goto broken;
    const uint8_t *blk = d + i;
    i += bn + (flg & 0x10 ? 4 : 0);
    if (raw) {
      if (!room(&out, &cap, len + bn)) goto broken;
      memcpy(out + len, blk, bn);
      len += bn;
      continue;
    }
    for (uint32_t j = 0; j < bn;) {
      uint8_t tok = blk[j++];
      uint32_t lit = tok >> 4, ml = (tok & 15) + 4u;
      if (lit == 15) do {
        if (j >= bn) goto broken;
        lit += (b = blk[j++]);
      } while (b == 255);
      if (lit > bn - j || !room(&out, &cap, len + lit)) goto broken;
      memcpy(out + len, blk + j, lit);
      len += lit;
      j += lit;
      if (j >= bn) break;
      if (bn - j < 2) goto broken;
      uint32_t off = blk[j] | (blk[j + 1] << 8);
      j += 2;
      if (ml == 19) do {
        if (j >= bn) goto broken;
        ml += (b = blk[j++]);
      } while (b == 255);
      if (!off || off > len || !room(&out, &cap, len + ml)) goto broken;
      for (uint32_t k = 0; k < ml; k++, len++) out[len] = out[len - off];
    }
  }
  if (!out) out = (uint8_t *)malloc(1);
  *out_n = len;
  return out;
broken:
  free(out);
  return NULL;
}

static bool is_smd(const uint8_t *head, uint32_t n, bool smd_name) {
  return (smd_name || (n > 0x200 && head[1] == 3 && head[8] == 0xAA && head[9] == 0xBB)) && (n % 0x4000 == 0x200);
}

static uint32_t trim_mem(const uint8_t *buf, uint32_t n, uint8_t system) {
  bool gb = system == RG_SYS_GB || system == RG_SYS_GBC;
  if (!(gb || system == RG_SYS_SMS || system == RG_SYS_GG || system == RG_SYS_SG) || (n % 16384) || !n) return n;
  uint32_t keep = gb ? 0x8000u : (n <= 0x8000u ? n : 0xC000u);
  uint32_t end = n;
  int pad = -1;
  for (; end >= keep + 16384u; end -= 16384u) {
    const uint8_t *blk = buf + (end - 16384u);
    if (pad < 0) pad = blk[16383];
    if (pad != 0x00 && pad != 0xFF) break;
    uint32_t k = 0;
    while (k < 16384u && blk[k] == pad) k++;
    if (k < 16384u) break;
  }
  return end;
}

typedef struct {
  char path[96];
  uint32_t file_bytes;
  uint8_t system;
  uint8_t name[RG_ROMS_NAME];
} scan_item_t;

typedef struct {
  scan_item_t items[RG_MAX_ROMS];
  uint32_t count;
  bool has_roms_dir;
} scan_ctx_t;

static void on_entry(const char *path, uint32_t kind, uint32_t bytes, void *vctx) {
  scan_ctx_t *ctx = (scan_ctx_t *)vctx;
  if (kind == 2) {
    if (!strcmp(path, "roms")) ctx->has_roms_dir = true;
    return;
  }
  if (kind != 1 || bytes == 0 || bytes > RG_LEFONY_ROM_BUDGET || ctx->count >= RG_MAX_ROMS) return;
  const char *bn = base_name(path);
  size_t name_len = 0;
  uint8_t sys = system_of(bn, &name_len);
  if (!sys) return;
  scan_item_t *it = &ctx->items[ctx->count++];
  memset(it, 0, sizeof(*it));
  size_t pl = strlen(path);
  if (pl >= sizeof(it->path)) pl = sizeof(it->path) - 1;
  memcpy(it->path, path, pl);
  it->file_bytes = bytes;
  it->system = sys;
  size_t k = name_len < RG_ROMS_NAME ? name_len : RG_ROMS_NAME;
  memcpy(it->name, bn, k);
}

static uint8_t empty_table[12];
static uint8_t *table = NULL;
static uint32_t table_size = 0;

static void load_roms(void) {
  if (table) return;
  wr32(empty_table, RG_ROMS_MAGIC);
  wr32(empty_table + 4, RG_ROMS_VERSION);
  wr32(empty_table + 8, 0);
  table = empty_table;
  table_size = sizeof(empty_table);

  scan_ctx_t *ctx = (scan_ctx_t *)calloc(1, sizeof(*ctx));
  if (!ctx) return;
  lf_fs_list_dir("", on_entry, ctx);
  if (ctx->has_roms_dir) lf_fs_list_dir("roms", on_entry, ctx);
  if (ctx->count == 0) {
    free(ctx);
    return;
  }

  /* Pass 1: estimate max needed buffer (capped at RG_LEFONY_ROM_BUDGET) */
  uint32_t first = (12u + RG_ROMS_ENTRY * ctx->count + 3u) & ~3u;
  uint32_t cap = first;
  for (uint32_t i = 0; i < ctx->count; i++) {
    uint32_t add = (ctx->items[i].file_bytes + 4u) & ~3u;
    if (ctx->items[i].system == RG_SYS_GW) add = add * 2u; /* room for LZ4 unpack */
    if (cap + add > RG_LEFONY_ROM_BUDGET) break;
    cap += add;
  }
  if (cap > RG_LEFONY_ROM_BUDGET) cap = RG_LEFONY_ROM_BUDGET;
  uint8_t *t = (uint8_t *)calloc(1, cap);
  if (!t) {
    free(ctx);
    return;
  }

  wr32(t, RG_ROMS_MAGIC);
  wr32(t + 4, RG_ROMS_VERSION);
  uint32_t at = first, kept = 0;

  for (uint32_t i = 0; i < ctx->count; i++) {
    scan_item_t *it = &ctx->items[i];
    if (at + it->file_bytes + 4u > cap) continue;
    uint32_t size = 0;
    if (it->system == RG_SYS_GW) {
      uint8_t *raw = lf_fs_read_alloc(it->path, it->file_bytes);
      if (!raw) continue;
      uint32_t unp_sz = 0;
      uint8_t *unp = lz4_unpack(raw, it->file_bytes, &unp_sz);
      if (unp) {
        if (at + unp_sz + 4u <= cap) {
          memcpy(t + at, unp, unp_sz);
          size = unp_sz;
        }
        free(unp);
      } else if (at + it->file_bytes + 4u <= cap) {
        memcpy(t + at, raw, it->file_bytes);
        size = it->file_bytes;
      }
      free(raw);
      if (!size) continue;
    } else if (it->system == RG_SYS_MD) {
      uint32_t got = 0;
      if (!lf_fs_read_into(it->path, t + at, it->file_bytes, &got)) continue;
      const char *bn = base_name(it->path);
      size_t bl = strlen(bn);
      bool smd_ext = bl > 4 && same(bn + bl - 4, ".smd", 4);
      uint32_t n = it->file_bytes;
      if (is_smd(t + at, n, smd_ext)) {
        uint8_t *blk = (uint8_t *)malloc(0x4000u);
        if (!blk) continue;
        uint32_t out_n = n - 0x200u;
        for (uint32_t k = 0; k < out_n; k += 0x4000u) {
          memcpy(blk, t + at + 0x200u + k, 0x4000u);
          for (uint32_t j = 0; j < 0x2000u; j++) {
            t[at + k + 2u * j] = blk[0x2000u + j];
            t[at + k + 2u * j + 1u] = blk[j];
          }
        }
        free(blk);
        n = out_n;
      }
      if (n & 1u) {
        t[at + n] = 0;
        n++;
      }
      for (uint32_t k = 0; k < n; k += 2u) {
        uint8_t tmp = t[at + k];
        t[at + k] = t[at + k + 1u];
        t[at + k + 1u] = tmp;
      }
      size = n;
    } else {
      uint32_t got = 0;
      if (!lf_fs_read_into(it->path, t + at, it->file_bytes, &got)) continue;
      size = trim_mem(t + at, it->file_bytes, it->system);
    }

    uint8_t *e = t + 12u + RG_ROMS_ENTRY * kept++;
    wr32(e, at);
    wr32(e + 4u, size);
    e[8] = it->system;
    memcpy(e + 12u, it->name, RG_ROMS_NAME);
    at += (size + 3u) & ~3u;
  }

  free(ctx);
  if (kept == 0) {
    free(t);
    return;
  }
  wr32(t + 8u, kept);
  table = t;
  table_size = at;
}

const uint8_t *rg_port_roms(void) {
  load_roms();
  return table;
}

uint32_t rg_port_roms_size(void) {
  load_roms();
  return table_size;
}

const char *rg_port_folder_shown(void) {
  return "USB: push ROMs to retrogo";
}
