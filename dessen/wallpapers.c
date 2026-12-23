/* Wallpaper Downloader for CrossPoint builds with dessen: the catalogs as
   pictures, a full preview, and saving to the sleep folder.

   Firmware without dessen ignores app.bin and keeps using device.json, so both
   read the same catalogs. The app has to start on every dessen board, since the
   firmware does not fall back to device.json: it fits the default 64 KB, needs
   no PSRAM, and works by keys or by touch.

   Downloads are slow on these readers, so browsing only fetches the small
   pictures (about 9 KB), and keeps them. The preview enlarges the same picture;
   the wallpaper itself (up to 1 MB) is fetched when it is saved. */
#include "dessen.h"

#define INDEX_URL "https://raw.githubusercontent.com/jadehawk/wallpapers.crosspoint-plugin/main/catalogs/index.json"
#define PAGE_SIZE 16 /* a page file holds one more, which says there is a next page */
#define MAX_LISTS 24
#define THUMB_W 200
#define THUMB_H 333
#define THUMBS 64 /* pictures kept on the card, about 9 KB each */
#define PAGES 32  /* catalog pages kept, about 10 KB each */
#define GAP 12
#define MARGIN 16

typedef struct {
  char title[48], url[160];
  int pages; /* 0: not known */
} list_t;
typedef struct {
  char id[48], title[80], url[176], thumb[192];
} item_t;

static list_t lists[MAX_LISTS];
static item_t items[PAGE_SIZE];
static int list_n, item_n, more; /* more: another page follows */
static int page, top, sel;       /* top: the first item on the screen */
static char made[40];            /* when the catalogs were made: a kept page is good until then */
static int thumb_ok[PAGE_SIZE], saved[PAGE_SIZE];

static union {
  char text[16 * 1024]; /* the largest page file is about 10 KB */
  unsigned char bytes[16 * 1024];
} buf;

static dsn_device_info dev;
static int W, H, body, small, bar, foot, cols, rows, per, cell_h, grid_x;

/* ---- strings ---- */

static int len(const char *s) { return dsn__len(s); }

static char *put(char *p, const char *s) {
  while (*s) *p++ = *s++;
  *p = 0;
  return p;
}

static char *put_num(char *p, int v) {
  char t[12];
  int n = 0;
  do t[n++] = (char)('0' + v % 10);
  while (v /= 10);
  while (n) *p++ = t[--n];
  *p = 0;
  return p;
}

/* What follows the first `key` in [s, end), or 0. */
static const char *find(const char *s, const char *end, const char *key) {
  int n = len(key), i;
  for (; s + n <= end; s++) {
    for (i = 0; i < n && s[i] == key[i];) i++;
    if (i == n) return s + n;
  }
  return 0;
}

static int hex4(const char *s) {
  int v = 0, i;
  for (i = 0; i < 4; i++) {
    int c = s[i], d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
    if (d < 0) return -1;
    v = v << 4 | d;
  }
  return v;
}

/* The JSON string after `key` in [s, end), as UTF-8. 0 when it is missing or
   does not fit; `cut` allows a long one to be shortened. */
