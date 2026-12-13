// license:GPL-2.0+
// copyright-holders:Team Europe
#ifndef CONSOLE_H
#define CONSOLE_H
void con_init(void);
void con_clear(void);
void con_goto(int x, int y);
void con_color(int p);
void con_putc(char c);
void con_puts(const char *s);
void con_printf(const char *fmt, ...);
void con_bar(int y, int pal);
void con_clear_bars(void);
#endif
