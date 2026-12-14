/* Reusable NumPlay platform backend for Lefony OS (HP Prime G2).
 * Implements NumPlay's platform/include/eadk.h and platform/include/np_port.h
 * on top of Lefony OS ABI 1 + API 2 (named files) + API 3 (foreground/pixels)
 * + API 4 (held-key input stream) + service 9 (Back key opt-in).
 */
#include <eadk.h>
#include "np_port.h"

#include <lefony/app_c.h>
#include <lefony/foreground.h>
#include <lefony/input_stream.h>
#include <lefony/files.h>

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef NP_APP_ID
#define NP_APP_ID "numplay"
#endif

/* Supplied to our foreground entry point below */
static char arg0_buf[] = NP_APP_ID;
int lefony_main_argc = 1;
char *lefony_main_argv[] = { arg0_buf, NULL };

typedef void (*Initializer)(void);
extern Initializer __preinit_array_start[], __preinit_array_end[];
extern Initializer __init_array_start[], __init_array_end[];
extern Initializer __fini_array_start[], __fini_array_end[];
extern int main(int argc, char **argv);
void *__dso_handle = &__dso_handle;

static bool storage_dirty = false;
static void lf_save_flush(bool force);

__attribute__((used))
void lefony_event(lefony_event_t event, uint32_t first, uint32_t second) {
  (void)first;
  (void)second;
  if (event != LEFONY_START || lefony_program_enter() != 0) {
    __asm__ volatile("udf #0");
    return;
  }
  for (Initializer *p = __preinit_array_start; p != __preinit_array_end; ++p) (*p)();
  for (Initializer *p = __init_array_start; p != __init_array_end; ++p) (*p)();
  int rc = main(lefony_main_argc, lefony_main_argv);
  lf_save_flush(true);
  for (Initializer *p = __fini_array_end; p != __fini_array_start;) (*--p)();
  lefony_program_exit(rc);
  __asm__ volatile("udf #0");
}

/* _heap_start / _heap_end are provided by foreground_large.ld across the full
 * remaining RW data reservation (up to 0x102ef000, ~770-920 KiB), while normal
 * malloc uses the separate 8 MiB foreground heap via sdk/lib/newlib/os.c. */

/* Minimal newlib syscall stubs so arm-none-eabi libc.a links cleanly */
int _close(int fd) { (void)fd; errno = EBADF; return -1; }
int _fstat(int fd, struct stat *st) { (void)fd; memset(st, 0, sizeof(*st)); st->st_mode = S_IFCHR; return 0; }
int _isatty(int fd) { (void)fd; return 1; }
int _lseek(int fd, int ptr, int dir) { (void)fd; (void)ptr; (void)dir; return 0; }
int _read(int fd, char *ptr, int len) { (void)fd; (void)ptr; (void)len; return 0; }
int _write(int fd, char *ptr, int len) { (void)fd; (void)ptr; return len; }

/* ---- 320 x 240 RGB565 shadow framebuffer (allocated on 8 MiB foreground heap) ---- */
static uint16_t *fb = NULL;
static bool dirty = false;
static uint16_t dx0, dy0, dx1, dy1;
static uint32_t t0_ms = 0;
static uint32_t last_present_ms = 0;
static bool initialized = false;

/* ---- Lightweight toggleable FPS overlay (Help key toggles on/off) ---- */
#define FPS_W 34
#define FPS_H 9
#define FPS_X (EADK_SCREEN_WIDTH - FPS_W - 2)
#define FPS_Y 2
static bool fps_show = false;
static bool fps_prev_help = false;
static uint32_t fps_win_ms = 0;
static uint32_t fps_frames = 0;
static uint32_t fps_val = 0;
static uint16_t fps_backup[FPS_W * FPS_H];

static const uint8_t MINI_FONT[][5] = {
  {7,5,5,5,7}, /* 0 */
  {2,6,2,2,7}, /* 1 */
  {7,1,7,4,7}, /* 2 */
  {7,1,7,1,7}, /* 3 */
  {5,5,7,1,1}, /* 4 */
  {7,4,7,1,7}, /* 5 */
  {7,4,7,5,7}, /* 6 */
  {7,1,2,2,2}, /* 7 */
  {7,5,7,5,7}, /* 8 */
  {7,5,7,1,7}, /* 9 */
  {7,4,6,4,4}, /* 10: F */
  {7,5,7,4,4}, /* 11: P */
  {7,4,7,1,7}, /* 12: S */
};

