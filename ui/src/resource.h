#ifndef RESOURCE_H
#define RESOURCE_H

#include <gtk/gtk.h>

typedef struct Resource Resource;

/* Дерево по пути uri. Колонки: имя, uri, mimeType.
 * Промежуточный сегмент пути — папка. Лист несёт имя и mimeType. */
Resource *resource_new(void);
GtkWidget *resource_widget(Resource *res);
void resource_clear(Resource *res);
void resource_add(Resource *res, const char *name, const char *uri, const char *mime);
void resource_on_pick(Resource *res, void (*fn)(const char *uri, gpointer user), gpointer user);

#endif
