// license:GPL-2.0+
// copyright-holders:Team Europe
/* Bitmap UI: anti-aliased proportional text on 8bpp bitmaps (both screens) */
#ifndef UI_H
#define UI_H
#include <stdint.h>

typedef struct { uint8_t adv; int8_t ox; uint8_t w; uint16_t off; } ui_glyph_t;
typedef struct { uint8_t h, asc, n; const ui_glyph_t *gl; const uint8_t *px; } ui_font_t;
extern const ui_font_t font_body, font_bold, font_small, font_title, font_logo;

/* screens */
enum { UI_TOP = 0, UI_BOT = 1 };
/* colours: 0..7 backgrounds (text can be drawn on them), 8..15 foregrounds */
enum {
	C_BG = 0, C_HEAD, C_SEL, C_PANEL, C_FOOT, C_BLACK, C_ACCENT, C_LINE,
	C_WHITE = 8, C_GOLD, C_TEXT, C_DIM, C_BLUE, C_RED, C_GREEN, C_DARK
};
/* symbol characters */
#define SYM_LEFT  "\x7f"
#define SYM_RIGHT "\x80"
#define SYM_UP    "\x81"
#define SYM_DOWN  "\x82"
#define SYM_DOTS  "\x83"
#define SYM_DOT   "\x84"

void ui_init(void);                       /* sub screen bitmap mode + palette */
void ui_top_show(void);                   /* main screen: menu bitmap mode + palette */
void ui_clear(int s, int col);
void ui_rect(int s, int x, int y, int w, int h, int col);
int  ui_textw(const ui_font_t *f, const char *t);
/* draws text with its line box top at y; clips to maxw (0 = no limit) with an ellipsis; returns width */
int  ui_text(int s, const ui_font_t *f, int x, int y, const char *t, int fg, int maxw);
int  ui_text_r(int s, const ui_font_t *f, int xr, int y, const char *t, int fg);       /* right aligned */
int  ui_text_c(int s, const ui_font_t *f, int xc, int y, const char *t, int fg);       /* centred */
int  ui_wrap(int s, const ui_font_t *f, int x, int y, int w, const char *t, int fg, int lh, int maxlines);
int  ui_printf(int s, const ui_font_t *f, int x, int y, int fg, const char *fmt, ...);
void ui_fmt(char *buf, int n, const char *fmt, ...);
void ui_badge(int s, int x, int y, const char *label, int bg);   /* button label, 13px high; */
int  ui_badgew(const char *label);
void ui_flush(int s);
void ui_flush_rows(int s, int y0, int y1);
#endif
