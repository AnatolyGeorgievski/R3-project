#ifndef CHAT_H
#define CHAT_H

#include <gtk/gtk.h>

typedef struct Chat Chat;

/* Список пузырей. Чужое слева, своё справа.
 * В пузыре: от кого, время, текст.
 * chat_add вызывается из нити GTK. Строки копирует подпись виджета.
 * outgoing: 0 чужое, иначе своё. */
Chat *chat_new(void);
GtkWidget *chat_widget(Chat *chat);
void chat_add(Chat *chat, const char *from, const char *time, const char *text, int outgoing);
/* Тот же пузырь и картинка SVG под текстом. Щелчок отдаёт путь в chat_on_svg. */
void chat_add_svg(Chat *chat, const char *from, const char *time, const char *text, const char *svg, int outgoing);
void chat_on_svg(Chat *chat, void (*fn)(const char *path, gpointer user), gpointer user);
void chat_clear(Chat *chat);

/* Строка jsonl: {"from","time","text"} и необязательное "out": true|false.
 * Буфер на время разбора можно портить по переводам строки, потом он цел. */
void chat_read_jsonl(Chat *chat, char *text);

#endif
