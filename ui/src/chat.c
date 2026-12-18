#include "chat.h"
#include "sheet.h"
#include "json.h"
#include "proc.h"

#include <string.h>

static const char *CHAT_CSS =
    ".chat-list { background-color: #f0f2f5; }"
    ".chat-list row { background-color: transparent; padding: 4px 12px; }"
    ".bubble-in, .bubble-out { border-radius: 12px;}"
    ".bubble-in {"
    "  background-color: #2c2c2e;"
    "  color: #ffffff;"
    "}"
    ".bubble-out {"
    "  background-color: #0a84ff;"
    "  color: #ffffff;"
    "}"
    ".bubble-in .when { color: #65676b; }"
    ".bubble-out .when { color: #d6e8ff; }";



struct Chat {
    GtkWidget *pane;
    GtkWidget *scroll;
    GtkWidget *list;
    GtkWidget *input;
    void (*open_svg)(const char *path, gpointer user);
    gpointer open_data;
};

static void chat_css(void)
{
    static int loaded;
    GtkCssProvider *provider;

    if (loaded)
        return;
    loaded = 1;
    provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, CHAT_CSS, -1, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

static void chat_on_size(GtkWidget *widget, GdkRectangle *allocation, gpointer data)
{
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(data);
    double upper = gtk_adjustment_get_upper(adj);
    double page = gtk_adjustment_get_page_size(adj);

    (void)widget;
    (void)allocation;
    gtk_adjustment_set_value(adj, upper > page ? upper - page : 0);
}

static int chat_has_text(const char *text)
{
    const char *p;

    if (!text)
        return 0;
    for (p = text; *p; p++) {
        if (*p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
            return 1;
    }
    return 0;
}

static void chat_submit(GtkTextView *view, Chat *chat)
{
    GtkTextBuffer *buf = gtk_text_view_get_buffer(view);
    GtkTextIter start;
    GtkTextIter end;
    char *text;

    gtk_text_buffer_get_bounds(buf, &start, &end);
    text = gtk_text_buffer_get_text(buf, &start, &end, FALSE);
    if (!chat_has_text(text)) {
        g_free(text);
        return;
    }
    (void)chat;
    if (chat_queue(text) != 0) {
        g_free(text);
        return;
    }
    gtk_text_buffer_set_text(buf, "", -1);
    g_free(text);
}

static gboolean chat_input_key(GtkWidget *view, GdkEventKey *event, gpointer data)
{
    if (event->keyval != GDK_KEY_Return && event->keyval != GDK_KEY_KP_Enter)
        return FALSE;
    if (event->state & GDK_SHIFT_MASK)
        return FALSE;
    chat_submit(GTK_TEXT_VIEW(view), data);
    return TRUE;
}

Chat *chat_new(void)
{
    Chat *chat = g_new0(Chat, 1);
    GtkWidget *pane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    GtkWidget *list = gtk_list_box_new();
    GtkWidget *input_scroll = gtk_scrolled_window_new(NULL, NULL);
    GtkWidget *input = gtk_text_view_new();

    chat_css();
    chat->pane = pane;
    chat->scroll = scroll;
    chat->list = list;
    chat->input = input;

    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
        GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_style_context_add_class(gtk_widget_get_style_context(list), "chat-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
    gtk_container_add(GTK_CONTAINER(scroll), list);
    g_signal_connect(list, "size-allocate", G_CALLBACK(chat_on_size), scroll);

    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(input), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(input), 8);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(input), 8);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(input), 6);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(input), 6);
    gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(input), FALSE);
    g_signal_connect(input, "key-press-event", G_CALLBACK(chat_input_key), chat);

    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(input_scroll),
        GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(input_scroll), GTK_SHADOW_IN);
    gtk_widget_set_size_request(input_scroll, -1, 96);
    gtk_widget_set_margin_start(input_scroll, 8);
    gtk_widget_set_margin_end(input_scroll, 8);
    gtk_widget_set_margin_top(input_scroll, 6);
    gtk_widget_set_margin_bottom(input_scroll, 6);
    gtk_container_add(GTK_CONTAINER(input_scroll), input);

    gtk_box_pack_start(GTK_BOX(pane), scroll, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(pane), input_scroll, FALSE, FALSE, 0);
    return chat;
}

GtkWidget *chat_widget(Chat *chat)
{
    return chat->pane;
}

void chat_clear(Chat *chat)
{
    GList *rows;
    GList *p;

    if (!chat)
        return;
    rows = gtk_container_get_children(GTK_CONTAINER(chat->list));
    for (p = rows; p; p = p->next)
        gtk_container_remove(GTK_CONTAINER(chat->list), p->data);
    g_list_free(rows);
}

void chat_on_svg(Chat *chat, void (*fn)(const char *path, gpointer user), gpointer user)
{
    if (!chat)
        return;
    chat->open_svg = fn;
    chat->open_data = user;
}

static gboolean chat_svg_click(GtkWidget *bubble, GdkEventButton *event, gpointer data)
{
    Chat *chat = data;
    const char *path = g_object_get_data(G_OBJECT(bubble), "svg");

    (void)event;
    if (chat->open_svg && path)
        chat->open_svg(path, chat->open_data);
    return TRUE;
}

