/* NumView dynamic media loader for Lefony OS (HP Prime G2).
 * Loads "media.nv" (or the first .nv file) from the app's private Lefony NAND storage.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lf_fs.h"

#define NV_MAX_BYTES (6u << 20)

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static bool ends_with_nv(const char *s) {
  size_t n = strlen(s);
  return n > 3 && s[n - 3] == '.' && lower((unsigned char)s[n - 2]) == 'n' && lower((unsigned char)s[n - 1]) == 'v';
}

typedef struct {
  char best_path[96];
  uint32_t best_bytes;
  bool found_exact;
} nv_scan_t;

static void on_nv_entry(const char *path, uint32_t kind, uint32_t bytes, void *vctx) {
  nv_scan_t *ctx = (nv_scan_t *)vctx;
  if (kind != 1 || bytes == 0 || bytes > NV_MAX_BYTES) return;
  if (!strcmp(path, "media.nv")) {
    strcpy(ctx->best_path, path);
    ctx->best_bytes = bytes;
    ctx->found_exact = true;
    return;
  }
  if (!ctx->found_exact && !ctx->best_bytes && ends_with_nv(path)) {
    size_t n = strlen(path);
    if (n >= sizeof(ctx->best_path)) n = sizeof(ctx->best_path) - 1;
    memcpy(ctx->best_path, path, n);
    ctx->best_path[n] = '\0';
    ctx->best_bytes = bytes;
  }
}

static uint8_t *loaded_media = NULL;
static uint32_t loaded_size = 0;

const uint8_t *nv_lefony_media(uint32_t *out_size) {
  if (!loaded_media) {
    nv_scan_t scan;
    memset(&scan, 0, sizeof(scan));
    lf_fs_list_dir("", on_nv_entry, &scan);
    if (scan.best_bytes > 0) {
      loaded_media = lf_fs_read_alloc(scan.best_path, scan.best_bytes);
      if (loaded_media) loaded_size = scan.best_bytes;
    }
  }
  if (out_size) *out_size = loaded_size;
  return loaded_media;
}