static void fps_draw_glyph(int gx, int gy, int idx, uint16_t col) {
  const uint8_t *g = MINI_FONT[idx];
  for (int r = 0; r < 5; r++) {
    uint8_t bits = g[r];
    uint16_t *dst = &fb[(gy + r) * EADK_SCREEN_WIDTH + gx];
    if (bits & 4) dst[0] = col;
    if (bits & 2) dst[1] = col;
    if (bits & 1) dst[2] = col;
  }
}

static void fps_overlay_apply(void) {
  /* Save underlying pixels so pull_rect and partial redraws stay clean */
  for (int y = 0; y < FPS_H; y++) {
    memcpy(&fps_backup[y * FPS_W], &fb[(FPS_Y + y) * EADK_SCREEN_WIDTH + FPS_X], FPS_W * 2);
  }
  /* Dark pill background */
  for (int y = 0; y < FPS_H; y++) {
    uint16_t *row = &fb[(FPS_Y + y) * EADK_SCREEN_WIDTH + FPS_X];
    for (int x = 0; x < FPS_W; x++) row[x] = 0x10A2;
  }
  uint32_t v = fps_val > 999 ? 999 : fps_val;
  uint16_t col = (v >= 50) ? 0x07E0 : ((v >= 30) ? 0xFFE0 : 0xF800);
  int x = FPS_X + 2;
  int y = FPS_Y + 2;
  if (v >= 100) {
    fps_draw_glyph(x, y, (int)(v / 100), col);
    x += 4;
    fps_draw_glyph(x, y, (int)((v / 10) % 10), col);
    x += 4;
    fps_draw_glyph(x, y, (int)(v % 10), col);
    x += 4;
  } else {
    if (v >= 10) fps_draw_glyph(x, y, (int)(v / 10), col);
    x += 4;
    fps_draw_glyph(x, y, (int)(v % 10), col);
    x += 4;
  }
  x += 2;
  fps_draw_glyph(x, y, 10, 0xFFFF); x += 4; /* F */
  fps_draw_glyph(x, y, 11, 0xFFFF); x += 4; /* P */
  fps_draw_glyph(x, y, 12, 0xFFFF);         /* S */
}

static void fps_overlay_restore(void) {
  for (int y = 0; y < FPS_H; y++) {
    memcpy(&fb[(FPS_Y + y) * EADK_SCREEN_WIDTH + FPS_X], &fps_backup[y * FPS_W], FPS_W * 2);
  }
}

static void ensure_init(void) {
  if (initialized) return;
  initialized = true;
  fb = (uint16_t *)calloc(EADK_SCREEN_WIDTH * EADK_SCREEN_HEIGHT, sizeof(uint16_t));
  t0_ms = lefony_millis();
  last_present_ms = t0_ms;
  fps_win_ms = t0_ms;
  /* Service 9: opt into Back (Esc) key delivery while Home stays OS-owned */
  struct { uint32_t size, version, reserved, depth; } nav = { 16, 1, 0, 1 };
  lefony_service(9, &nav);
}

static void mark_dirty(int x0, int y0, int x1, int y1) {
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > EADK_SCREEN_WIDTH) x1 = EADK_SCREEN_WIDTH;
  if (y1 > EADK_SCREEN_HEIGHT) y1 = EADK_SCREEN_HEIGHT;
  if (x0 >= x1 || y0 >= y1) return;
  if (!dirty) {
    dx0 = (uint16_t)x0; dy0 = (uint16_t)y0;
    dx1 = (uint16_t)x1; dy1 = (uint16_t)y1;
    dirty = true;
  } else {
    if (x0 < dx0) dx0 = (uint16_t)x0;
    if (y0 < dy0) dy0 = (uint16_t)y0;
    if (x1 > dx1) dx1 = (uint16_t)x1;
    if (y1 > dy1) dy1 = (uint16_t)y1;
  }
}