static int json_string(const char *s, const char *end, const char *key, char *out, int cap, int cut) {
  int n = 0;
  out[0] = 0;
  s = find(s, end, key);
  if (!s) return 0;
  while (s < end && *s == ' ') s++;
  if (s >= end || *s++ != '"') return 0;
  while (s < end && *s != '"') {
    char c[4];
    int size = 1, i;
    unsigned cp = (unsigned char)*s++;
    c[0] = (char)cp;
    if (cp == '\\' && s < end) {
      char e = *s++;
      c[0] = e == 'n' || e == 't' || e == 'r' ? ' ' : e;
      if (e == 'u' && s + 4 <= end) {
        int v = hex4(s), low;
        if (v < 0) return 0;
        s += 4;
        if (v >= 0xd800 && v < 0xdc00 && s + 6 <= end && s[0] == '\\' && s[1] == 'u' && (low = hex4(s + 2)) >= 0xdc00) {
          v = 0x10000 + ((v - 0xd800) << 10) + (low - 0xdc00);
          s += 6;
        }
        if (v < 0x20) v = ' ';
        if (v < 0x80) c[0] = (char)v;
        else if (v < 0x800) c[0] = (char)(0xc0 | v >> 6), c[1] = (char)(0x80 | (v & 63)), size = 2;
        else if (v < 0x10000)
          c[0] = (char)(0xe0 | v >> 12), c[1] = (char)(0x80 | (v >> 6 & 63)), c[2] = (char)(0x80 | (v & 63)), size = 3;
        else
          c[0] = (char)(0xf0 | v >> 18), c[1] = (char)(0x80 | (v >> 12 & 63)), c[2] = (char)(0x80 | (v >> 6 & 63)),
          c[3] = (char)(0x80 | (v & 63)), size = 4;
      }
    } else if (cp >= 0xc0) { /* a whole character or none of it */
      int rest = cp >= 0xf0 ? 3 : cp >= 0xe0 ? 2 : 1;
      while (rest-- && s < end && (*s & 0xc0) == 0x80) c[size++] = *s++;
    }
    if (n + size >= cap) {
      if (cut) break;
      out[0] = 0;
      return 0;
    }
    for (i = 0; i < size; i++) out[n++] = c[i];
  }
  out[n] = 0;
  return n > 0;
}

/* ---- files and the network ---- */

static int read_text(const char *path) {
  int n = dsn_fs_read(path, len(path), buf.text, sizeof buf.text - 1);
  if (n < 0) n = 0;
  buf.text[n] = 0;
  return n;
}

static int exists(const char *path) {
  char c;
  return dsn_fs_read_at(path, len(path), 0, &c, 1) == 1;
}

static int fetch(const char *url, const char *dest) {
  char req[320];
  return dsn_request_save(req, dsn_request_get(req, sizeof req, url), dest);
}

/* An id becomes a file name, so only a plain one is taken. */
static int plain_id(const char *s) {
  if (!*s) return 0;
  for (; *s; s++)
    if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || *s == '-' || *s == '_')) return 0;
  return 1;
}

static void sleep_path(char *out, const char *folder, const char *id) { put(put(put(out, folder), id), ".bmp"); }

static int is_saved(const char *id) {
  char path[80];
  sleep_path(path, "/.sleep/", id);
  if (exists(path)) return 1;
  sleep_path(path, "/sleep/", id);
  return exists(path);
}

static void message(const char *title, const char *line, const char *confirm);

/* ---- the catalogs ---- */

/* Reads the lists in the array after `key`: the live index, or device.json. */
static int parse_lists(int n, const char *key) {
  const char *end = buf.text + n, *s = find(buf.text, end, key), *close, *next;
  int count = 0;
  if (!s) return 0;
  close = find(s, end, "]");
  if (close) end = close;
  s = find(s, end, "\"title\":");
  while (s && count < MAX_LISTS) {
    list_t *l = &lists[count];
    const char *from = s - 8, *p; /* 8: the key itself */
    next = find(s, end, "\"title\":");
    if (json_string(from, next ? next : end, "\"title\":", l->title, sizeof l->title, 1) &&
        json_string(from, next ? next : end, "\"url\":", l->url, sizeof l->url, 0)) {
      l->pages = 0;
      p = find(from, next ? next : end, "\"pages\":");
      while (p && *p == ' ') p++;
      while (p && *p >= '0' && *p <= '9' && l->pages < 100000) l->pages = l->pages * 10 + *p++ - '0';
      count++;
    }
    s = next;
  }
  return count;
}

/* The live index, else the last one fetched, else the lists the plugin ships. */
static void load_lists(void) {
  char path[256];
  int n;
  if (dsn_cache_path("index.json", path, sizeof path) > 0) {
    if (dsn_wifi_connect() >= 0) fetch(INDEX_URL, path);
    n = read_text(path);
    json_string(buf.text, buf.text + n, "\"generated_at\":", made, sizeof made, 1);
    list_n = parse_lists(n, "\"catalogs\":");
  }
  if (!list_n && dsn_config_path("device.json", path, sizeof path) > 0) list_n = parse_lists(read_text(path), "\"lists\":");
}

