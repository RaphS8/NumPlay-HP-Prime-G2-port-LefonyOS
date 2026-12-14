/* Shared Lefony OS API 2/6 file listing and reading helpers for NumPlay tools. */
#ifndef LF_FS_H
#define LF_FS_H

#include <lefony/files.h>
#include <lefony/foreground.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int32_t lf_fs_call(LefonyFileRequest *req, void *out_buf, uint32_t out_cap) {
  int32_t st = lefony_files(req);
  if (st != 1 || !req->token) return -1;
  uint32_t tok = req->token;
  for (;;) {
    *req = lefony_file_request(LEFONY_FILE_POLL);
    req->token = tok;
    req->buffer = (uint32_t)(uintptr_t)out_buf;
    req->capacity = out_cap;
    st = lefony_files(req);
    if (st == 1) {
      if (lefony_program_yield() != 0) return -1;
      continue;
    }
    break;
  }
  if (st < 0 || req->error) return -1;
  return req->result;
}

typedef void (*lf_fs_entry_cb)(const char *path, uint32_t kind, uint32_t bytes, void *ctx);

static void lf_fs_list_dir(const char *dir, lf_fs_entry_cb cb, void *ctx) {
  LefonyDirectoryPage *page = (LefonyDirectoryPage *)malloc(sizeof(*page));
  if (!page) return;
  uint32_t cursor = 0, gen = 0;
  uint32_t dir_len = (dir && dir[0]) ? (uint32_t)strlen(dir) : 0;
  for (int guard = 0; guard < 128; guard++) {
    LefonyFileRequest r = lefony_file_request(LEFONY_FILE_LIST);
    if (dir_len) {
      r.path = (uint32_t)(uintptr_t)dir;
      r.pathBytes = dir_len;
    }
    r.offset = cursor;
    r.flags = gen;
    memset(page, 0, sizeof(*page));
    if (lf_fs_call(&r, page, sizeof(*page)) < 0) break;
    if (page->count > LEFONY_DIRECTORY_PAGE_ENTRIES) break;
    for (uint32_t i = 0; i < page->count; i++) {
      page->entries[i].path[95] = '\0';
      cb(page->entries[i].path, page->entries[i].kind, page->entries[i].bytes, ctx);
    }
    if (!page->next) break;
    cursor = page->next;
    gen = page->generation;
  }
  free(page);
}

static bool lf_fs_read_into(const char *path, uint8_t *dst, uint32_t want, uint32_t *out_got) {
  if (!path || !path[0]) return false;
  LefonyFileRequest r = lefony_file_request(LEFONY_FILE_OPEN);
  r.flags = LEFONY_FILE_READABLE;
  r.path = (uint32_t)(uintptr_t)path;
  r.pathBytes = (uint32_t)strlen(path);
  int32_t h = lf_fs_call(&r, NULL, 0);
  if (h < 0) return false;

  uint32_t total = 0;
  while (total < want) {
    uint32_t chunk = want - total;
    if (chunk > LEFONY_FILE_TRANSFER_BYTES) chunk = LEFONY_FILE_TRANSFER_BYTES;
    r = lefony_file_request(LEFONY_FILE_READ);
    r.handle = (uint32_t)h;
    r.length = chunk;
    int32_t got = lf_fs_call(&r, dst + total, chunk);
    if (got <= 0) break;
    total += (uint32_t)got;
  }

  r = lefony_file_request(LEFONY_FILE_CLOSE);
  r.handle = (uint32_t)h;
  lf_fs_call(&r, NULL, 0);
  if (out_got) *out_got = total;
  return total == want;
}

static uint8_t *lf_fs_read_alloc(const char *path, uint32_t bytes) {
  if (!bytes) return NULL;
  uint8_t *buf = (uint8_t *)malloc(bytes);
  if (!buf) return NULL;
  uint32_t got = 0;
  if (!lf_fs_read_into(path, buf, bytes, &got)) {
    free(buf);
    return NULL;
  }
  return buf;
}

#endif