static void present_fb(bool yield_if_clean) {
  ensure_init();
  if (!dirty || !fb) {
    if (yield_if_clean) lefony_program_yield();
    return;
  }
  uint32_t now = lefony_millis();
  fps_frames++;
  uint32_t dt = now - fps_win_ms;
  if (dt >= 500) {
    fps_val = (fps_frames * 1000u + dt / 2u) / dt;
    fps_frames = 0;
    fps_win_ms = now;
  }
  if (fps_show) {
    mark_dirty(FPS_X, FPS_Y, FPS_X + FPS_W, FPS_Y + FPS_H);
    fps_overlay_apply();
  }
  uint32_t x = dx0, y = dy0, w = (uint32_t)(dx1 - dx0), h = (uint32_t)(dy1 - dy0);
  dirty = false;
  if (w > 0 && h > 0) {
    lefony_present(&fb[y * EADK_SCREEN_WIDTH + x], x, y, w, h, EADK_SCREEN_WIDTH);
  }
  if (fps_show) {
    fps_overlay_restore();
  }
  last_present_ms = lefony_millis();
  if (__builtin_expect(storage_dirty, 0)) {
    lf_save_flush(false);
  }
}

void eadk_display_push_rect(eadk_rect_t r, const eadk_color_t *px) {
  ensure_init();
  if (!fb || !px || !r.width || !r.height) return;
  int x0 = r.x, y0 = r.y;
  int w = r.width, h = r.height;
  if (x0 >= EADK_SCREEN_WIDTH || y0 >= EADK_SCREEN_HEIGHT) return;
  int cw = (x0 + w > EADK_SCREEN_WIDTH) ? (EADK_SCREEN_WIDTH - x0) : w;
  int ch = (y0 + h > EADK_SCREEN_HEIGHT) ? (EADK_SCREEN_HEIGHT - y0) : h;
  for (int y = 0; y < ch; y++) {
    memcpy(&fb[(y0 + y) * EADK_SCREEN_WIDTH + x0], &px[y * w], (size_t)cw * 2);
  }
  mark_dirty(x0, y0, x0 + cw, y0 + ch);
  /* Fallback flush for no-input animations that push full screens without
   * calling keyboard_scan, msleep, or wait_for_vblank. */
  if (y0 + ch >= EADK_SCREEN_HEIGHT && (lefony_millis() - last_present_ms) >= 33) {
    present_fb(false);
  }
}

void eadk_display_push_rect_uniform(eadk_rect_t r, eadk_color_t c) {
  ensure_init();
  if (!fb || !r.width || !r.height) return;
  int x0 = r.x, y0 = r.y;
  int w = r.width, h = r.height;
  if (x0 >= EADK_SCREEN_WIDTH || y0 >= EADK_SCREEN_HEIGHT) return;
  int cw = (x0 + w > EADK_SCREEN_WIDTH) ? (EADK_SCREEN_WIDTH - x0) : w;
  int ch = (y0 + h > EADK_SCREEN_HEIGHT) ? (EADK_SCREEN_HEIGHT - y0) : h;
  for (int y = 0; y < ch; y++) {
    uint16_t *row = &fb[(y0 + y) * EADK_SCREEN_WIDTH + x0];
    for (int x = 0; x < cw; x++) row[x] = c;
  }
  mark_dirty(x0, y0, x0 + cw, y0 + ch);
}

void eadk_display_pull_rect(eadk_rect_t r, eadk_color_t *px) {
  ensure_init();
  if (!px || !r.width || !r.height) return;
  for (int y = 0; y < r.height; y++) {
    int sy = r.y + y;
    for (int x = 0; x < r.width; x++) {
      int sx = r.x + x;
      px[y * r.width + x] = (fb && sx < EADK_SCREEN_WIDTH && sy < EADK_SCREEN_HEIGHT)
        ? fb[sy * EADK_SCREEN_WIDTH + sx] : 0;
    }
  }
}

bool eadk_display_wait_for_vblank(void) {
  present_fb(true);
  return true;
}