/* 0, or a DSN_ERR_*. What was loaded before stays when it fails. */
static int load_page(const list_t *l, int number) {
  char url[200], key[240], path[256], *p = url;
  const char *s = l->url, *end, *next;
  int n, seen = 0;
  while (*s && p < url + 180) {
    if (find(s, s + (len(s) < 6 ? len(s) : 6), "{page}")) p = put_num(p, number), s += 6;
    else *p++ = *s++;
  }
  *p = 0;
  put(put(key, made), url);
  if (dsn_cache_get("page", PAGES, key, path, sizeof path) <= 0) {
    message(l->title, "Loading\xe2\x80\xa6", "");
    if (dsn_wifi_connect() < 0) return DSN_ERR_UNAVAILABLE;
    if ((n = dsn_cache_put("page", PAGES, key, path, sizeof path)) < 0) return n;
    if ((n = fetch(url, path)) < 0) {
      dsn_cache_remove("page", PAGES, key, path, sizeof path);
      return n;
    }
  }
  n = read_text(path);
  end = buf.text + n;
  s = find(buf.text, end, "\"items\":");
  if (!s) {
    dsn_cache_remove("page", PAGES, key, path, sizeof path);
    return DSN_ERR_FORMAT;
  }
  item_n = 0;
  for (s = find(s, end, "\"id\":"); s; s = next, seen++) {
    const char *from = s - 5, *to;
    next = find(s, end, "\"id\":");
    to = next ? next : end;
    if (seen < PAGE_SIZE) {
      item_t *it = &items[item_n];
      if (!json_string(from, to, "\"id\":", it->id, sizeof it->id, 0) || !plain_id(it->id) ||
          !json_string(from, to, "\"url\":", it->url, sizeof it->url, 0))
        continue;
      json_string(from, to, "\"title\":", it->title, sizeof it->title, 1);
      json_string(from, to, "\"thumbnail\":", it->thumb, sizeof it->thumb, 0);
      thumb_ok[item_n] = 0;
      saved[item_n] = is_saved(it->id);
      item_n++;
    }
  }
  more = seen > PAGE_SIZE;
  page = number;
  return 0;
}

/* ---- drawing ---- */

static void text(int x, int y, int w, int font, int align, int flags, const char *s) {
  dsn_text_box(x, y, w, dsn_line_height(font), s, len(s), font, align, 1, flags);
}

/* The bar: a back arrow where there is touch, a title, and a detail. */
static void draw_bar(const char *title, const char *detail) {
  int x = MARGIN, dw = *detail ? (int)(dsn_measure_text(detail, len(detail), DSN_FONT_SMALL, 0) >> 16) + 4 : 0;
  if (dev.has_touch) {
    int mid = bar / 2, r = body / 3;
    dsn_line(x, mid, x + 2 * r + 4, mid, 3, DSN_BLACK);
    dsn_line(x, mid, x + r, mid - r, 3, DSN_BLACK);
    dsn_line(x, mid, x + r, mid + r, 3, DSN_BLACK);
    x += 2 * r + 20;
    dsn_back_button(0, 0, W - dw - MARGIN, bar);
  }
  text(x, (bar - body) / 2, W - x - dw - 2 * MARGIN, DSN_FONT_BODY, DSN_ALIGN_LEFT, DSN_TEXT_BOLD, title);
  if (dw) text(W - MARGIN - dw, (bar - small) / 2, dw, DSN_FONT_SMALL, DSN_ALIGN_RIGHT, 0, detail);
  dsn_line(0, bar - 1, W, bar - 1, 1, DSN_BLACK);
}

