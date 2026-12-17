#include "hall.h"
#include "chat.h"
#include "resource.h"
#include <glib.h>

struct Hall {
    GtkWidget *window;
    GtkWidget *header;
    GtkWidget *query;
    GtkWidget *text;
    GtkWidget *status;
    Chat *chat;
    Resource *resource;
};

typedef struct {
    Hall *hall;
    const char *text;
} HallNote;

static gboolean hall_note_idle(gpointer data)
{
    HallNote *note = data;
    gtk_label_set_text(GTK_LABEL(note->hall->status), note->text);
    g_slice_free(HallNote, note);
    return G_SOURCE_REMOVE;
}

void hall_post(Hall *hall, const char *text)
{
    HallNote *note = g_slice_new0(HallNote);
    note->hall = hall;
    note->text = text;// g_strdup(text ? text : ""); -- копировать не надо строка статическая
    g_idle_add(hall_note_idle, note);
}

static void on_query(GtkEntry *entry, gpointer user_data)
{
    Hall *hall = user_data;
    const char *q = gtk_entry_get_text(entry);
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(hall->text));
    char sbuf[256];
    size_t size = snprintf(sbuf, sizeof(sbuf), "запрос «%s» принят окном. канал project ещё не открыт.", q && *q ? q : "");
    gtk_text_buffer_set_text(buf, sbuf, size>sizeof(sbuf) ? sizeof(sbuf) : size);
}

static GtkWidget *column(const char *title, GtkWidget *child)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *label = gtk_label_new(title);

    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(box), child, TRUE, TRUE, 0);
    return box;
}

void hall_set_title(Hall *hall, const char *title)
{
    if (title && *title)
        gtk_header_bar_set_title(GTK_HEADER_BAR(hall->header), title);
}

Chat *hall_chat(Hall *hall)
{
    return hall->chat;
}

Resource *hall_resource(Hall *hall)
{
    return hall->resource;
}

GtkWidget *hall_window(Hall *hall)
{
    return hall->window;
}

Hall *hall_new(void)
{
    Hall *hall = g_new0(Hall, 1);
    GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    GtkWidget *header = gtk_header_bar_new();
    GtkWidget *entry = gtk_entry_new();
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *hpaned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    GtkWidget *reading = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    GtkWidget *scroll;
    GtkWidget *status;
    GtkTextBuffer *buf;

    hall->window = window;
    hall->header = header;
    hall->query = entry;

    gtk_header_bar_set_title(GTK_HEADER_BAR(header), "project");
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header), TRUE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "запрос");
    gtk_widget_set_hexpand(entry, TRUE);
    gtk_header_bar_set_custom_title(GTK_HEADER_BAR(header), entry);
    gtk_window_set_titlebar(GTK_WINDOW(window), header);
    gtk_window_set_default_size(GTK_WINDOW(window), 1100, 700);
    gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);
    g_signal_connect(entry, "activate", G_CALLBACK(on_query), hall);
    g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), NULL);

    hall->resource = resource_new();
    hall->chat = chat_new();

    scroll = gtk_scrolled_window_new(NULL, NULL);
    hall->text = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(hall->text), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(hall->text), 12);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(hall->text), 12);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(hall->text), 12);
    buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(hall->text));
    gtk_text_buffer_set_text(buf, "чтение. полка откроется, когда нить откроет канал.", -1);
    gtk_container_add(GTK_CONTAINER(scroll), hall->text);

    gtk_paned_set_wide_handle(GTK_PANED(hpaned), TRUE);
    gtk_paned_set_wide_handle(GTK_PANED(reading), TRUE);
    gtk_paned_pack1(GTK_PANED(reading), column("чат", chat_widget(hall->chat)), TRUE, FALSE);
    gtk_paned_pack2(GTK_PANED(reading), column("чтение", scroll), TRUE, FALSE);
    gtk_paned_set_position(GTK_PANED(reading), 420);
    gtk_paned_pack1(GTK_PANED(hpaned), column("ресурсы", resource_widget(hall->resource)), FALSE, FALSE);
    gtk_paned_pack2(GTK_PANED(hpaned), reading, TRUE, FALSE);
    gtk_paned_set_position(GTK_PANED(hpaned), 360);

    status = gtk_label_new("окно открыто, нить ещё не сказала");
    gtk_label_set_xalign(GTK_LABEL(status), 0);
    gtk_widget_set_margin_start(status, 8);
    gtk_widget_set_margin_end(status, 8);
    gtk_widget_set_margin_top(status, 4);
    gtk_widget_set_margin_bottom(status, 4);
    hall->status = status;

    gtk_box_pack_start(GTK_BOX(root), hpaned, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(root), status, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(window), root);
    return hall;
}