/* ---- Keyboard: map HP Prime G2 physical keys to NumWorks eadk_key_t ---- */
static const struct {
  uint8_t phys;
  uint8_t eadk;
} KEYMAP[] = {
  { LEFONY_PHYSICAL_LEFT,        eadk_key_left },
  { LEFONY_PHYSICAL_UP,          eadk_key_up },
  { LEFONY_PHYSICAL_DOWN,        eadk_key_down },
  { LEFONY_PHYSICAL_RIGHT,       eadk_key_right },
  { LEFONY_PHYSICAL_OK,          eadk_key_ok },
  { LEFONY_PHYSICAL_BACK,        eadk_key_back },
  { LEFONY_PHYSICAL_SHIFT,       eadk_key_shift },
  { LEFONY_PHYSICAL_ALPHA,       eadk_key_alpha },
  { LEFONY_PHYSICAL_XNT,         eadk_key_xnt },
  { LEFONY_PHYSICAL_VAR,         eadk_key_var },
  { LEFONY_PHYSICAL_TOOLBOX,     eadk_key_toolbox },
  { LEFONY_PHYSICAL_BACKSPACE,   eadk_key_backspace },
  { LEFONY_PHYSICAL_SYMB,        eadk_key_exp },
  { LEFONY_PHYSICAL_LN,          eadk_key_ln },
  { LEFONY_PHYSICAL_LOG,         eadk_key_log },
  { LEFONY_PHYSICAL_PLOT,        eadk_key_imaginary },
  { LEFONY_PHYSICAL_COMMA,       eadk_key_comma },
  { LEFONY_PHYSICAL_POWER,       eadk_key_power },
  { LEFONY_PHYSICAL_SIN,         eadk_key_sine },
  { LEFONY_PHYSICAL_COS,         eadk_key_cosine },
  { LEFONY_PHYSICAL_TAN,         eadk_key_tangent },
  { LEFONY_PHYSICAL_FRACTION,    eadk_key_pi },
  { LEFONY_PHYSICAL_UNITS,       eadk_key_sqrt },
  { LEFONY_PHYSICAL_SQUARE,      eadk_key_square },
  { LEFONY_PHYSICAL_SEVEN,       eadk_key_seven },
  { LEFONY_PHYSICAL_EIGHT,       eadk_key_eight },
  { LEFONY_PHYSICAL_NINE,        eadk_key_nine },
  { LEFONY_PHYSICAL_PARENTHESIS, eadk_key_left_parenthesis },
  { LEFONY_PHYSICAL_NUM,         eadk_key_right_parenthesis },
  { LEFONY_PHYSICAL_FOUR,        eadk_key_four },
  { LEFONY_PHYSICAL_FIVE,        eadk_key_five },
  { LEFONY_PHYSICAL_SIX,         eadk_key_six },
  { LEFONY_PHYSICAL_MULTIPLY,    eadk_key_multiplication },
  { LEFONY_PHYSICAL_DIVIDE,      eadk_key_division },
  { LEFONY_PHYSICAL_ONE,         eadk_key_one },
  { LEFONY_PHYSICAL_TWO,         eadk_key_two },
  { LEFONY_PHYSICAL_THREE,       eadk_key_three },
  { LEFONY_PHYSICAL_PLUS,        eadk_key_plus },
  { LEFONY_PHYSICAL_MINUS,       eadk_key_minus },
  { LEFONY_PHYSICAL_ZERO,        eadk_key_zero },
  { LEFONY_PHYSICAL_DOT,         eadk_key_dot },
  { LEFONY_PHYSICAL_EE,          eadk_key_ee },
  { LEFONY_PHYSICAL_PLUSMINUS,   eadk_key_ans },
  { LEFONY_PHYSICAL_SPACE,       eadk_key_exe },
  { LEFONY_PHYSICAL_VIEW,        eadk_key_exe },
};

static uint32_t last_held[2] = { 0, 0 };

eadk_keyboard_state_t eadk_keyboard_scan(void) {
  ensure_init();
  if (dirty && (lefony_millis() - last_present_ms) >= 10) {
    present_fb(false);
  }
  if (__builtin_expect(storage_dirty, 0)) {
    lf_save_flush(false);
  }
  uint32_t active[2] = { 0, 0 };
  LefonyInputStream st;
  for (int iter = 0; iter < 4; iter++) {
    memset(&st, 0, sizeof(st));
    if (lefony_read_input_stream(&st) != 0) break;
    last_held[0] = st.held[0];
    last_held[1] = st.held[1];
    /* Preserve quick presses that occurred between scans */
    for (uint32_t i = 0; i < st.count; i++) {
      if (st.events[i].kind == LEFONY_INPUT_KEYS) {
        active[0] |= st.events[i].data.keys.down[0];
        active[1] |= st.events[i].data.keys.down[1];
      }
    }
    if (st.pending == 0) break;
  }
  active[0] |= last_held[0];
  active[1] |= last_held[1];

  /* Help key toggles the FPS overlay on/off in any NumPlay game */
  bool help_now = lefony_input_key_held(active, LEFONY_PHYSICAL_HELP) != 0;
  if (help_now && !fps_prev_help) {
    fps_show = !fps_show;
    mark_dirty(FPS_X, FPS_Y, FPS_X + FPS_W, FPS_Y + FPS_H);
  }
  fps_prev_help = help_now;

  eadk_keyboard_state_t out = 0;
  for (size_t i = 0; i < sizeof(KEYMAP) / sizeof(KEYMAP[0]); i++) {
    if (lefony_input_key_held(active, KEYMAP[i].phys)) {
      out |= (eadk_keyboard_state_t)1 << KEYMAP[i].eadk;
    }
  }
  return out;
}