/* The keys' names, or buttons to tap where there is touch and no hints. */
static void draw_foot(const char *back, const char *confirm, const char *prev, const char *next) {
  char s[4 * DSN_HINT_LABEL_MAX];
  if (!foot) return;
  dsn_fill(0, H - foot, W, foot, DSN_WHITE);
  if (dev.hint_height) {
    put(put(put(put(put(put(put(s, back), "\n"), confirm), "\n"), prev), "\n"), next);
    dsn_button_hints(s, len(s));
  } else {
    const char *l[3] = {prev, confirm, next};
    int i, w = (W - 4 * GAP) / 3, h = foot - GAP;
    for (i = 0; i < 3; i++) {
      int x = GAP + i * (w + GAP), y = H - foot + GAP / 2;
      if (!*l[i]) continue;
      dsn_stroke(x, y, w, h, DSN_BLACK, 2, h / 2, DSN_CORNERS_ALL);
      text(x + 8, y + (h - body) / 2, w - 16, DSN_FONT_BODY, DSN_ALIGN_CENTER, DSN_TEXT_BOLD, l[i]);
    }
  }
}

/* Which of those buttons a tap is on: -1, 0, 1, or 2 for none. */
static int foot_tap(int x, int y) {
  if (!foot || dev.hint_height || y < H - foot) return 2;
  return x < W / 3 ? -1 : x < 2 * W / 3 ? 0 : 1;
}

static void message(const char *title, const char *line, const char *confirm) {
  int y = (H - foot - body - 3 * body) / 2;
  dsn_clear();
  dsn_back_button(0, 0, 0, 0);
  if (dev.has_touch) draw_bar("", "");
  text(MARGIN, y, W - 2 * MARGIN, DSN_FONT_BODY, DSN_ALIGN_CENTER, DSN_TEXT_BOLD, title);
  dsn_text_box(MARGIN, y + body + 8, W - 2 * MARGIN, 3 * body, line, len(line), DSN_FONT_BODY, DSN_ALIGN_CENTER, 3, 0);
  draw_foot("Back", confirm, "", "");
  dsn_refresh();
}

static const char *why(int error) {
  if (error == DSN_ERR_UNAVAILABLE) return "Couldn't join a saved Wi-Fi network.";
  if (error == DSN_ERR_FORMAT) return "The answer wasn't one this app can read.";
  if (error == DSN_ERR_TOO_BIG) return "The file is too big.";
  return "The download failed. Check Wi-Fi and the card's space.";
}

/* Says what failed. 1 to try again, 0 for Back. */
static int retry(const char *title, int error) {
  if (error == DSN_ERR_CANCELLED) { /* the Back that stopped it comes as an event */
    dsn_wait_event();
    return 0;
  }
  message(title, why(error), "Try again");
  for (;;) {
    int e = dsn_wait_event(), t = DSN_EV_TYPE(e);
    if (t == DSN_EV_BACK) return 0;
    if (t == DSN_EV_CONFIRM || (t == DSN_EV_TAP && DSN_EV_Y(e) > bar)) return 1;
  }
}

/* A strip over the frame that says what is going on. */
static void notice(const char *s) {
  int h = small + 16, y = H - foot - h;
  dsn_fill(0, y, W, h, DSN_WHITE);
  dsn_line(0, y, W, y, 2, DSN_BLACK);
  text(MARGIN, y + 8, W - 2 * MARGIN, DSN_FONT_SMALL, DSN_ALIGN_CENTER, 0, s);
}

/* ---- the grid ---- */

static void cell(int i, int *x, int *y) {
  *x = grid_x + i % cols * (THUMB_W + GAP);
  *y = bar + GAP + i / cols * (cell_h + GAP);
}

static unsigned le32(const unsigned char *p) { return dsn__le(p, 4); }

