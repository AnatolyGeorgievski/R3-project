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

#endif