eadk_event_t eadk_event_get(int32_t *timeout) {
  static eadk_keyboard_state_t before = 0;
  static bool event_primed = false;
  if (!event_primed) {
    before = eadk_keyboard_scan();
    event_primed = true;
  }
  uint64_t until = eadk_timing_millis() + (uint64_t)(timeout && *timeout > 0 ? *timeout : 0);
  do {
    eadk_keyboard_state_t now = eadk_keyboard_scan();
    eadk_keyboard_state_t hit = now & ~before;
    before = now;
    for (int k = 0; k < 64; k++) {
      if ((hit >> k) & 1) return (eadk_event_t)k;
    }
    lefony_program_sleep(5);
  } while (eadk_timing_millis() < until);
  if (timeout) *timeout = 0;
  return eadk_event_none;
}

/* ---- Timing, RNG, misc ---- */
uint64_t eadk_timing_millis(void) {
  ensure_init();
  return (uint64_t)(lefony_millis() - t0_ms);
}

void eadk_timing_msleep(uint32_t ms) {
  ensure_init();
  uint32_t start = lefony_millis();
  bool presented = dirty;
  if (dirty) {
    present_fb(false);
  }
  if (__builtin_expect(storage_dirty, 0)) {
    lf_save_flush(false);
  }
  if (ms == 0) {
    if (!presented) lefony_program_yield();
    return;
  }
  uint32_t elapsed = lefony_millis() - start;
  if (elapsed >= ms) return;
  ms -= elapsed;
  while (ms > 0) {
    uint32_t step = ms > 60000 ? 60000 : ms;
    lefony_program_sleep(step);
    ms -= step;
  }
}

void eadk_timing_usleep(uint32_t us) {
  if (us == 0) return;
  eadk_timing_msleep((us + 999) / 1000);
}

uint32_t eadk_random(void) {
  static uint32_t x = 0;
  if (!x) x = (lefony_millis() ^ 0x9E3779B9u) | 1u;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  return x;
}

void eadk_backlight_set_brightness(uint8_t b) { (void)b; }
uint8_t eadk_backlight_brightness(void) { return 255; }
bool eadk_battery_is_charging(void) { return false; }
uint8_t eadk_battery_level(void) { return 3; }
float eadk_battery_voltage(void) { return 4.2f; }
bool eadk_usb_is_plugged(void) { return false; }

const char *eadk_external_data = NULL;
size_t eadk_external_data_size = 0;

/* ---- Durable saves via Lefony API 2 named files ("numplay.sav") ---- */
#define STORAGE_SIZE (64 * 1024)
#define SAVE_FILENAME "numplay.sav"
#define SAVE_DEBOUNCE_MS 250u
#define SAVE_COOLDOWN_MS 2000u
static uint8_t *storage = NULL;
static bool storage_loaded = false;
static bool storage_flushed_once = false;
static uint32_t storage_dirty_ms = 0;
static uint32_t storage_last_flush_ms = 0;
static uint32_t storage_saved_len = 0;
static uint32_t storage_saved_hash = 0;

static uint32_t lf_save_len(void) {
  if (!storage) return 0;
  uint32_t end = 0;
  while (end + 2 <= STORAGE_SIZE && (storage[end] | (storage[end + 1] << 8))) {
    end += (uint32_t)(storage[end] | (storage[end + 1] << 8));
  }
  uint32_t to_write = end + 2;
  return to_write > STORAGE_SIZE ? STORAGE_SIZE : to_write;
}

static uint32_t lf_save_hash(const uint8_t *buf, uint32_t len) {
  uint32_t h = 2166136261u;
  for (uint32_t i = 0; i < len; i++) {
    h = (h ^ buf[i]) * 16777619u;
  }
  return h;
}