static void draw_cell(int i) {
  const item_t *it = &items[i];
  unsigned char head[26];
  char path[256];
  int x, y;
  cell(i - top, &x, &y);
  dsn_fill(x, y, THUMB_W, cell_h, DSN_WHITE);
  if (thumb_ok[i] && dsn_cache_get("thumb", THUMBS, it->id, path, sizeof path) > 0 &&
      dsn_fs_read_at(path, len(path), 0, head, sizeof head) == (int)sizeof head) {
    int w = (int)le32(head + 18), h = (int)le32(head + 22);
    if (h < 0) h = -h;
    dsn_set_clip(x, y, THUMB_W, cell_h);
    dsn_image_draw(path, x + (THUMB_W - w) / 2, y + (cell_h - h) / 2);
    dsn_set_clip(0, 0, -1, 0);
  } else {
    dsn_text_box(x + 12, y + cell_h / 2 - 2 * small, THUMB_W - 24, 4 * small, it->title, len(it->title), DSN_FONT_SMALL,
                 DSN_ALIGN_CENTER, 4, 0);
  }
  dsn_stroke(x, y, THUMB_W, cell_h, DSN_BLACK, 1, 0, 0);
  if (saved[i]) {
    int w = (int)(dsn_measure_text("Saved", 5, DSN_FONT_SMALL, 0) >> 16) + 20;
    dsn_fill(x, y + cell_h - small - 8, w, small + 8, DSN_BLACK);
    text(x + 4, y + cell_h - small - 4, w - 8, DSN_FONT_SMALL, DSN_ALIGN_CENTER, DSN_TEXT_INVERTED, "Saved");
  }
  if (dev.has_buttons && i == sel) dsn_stroke(x - 6, y - 6, THUMB_W + 12, cell_h + 12, DSN_BLACK, 4, 0, 0);
}

static void draw_grid(const list_t *l) {
  char detail[40], *p = put_num(put(detail, "Page "), page);
  int i;
  if (l->pages) put_num(put(p, " of "), l->pages);
  dsn_clear();
  draw_bar(dev.has_buttons && item_n ? items[sel].title : l->title, detail);
  for (i = top; i < top + per && i < item_n; i++) draw_cell(i);
  if (dev.hint_height) draw_foot("Back", "Preview", "Previous", "Next");
  else draw_foot("", "", page > 1 || top ? "Previous" : "", more || top + per < item_n ? "Next" : "");
}

/* Whether the card holds the item's picture. */
static int have_thumb(int i) {
  char path[256];
  if (!thumb_ok[i]) thumb_ok[i] = dsn_cache_get("thumb", THUMBS, items[i].id, path, sizeof path) > 0;
  return thumb_ok[i];
}

/* 0, or a DSN_ERR_*. */
static int fetch_thumb(int i) {
  const item_t *it = &items[i];
  char path[256];
  int n;
  if (!it->thumb[0]) return DSN_ERR_FORMAT;
  if (dsn_wifi_connect() < 0) return DSN_ERR_UNAVAILABLE;
  if ((n = dsn_cache_put("thumb", THUMBS, it->id, path, sizeof path)) < 0) return n;
  if ((n = fetch(it->thumb, path)) < 0) {
    dsn_cache_remove("thumb", THUMBS, it->id, path, sizeof path);
    return n;
  }
  thumb_ok[i] = 1;
  return 0;
}

/* Shows the screen, then each picture it lacks as that arrives. Back stops it,
   and comes as an event next. */
static void show_grid(const list_t *l) {
  int i, n;
  for (i = top; i < top + per && i < item_n; i++) have_thumb(i);
  draw_grid(l);
  dsn_refresh();
  for (i = top; i < top + per && i < item_n; i++) {
    if (thumb_ok[i]) continue;
    n = fetch_thumb(i);
    if (n == DSN_ERR_CANCELLED || n == DSN_ERR_UNAVAILABLE) return;
    if (n < 0) continue;
    draw_cell(i);
    dsn_refresh();
  }
}

/* ---- the preview ---- */