static void chat_bubble(Chat *chat, const char *from, const char *time, const char *text, const char *svg, int outgoing)
{
    GtkWidget *bubble;
    GtkWidget *box;
    GtkWidget *head;
    GtkWidget *body;
    GtkWidget *row;
    const char *kind;

    body = gtk_label_new(text);
    gtk_label_set_line_wrap(GTK_LABEL(body), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(body), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(body), 45);
    gtk_label_set_xalign(GTK_LABEL(body), 0);
    gtk_label_set_selectable(GTK_LABEL(body), TRUE);

    box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    /* Внутренние отступы внутри пузыря, чтобы закругления не съедали текст */
    gtk_widget_set_margin_top(box, 10);
    gtk_widget_set_margin_bottom(box, 10);
    gtk_widget_set_margin_start(box, 14);
    gtk_widget_set_margin_end(box, 14);

    if ((from && *from) || (time && *time)) {
        GtkWidget *who = gtk_label_new(from ? from : "");
        GtkWidget *when = gtk_label_new(time ? time : "");
        PangoAttrList *bold = pango_attr_list_new();

        head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_label_set_xalign(GTK_LABEL(who), 0);
        gtk_label_set_xalign(GTK_LABEL(when), 1);
        gtk_widget_set_hexpand(when, TRUE);
        pango_attr_list_insert(bold, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
        gtk_label_set_attributes(GTK_LABEL(who), bold);
        pango_attr_list_unref(bold);
        gtk_style_context_add_class(gtk_widget_get_style_context(when), "when");
        gtk_box_pack_start(GTK_BOX(head), who, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(head), when, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(box), head, FALSE, FALSE, 0);
    }
    gtk_box_pack_start(GTK_BOX(box), body, FALSE, FALSE, 0);
    if (svg && *svg) {
        GdkPixbuf *pixbuf = sheet_pixbuf(svg, 320);

        if (pixbuf) {
            GtkWidget *pic = gtk_image_new_from_pixbuf(pixbuf);

            g_object_unref(pixbuf);
            gtk_widget_set_halign(pic, GTK_ALIGN_START);
            gtk_box_pack_start(GTK_BOX(box), pic, FALSE, FALSE, 0);
        }
    }

    /* GtkBox фон из CSS не рисует. EventBox рисует. */
    bubble = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(bubble), TRUE);
    gtk_widget_set_halign(bubble, outgoing ? GTK_ALIGN_END : GTK_ALIGN_START);

    /* Внешние отступы самого пузыря в списке */
    gtk_widget_set_margin_top(bubble, 4);
    gtk_widget_set_margin_bottom(bubble, 4);
    gtk_widget_set_margin_start(bubble, 12);
    gtk_widget_set_margin_end(bubble, 12);

    kind = outgoing ? "bubble-out" : "bubble-in";
    gtk_style_context_add_class(gtk_widget_get_style_context(bubble), kind);
    if (svg && *svg) {
        g_object_set_data_full(G_OBJECT(bubble), "svg", g_strdup(svg), g_free);
        g_signal_connect(bubble, "button-press-event", G_CALLBACK(chat_svg_click), chat);
    }
    gtk_container_add(GTK_CONTAINER(bubble), box);

    row = gtk_list_box_row_new();
    gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
    gtk_container_add(GTK_CONTAINER(row), bubble);
    gtk_list_box_insert(GTK_LIST_BOX(chat->list), row, -1);
    gtk_widget_show_all(row);
}

void chat_add(Chat *chat, const char *from, const char *time, const char *text, int outgoing)
{
    chat_bubble(chat, from, time, text, NULL, outgoing);
}

void chat_add_svg(Chat *chat, const char *from, const char *time, const char *text, const char *svg, int outgoing)
{
    chat_bubble(chat, from, time, text, svg, outgoing);
}

void chat_read_jsonl(Chat *chat, char *text)
{
    char *line = text;
    GQuark from_id = g_quark_from_static_string("from");
    GQuark time_id = g_quark_from_static_string("time");
    GQuark text_id = g_quark_from_static_string("text");
    GQuark out_id = g_quark_from_static_string("out");

    if (!chat || !text)
        return;
    while (*line) {
        char *end = strchr(line, '\n');
        char saved = 0;
        JsonNode *node;

        if (end) {
            saved = *end;
            *end = 0;
        }
        if (end && end > line && end[-1] == '\r')
            end[-1] = 0;
        if (*line) {
            node = json_value(line, NULL, NULL);
            if (node && node->type == JSON_OBJECT) {
                JsonNode *flag = json_object_get(node, out_id);
                const char *from = json_object_get_string(node, from_id, "");
                const char *when = json_object_get_string(node, time_id, "");
                const char *body = json_object_get_string(node, text_id, "");
                int outgoing = flag && flag->type == JSON_BOOL && flag->value.b;

                chat_add(chat, from, when, body, outgoing);
            }
            if (node)
                json_free(node);
        }
        if (!end)
            break;
        if (end > line && end[-1] == 0 && saved)
            end[-1] = '\r';
        *end = saved;
        line = end + 1;
    }
}
