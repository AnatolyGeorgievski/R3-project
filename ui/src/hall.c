#include "hall.h"
#include "chat.h"
#include "resource.h"
#include "sheet.h"
#include <glib.h>
#include <stdio.h>
#include <string.h>

struct Hall {
    GtkWidget *window;
    GtkWidget *header;
    GtkWidget *query;
    GtkWidget *text;
    GtkWidget *status;
    Chat *chat;
    Resource *resource;
    Sheet *sheet;
    char *svg;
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

const char *hall_svg(Hall *hall)
{
    return hall->svg;
}

static char svg_msg[160] = "схема в чтении";

static void hall_svg_click(const char *path, gpointer user)
{
    Hall *hall = user;

    if (sheet_open_svg(hall->sheet, path, svg_msg, sizeof svg_msg) != 0)
        hall_post(hall, svg_msg);
}

static int svg_name(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (!dot)
        return 0;
    return g_ascii_strcasecmp(dot, ".svg") == 0 || g_ascii_strcasecmp(dot, ".svgz") == 0;
}

int hall_open_svg(Hall *hall, const char *path)
{
    char *base;

    if (!path || !svg_name(path))
        return -1;
    if (sheet_open_svg(hall->sheet, path, svg_msg, sizeof svg_msg) != 0) {
        hall_post(hall, svg_msg);
        return -1;
    }
    g_free(hall->svg);
    hall->svg = g_strdup(path);
    base = g_path_get_basename(path);
    chat_add_svg(hall->chat, "схема", "", base, path, 0);
    g_free(base);
    snprintf(svg_msg, sizeof svg_msg, "схема в чтении");
    hall_post(hall, svg_msg);
    return 0;
}

static void hall_drop(GtkWidget *widget, GdkDragContext *context, gint x, gint y,
    GtkSelectionData *data, guint info, guint time, gpointer user)
{
    Hall *hall = user;
    gchar **uris = gtk_selection_data_get_uris(data);
    gchar **p;

    (void)widget;
    (void)context;
    (void)x;
    (void)y;
    (void)info;
    (void)time;
    if (!uris)
        return;
    for (p = uris; *p; p++) {
        gchar *file = g_filename_from_uri(*p, NULL, NULL);
        if (file && svg_name(file))
            hall_open_svg(hall, file);
        g_free(file);
    }
    g_strfreev(uris);
}

static const char *sample_svg(void)
{
    static const char *paths[] = {
        "../docs/медиа-сервис.svg",
        "docs/медиа-сервис.svg",
        NULL
    };
    int i;

    for (i = 0; paths[i]; i++) {
        if (g_file_test(paths[i], G_FILE_TEST_IS_REGULAR))
            return paths[i];
    }
    return NULL;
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
    GtkWidget *status;
    static const GtkTargetEntry drop_svg[] = {
        { "text/uri-list", 0, 0 }
    };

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
    hall->sheet = sheet_new();
    hall->text = GTK_WIDGET(sheet_text(hall->sheet));
    chat_on_svg(hall->chat, hall_svg_click, hall);
    gtk_drag_dest_set(sheet_widget(hall->sheet), GTK_DEST_DEFAULT_ALL, drop_svg, 1, GDK_ACTION_COPY);
    g_signal_connect(sheet_widget(hall->sheet), "drag-data-received", G_CALLBACK(hall_drop), hall);

    gtk_paned_set_wide_handle(GTK_PANED(hpaned), TRUE);
    gtk_paned_set_wide_handle(GTK_PANED(reading), TRUE);
    gtk_paned_pack1(GTK_PANED(reading), column("чат", chat_widget(hall->chat)), TRUE, FALSE);
    gtk_paned_pack2(GTK_PANED(reading), column("чтение", sheet_widget(hall->sheet)), TRUE, FALSE);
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
    if (sample_svg())
        hall_open_svg(hall, sample_svg());
    return hall;
}