/* The grid's picture, enlarged by a whole number so its dots stay even. */
static int draw_picture(int i) {
  char path[256];
  unsigned char *b = buf.bytes;
  int n, w, h, down, x, y, from, stride, bytes, dark_first, by, room = H - bar - foot;
  if (dsn_cache_get("thumb", THUMBS, items[i].id, path, sizeof path) <= 0) return DSN_ERR_IO;
  n = dsn_fs_read(path, len(path), b, sizeof buf.bytes);
  if (n < 62 || b[0] != 'B' || b[1] != 'M' || dsn__le(b + 28, 2) != 1 || le32(b + 30)) return DSN_ERR_FORMAT;
  from = (int)le32(b + 10), w = (int)le32(b + 18), h = (int)le32(b + 22);
  down = h < 0;
  if (down) h = -h;
  if (w < 1 || w > 1024 || h < 1 || h > 1024 || le32(b + 14) != 40) return DSN_ERR_FORMAT;
  stride = (w + 31) / 32 * 4, bytes = (w + 7) / 8;
  if (from < 62 || from > n || stride * h > n - from) return DSN_ERR_FORMAT;
  dark_first = b[54] + b[55] + b[56] < 384;
  by = W / w < room / h ? W / w : room / h;
  if (by < 1) by = 1;
  x = (W - w * by) / 2, y = bar + (room - h * by) / 2;
  dsn_set_clip(0, bar, W, room);
  if (down) {
    int row, k; /* closes the gaps between the rows, so it is one bitmap */
    for (row = 0; row < h; row++)
      for (k = 0; k < bytes; k++) b[row * bytes + k] = b[from + row * stride + k];
    dsn_bitmap(x, y, w * by, h * by, b, bytes * h, w, h, dark_first ? DSN_BITMAP_MASK : DSN_BITMAP_BW, DSN_BITMAP_STRETCH,
               DSN_BLACK, 0);
  } else {
    int row;
    for (row = 0; row < h; row++)
      dsn_bitmap(x, y + row * by, w * by, by, b + from + (h - 1 - row) * stride, bytes, w, 1,
                 dark_first ? DSN_BITMAP_MASK : DSN_BITMAP_BW, DSN_BITMAP_STRETCH, DSN_BLACK, 0);
  }
  dsn_set_clip(0, 0, -1, 0);
  dsn_stroke(x - 1, y - 1, w * by + 2, h * by + 2, DSN_BLACK, 1, 0, 0);
  return 0;
}

static int folder_exists(const char *path) {
  int n = dsn_fs_list(path, len(path), buf.text, sizeof buf.text);
  return n >= 0 || n == DSN_ERR_TOO_BIG;
}

/* Where a wallpaper is saved. An app cannot make a folder, so on a card with
   neither sleep folder it is /sleep.bmp: 1, for a file that may be another's. */
static int save_place(char *path, const char *id) {
  if (folder_exists("/.sleep")) sleep_path(path, "/.sleep/", id);
  else if (folder_exists("/sleep")) sleep_path(path, "/sleep/", id);
  else return put(path, "/sleep.bmp"), 1;
  return 0;
}

/* Downloads the wallpaper to `path`. A few are JPEG or PNG under the .bmp name,
   which the sleep screen cannot show, so those are converted. */
static int save_wallpaper(const item_t *it, const char *path) {
  unsigned char magic[2] = {0};
  char other[256];
  int n;
  if (dsn_wifi_connect() < 0) return DSN_ERR_UNAVAILABLE;
  if ((n = fetch(it->url, path)) < 0) return n;
  dsn_fs_read_at(path, len(path), 0, magic, sizeof magic);
  if (magic[0] == 'B' && magic[1] == 'M') return 0;
  n = DSN_ERR_FORMAT;
  if ((magic[0] == 0xff || magic[0] == 0x89) &&
      dsn_cache_path(magic[0] == 0xff ? "full.jpg" : "full.png", other, sizeof other) > 0) {
    /* The converter goes by the name, and copies a .bmp as it is. */
    n = dsn_image_convert(path, len(path), other, len(other), 2);
    if (n == 0) n = dsn_image_convert(other, len(other), path, len(path), dev.panel_height);
    dsn_fs_delete(other, len(other));
  }
  if (n < 0) dsn_fs_delete(path, len(path));
  return n;
}

/* What is said and offered, over the picture already on the screen. */
static void show_choices(const char *say, const char *confirm) {
  if (*say) notice(say);
  if (dev.hint_height) draw_foot("Back", confirm, "Previous", "Next");
  else draw_foot("", confirm, "Back", "Next");
  dsn_refresh();
}

static void show_preview(const char *say, const char *confirm) {
  dsn_clear();
  draw_bar(items[sel].title, "");
  if (!thumb_ok[sel] || draw_picture(sel) < 0) say = "No picture for this one. It can still be saved.";
  show_choices(say, confirm);
}

/* Moves the selection, over pages too. 1 when it moved, 0 at an end, or a
   DSN_ERR_*. */
