/* NumPico dynamic PICO-8 cart loader for Lefony OS (HP Prime G2).
 * Scans the app's private Lefony NAND storage (root and "carts/" if present)
 * for .p8 and .p8.png files and builds the in-memory table via cartfile.c.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cartfile.h"
#include "lf_fs.h"

/* Satisfy main.c's built-in cart table symbols (empty; carts load from NAND) */
const uint8_t *np_carts = NULL;
uint32_t np_carts_size = 0;

#define CART_FILE_MAX (2u << 20)
#define NAMES_MAX 128

static const char *base_name(const char *path) {
  const char *slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

typedef struct {
  char path[96];
  uint32_t bytes;
} cart_entry_t;

typedef struct {
  cart_entry_t items[NAMES_MAX];
  int count;
  bool has_carts_dir;
} cart_scan_t;

static void on_cart_entry(const char *path, uint32_t kind, uint32_t bytes, void *vctx) {
  cart_scan_t *ctx = (cart_scan_t *)vctx;
  if (kind == 2) {
    if (!strcmp(path, "carts")) ctx->has_carts_dir = true;
    return;
  }
  if (kind != 1 || bytes == 0 || bytes > CART_FILE_MAX || ctx->count >= NAMES_MAX) return;
  const char *bn = base_name(path);
  if (!cartfile_is_cart(bn)) return;
  cart_entry_t *e = &ctx->items[ctx->count++];
  memset(e, 0, sizeof(*e));
  size_t pl = strlen(path);
  if (pl >= sizeof(e->path)) pl = sizeof(e->path) - 1;
  memcpy(e->path, path, pl);
  e->bytes = bytes;
}

static int by_cart_name(const void *a, const void *b) {
  const char *x = base_name(((const cart_entry_t *)a)->path);
  const char *y = base_name(((const cart_entry_t *)b)->path);
  while (*x && lower((unsigned char)*x) == lower((unsigned char)*y)) x++, y++;
  int d = lower((unsigned char)*x) - lower((unsigned char)*y);
  return d ? d : strcmp(((const cart_entry_t *)a)->path, ((const cart_entry_t *)b)->path);
}

static uint8_t *table = NULL;
static uint32_t table_size = 0;

const char *carts_port_folder(void) {
  return "USB: push .p8 / .p8.png to numpico";
}

const uint8_t *carts_port_table(uint32_t *size) {
  if (table) {
    *size = table_size;
    return table;
  }
  *size = 0;
  cart_scan_t *scan = (cart_scan_t *)calloc(1, sizeof(*scan));
  if (!scan) return NULL;
  lf_fs_list_dir("", on_cart_entry, scan);
  if (scan->has_carts_dir) lf_fs_list_dir("carts", on_cart_entry, scan);
  if (scan->count == 0) {
    free(scan);
    return NULL;
  }
  qsort(scan->items, (size_t)scan->count, sizeof(scan->items[0]), by_cart_name);

  cartfile_t *carts = (cartfile_t *)calloc(P8_MAX_CARTS, sizeof(*carts));
  int kept = 0;
  for (int i = 0; carts && i < scan->count && kept < P8_MAX_CARTS; i++) {
    uint8_t *d = lf_fs_read_alloc(scan->items[i].path, scan->items[i].bytes);
    if (d && cartfile_read(d, scan->items[i].bytes, &carts[kept])) {
      cartfile_name(base_name(scan->items[i].path), carts[kept++].name);
    }
    free(d);
  }
  free(scan);
  if (kept) {
    table = cartfile_table(carts, kept, &table_size);
    *size = table_size;
  }
  for (int i = 0; i < kept; i++) cartfile_free(&carts[i]);
  free(carts);
  return table;
}

void carts_port_free(void) {
  free(table);
  table = NULL;
  table_size = 0;
}