static int32_t lf_file_call(LefonyFileRequest *req, void *out_buf, uint32_t out_cap) {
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

static void lf_save_load(void) {
  static const char name[] = SAVE_FILENAME;
  LefonyFileRequest r = lefony_file_request(LEFONY_FILE_OPEN);
  r.flags = LEFONY_FILE_READABLE;
  r.path = (uint32_t)(uintptr_t)name;
  r.pathBytes = sizeof(name) - 1;
  int32_t h = lf_file_call(&r, NULL, 0);
  if (h < 0) return;

  uint32_t total = 0;
  while (total < STORAGE_SIZE) {
    uint32_t chunk = STORAGE_SIZE - total;
    if (chunk > LEFONY_FILE_TRANSFER_BYTES) chunk = LEFONY_FILE_TRANSFER_BYTES;
    r = lefony_file_request(LEFONY_FILE_READ);
    r.handle = (uint32_t)h;
    r.length = chunk;
    int32_t got = lf_file_call(&r, storage + total, chunk);
    if (got <= 0) break;
    total += (uint32_t)got;
  }

  r = lefony_file_request(LEFONY_FILE_CLOSE);
  r.handle = (uint32_t)h;
  lf_file_call(&r, NULL, 0);

  /* Validate NumWorks record-list termination */
  uint32_t at = 0;
  while (at + 2 <= total && (storage[at] | (storage[at + 1] << 8))) {
    at += (uint32_t)(storage[at] | (storage[at + 1] << 8));
  }
  if (at + 2 > total) {
    memset(storage, 0, STORAGE_SIZE);
  } else {
    storage_saved_len = lf_save_len();
    storage_saved_hash = lf_save_hash(storage, storage_saved_len);
    storage_flushed_once = true;
    storage_last_flush_ms = lefony_millis();
  }
}

static void lf_save_store(uint32_t to_write) {
  if (!storage || to_write == 0) return;
  if (to_write > STORAGE_SIZE) to_write = STORAGE_SIZE;

  static const char name[] = SAVE_FILENAME;
  LefonyFileRequest r = lefony_file_request(LEFONY_FILE_OPEN);
  r.flags = LEFONY_FILE_WRITABLE | LEFONY_FILE_CREATE | LEFONY_FILE_TRUNCATE;
  r.path = (uint32_t)(uintptr_t)name;
  r.pathBytes = sizeof(name) - 1;
  int32_t h = lf_file_call(&r, NULL, 0);
  if (h < 0) return;

  uint32_t off = 0;
  while (off < to_write) {
    uint32_t chunk = to_write - off;
    if (chunk > LEFONY_FILE_TRANSFER_BYTES) chunk = LEFONY_FILE_TRANSFER_BYTES;
    r = lefony_file_request(LEFONY_FILE_WRITE);
    r.handle = (uint32_t)h;
    r.buffer = (uint32_t)(uintptr_t)(storage + off);
    r.length = chunk;
    int32_t wrote = lf_file_call(&r, NULL, 0);
    if (wrote <= 0) break;
    off += (uint32_t)wrote;
  }

  r = lefony_file_request(LEFONY_FILE_CLOSE);
  r.handle = (uint32_t)h;
  lf_file_call(&r, NULL, 0);
}

static void lf_save_flush(bool force) {
  if (!storage_dirty || !storage) return;
  if (!force) {
    uint32_t now = lefony_millis();
    if ((now - storage_dirty_ms) < SAVE_DEBOUNCE_MS) return;
    if (storage_flushed_once && (now - storage_last_flush_ms) < SAVE_COOLDOWN_MS) return;
  }
  storage_dirty = false;
  uint32_t to_write = lf_save_len();
  uint32_t h = lf_save_hash(storage, to_write);
  if (storage_flushed_once && to_write == storage_saved_len && h == storage_saved_hash) {
    return;
  }
  lf_save_store(to_write);
  storage_saved_len = to_write;
  storage_saved_hash = h;
  storage_flushed_once = true;
  storage_last_flush_ms = lefony_millis();
}

uint8_t *np_storage(uint32_t *size) {
  ensure_init();
  if (!storage) {
    storage = (uint8_t *)calloc(STORAGE_SIZE + 64, 1);
  }
  if (!storage_loaded && storage) {
    storage_loaded = true;
    lf_save_load();
  }
  if (size) *size = STORAGE_SIZE;
  return storage;
}

void np_storage_changed(void) {
  if (!storage) return;
  storage_dirty = true;
  storage_dirty_ms = lefony_millis();
}

bool np_slow(void) { return false; }
const char *np_target(void) { return "lefony"; }
void np_begin(void) { ensure_init(); }
int np_end(void) {
  present_fb(false);
  lf_save_flush(true);
  return 0;
}