static int step(const list_t *l, int by) {
  int to = sel + by, n;
  if (to >= 0 && to < item_n) {
    sel = to;
  } else {
    if (by < 0 ? page < 2 : !more) return 0;
    if ((n = load_page(l, page + (by < 0 ? -1 : 1))) < 0) return n;
    if (!item_n) return DSN_ERR_FORMAT;
    sel = by < 0 ? item_n - 1 : 0;
  }
  top = sel / per * per;
  return 1;
}

static void preview(const list_t *l) {
  for (;;) {
    const item_t *it = &items[sel];
    const char *say = saved[sel] ? "Already saved" : "", *confirm = saved[sel] ? "" : "Save";
    char path[80];
    int n, asked = 0, move = 0;
    if (!have_thumb(sel)) {
      message(it->title, "Loading the picture\xe2\x80\xa6", "");
      if (fetch_thumb(sel) == DSN_ERR_CANCELLED) {
        dsn_wait_event(); /* the Back that stopped it */
        return;
      }
    }
    show_preview(say, confirm);
    while (!move) {
      int e = dsn_wait_event(), t = DSN_EV_TYPE(e), save = t == DSN_EV_CONFIRM;
      if (t == DSN_EV_BACK) return;
      if (t == DSN_EV_PREV || t == DSN_EV_SWIPE_RIGHT) move = -1;
      if (t == DSN_EV_NEXT || t == DSN_EV_SWIPE_LEFT) move = 1;
      if (t == DSN_EV_TAP) {
        int at = foot_tap(DSN_EV_X(e), DSN_EV_Y(e));
        if (at == -1) return;
        if (at == 1) move = 1;
        save = at == 0;
      }
      if (save && *confirm) {
        int single = save_place(path, it->id);
        if (single && exists(path) && !asked) {
          asked = 1;
          say = "No .sleep folder. Replace /sleep.bmp?", confirm = "Replace";
        } else {
          show_choices("Downloading. This can take a while; Back stops it.", "");
          n = save_wallpaper(it, path);
          if (n == DSN_ERR_CANCELLED) dsn_wait_event();
          if (n == 0) saved[sel] = 1;
          asked = 0, confirm = n ? "Save" : "";
          say = n == DSN_ERR_CANCELLED             ? "Stopped. Nothing was saved."
                : n                                ? why(n)
                : !single && exists("/sleep.bmp") ? "Saved, but /sleep.bmp is shown before it."
                                                   : "Saved. Set Sleep Screen to Custom to see it.";
        }
        show_choices(say, confirm);
      }
      if (move && (n = step(l, move)) <= 0) {
        if (n < 0 && !retry("Couldn't Load the Page", n)) return;
        if (n < 0) show_preview(say, confirm);
        move = 0;
      }
    }
  }
}

static void browse(const list_t *l) {
  int n, moved = 1;
  sel = top = item_n = 0;
  do {
    n = load_page(l, 1);
    if (!n && !item_n) n = DSN_ERR_FORMAT;
    if (n < 0 && !retry("Couldn't Load the Catalog", n)) return;
  } while (n < 0);
  for (;;) {
    int e, t, by = 0;
    if (moved) show_grid(l);
    e = dsn_wait_event(), t = DSN_EV_TYPE(e), moved = 0;
    if (t == DSN_EV_BACK) return;
    if (t == DSN_EV_CONFIRM) moved = 1;
    if (t == DSN_EV_PREV) by = -1;
    if (t == DSN_EV_NEXT) by = 1;
    if (t == DSN_EV_SWIPE_DOWN || t == DSN_EV_SWIPE_RIGHT) by = top - sel - 1;
    if (t == DSN_EV_SWIPE_UP || t == DSN_EV_SWIPE_LEFT) by = top + per - sel;
    if (t == DSN_EV_TAP) {
      int i, x, y, tx = DSN_EV_X(e), ty = DSN_EV_Y(e), at = foot_tap(tx, ty);
      if (at == -1) by = top - sel - 1;
      if (at == 1) by = top + per - sel;
      for (i = 0; at == 2 && i < per && top + i < item_n; i++) {
        cell(i, &x, &y);
        if (tx >= x && tx < x + THUMB_W && ty >= y && ty < y + cell_h) sel = top + i, moved = 1;
      }
    }
    if (moved) {
      preview(l);
    } else if (by) {
      n = step(l, by);
      if (n < 0) retry("Couldn't Load the Page", n);
      moved = n != 0;
    }
  }
}

