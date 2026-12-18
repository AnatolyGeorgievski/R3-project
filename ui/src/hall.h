#ifndef HALL_H
#define HALL_H

#include <gtk/gtk.h>

typedef struct Hall Hall;
typedef struct Chat Chat;
typedef struct Resource Resource;

Hall *hall_new(void);
GtkWidget *hall_window(Hall *hall);
void hall_set_title(Hall *hall, const char *title);
void hall_post(Hall *hall, const char *text);
Chat *hall_chat(Hall *hall);
Resource *hall_resource(Hall *hall);
/* Документ SVG в колонке чтения и уменьшенная копия в чате. 0 — открыт. */
int hall_open_svg(Hall *hall, const char *path);
const char *hall_svg(Hall *hall);

#endif
