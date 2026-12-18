#ifndef SHEET_H
#define SHEET_H

#include <gtk/gtk.h>

typedef struct Sheet Sheet;

/* Правая колонка: текст или документ SVG.
 * SVG рисует librsvg в ширину панели, лист прокручивается. */
Sheet *sheet_new(void);
GtkWidget *sheet_widget(Sheet *sheet);
GtkTextView *sheet_text(Sheet *sheet);
void sheet_show_text(Sheet *sheet, const char *text);

/* 0 — открыт. Иначе текст ошибки в err (можно NULL). */
int sheet_open_svg(Sheet *sheet, const char *path, char *err, int err_len);

/* Уменьшенная копия для пузыря. max_width 0 — как в файле.
 * Возвращает новый pixbuf, вызывающий делает unref. NULL если файл не открылся. */
GdkPixbuf *sheet_pixbuf(const char *path, int max_width);

#endif