/* ---- the lists ---- */

static void draw_lists(int at, int first, int fit, int row) {
  int i;
  dsn_clear();
  dsn_back_button(0, 0, 0, 0);
  draw_bar("Wallpapers", "ReadMe.club");
  for (i = 0; i < fit && first + i < list_n; i++) {
    int y = bar + GAP / 2 + i * row, on = dev.has_buttons && first + i == at;
    if (on) dsn_fill_round(MARGIN / 2, y + 2, W - MARGIN, row - 4, DSN_BLACK, 10, DSN_CORNERS_ALL);
    text(MARGIN + 6, y + (row - body) / 2, W - 2 * MARGIN - 12, DSN_FONT_BODY, DSN_ALIGN_LEFT, on ? DSN_TEXT_INVERTED : 0,
         lists[first + i].title);
  }
  if (dev.hint_height) draw_foot("Back", "Open", "Up", "Down");
  else draw_foot("", "", first ? "Previous" : "", first + fit < list_n ? "Next" : "");
  dsn_refresh();
}

static void measure(void) {
  int room;
  dsn_device(&dev, sizeof dev);
  W = dsn_screen_width(), H = dsn_screen_height();
  body = dsn_line_height(DSN_FONT_BODY), small = dsn_line_height(DSN_FONT_SMALL);
  bar = body + 16;
  foot = dev.hint_height ? dev.hint_height : dev.has_touch ? body + 16 + GAP : 0;
  /* As many pictures as fit at their own size: scaling them would spoil the
     dither. A row may lose up to a fifth of its height to fit one more. */
  cols = (W - GAP) / (THUMB_W + GAP);
  if (cols < 1) cols = 1;
  room = H - foot - bar - GAP;
  rows = (room + THUMB_H / 5) / (THUMB_H + GAP);
  if (rows < 1) rows = 1;
  while (cols * rows > PAGE_SIZE) rows--;
  cell_h = room / rows - GAP;
  if (cell_h > THUMB_H) cell_h = THUMB_H;
  per = cols * rows;
  grid_x = (W - cols * (THUMB_W + GAP) + GAP) / 2;
}

int main(void) {
  int at = 0, first = 0, row, fit;
  measure();
  row = body + 18;
  fit = (H - foot - bar - GAP) / row;
  message("Wallpapers", "Loading the catalogs\xe2\x80\xa6", "");
  for (load_lists(); !list_n; load_lists())
    if (!retry("Couldn't Load the Catalogs", DSN_ERR_IO)) return 0;
  for (;;) {
    int e, t;
    draw_lists(at, first, fit, row);
  wait:
    e = dsn_wait_event(), t = DSN_EV_TYPE(e);
    if (t == DSN_EV_BACK) return 0;
    if (t == DSN_EV_CONFIRM) {
      browse(&lists[at]);
    } else if (t == DSN_EV_PREV || t == DSN_EV_NEXT) {
      at = (at + (t == DSN_EV_NEXT ? 1 : list_n - 1)) % list_n;
      first = at / fit * fit;
    } else {
      int turn = t == DSN_EV_SWIPE_UP ? 1 : t == DSN_EV_SWIPE_DOWN ? -1 : 0;
      if (t == DSN_EV_TAP) {
        int y = DSN_EV_Y(e) - bar - GAP / 2, tapped = foot_tap(DSN_EV_X(e), DSN_EV_Y(e));
        if (tapped == 2 && DSN_EV_Y(e) < bar) return 0;
        if (tapped == 2 && y >= 0 && y / row < fit && first + y / row < list_n) {
          at = first + y / row;
          browse(&lists[at]);
          continue;
        }
        if (tapped != 2) turn = tapped;
      }
      if (!turn || first + turn * fit < 0 || first + turn * fit >= list_n) goto wait;
      at = first += turn * fit;
    }
  }
}
