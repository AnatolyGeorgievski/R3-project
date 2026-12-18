#include "sheet.h"

#include <librsvg/rsvg.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Sheet {
    GtkWidget *stack;
    GtkWidget *text_scroll;
    GtkWidget *text;
    GtkWidget *svg_scroll;
    GtkWidget *image;
    RsvgHandle *svg;
    int view_w;
};

static GdkPixbuf *render_svg(RsvgHandle *svg, int box_w)
{
    gdouble iw = 0;
    gdouble ih = 0;
    int w;
    int h;
    cairo_surface_t *surface;
    cairo_t *cr;
    RsvgRectangle vp;
    GError *err = NULL;
    GdkPixbuf *pixbuf;

    if (!rsvg_handle_get_intrinsic_size_in_pixels(svg, &iw, &ih) || iw < 1 || ih < 1) {
        iw = 800;
        ih = 600;
    }
    if (box_w < 80)
        box_w = 760;
    w = box_w;
    h = (int)ceil(ih * ((double)w / iw));
    if (h < 1)
        h = 1;
    surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cr = cairo_create(surface);
    vp.x = 0;
    vp.y = 0;
    vp.width = w;
    vp.height = h;
    if (!rsvg_handle_render_document(svg, cr, &vp, &err)) {
        if (err)
            g_error_free(err);
        cairo_destroy(cr);
        cairo_surface_destroy(surface);
        return NULL;
    }
    pixbuf = gdk_pixbuf_get_from_surface(surface, 0, 0, w, h);
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    return pixbuf;
}

GdkPixbuf *sheet_pixbuf(const char *path, int max_width)
{
    GError *err = NULL;
    RsvgHandle *svg;
    GdkPixbuf *pixbuf;

    if (!path || !*path)
        return NULL;
    svg = rsvg_handle_new_from_file(path, &err);
    if (!svg) {
        if (err)
            g_error_free(err);
        return NULL;
    }
    pixbuf = render_svg(svg, max_width > 0 ? max_width : 760);
    g_object_unref(svg);
    return pixbuf;
}

static void sheet_redraw(Sheet *sheet)
{
    GdkPixbuf *pixbuf;
    int width;

    if (!sheet->svg)
        return;
    width = gtk_widget_get_allocated_width(sheet->svg_scroll) - 24;
    if (width < 80)
        width = sheet->view_w > 80 ? sheet->view_w : 760;
    pixbuf = render_svg(sheet->svg, width);
    if (!pixbuf)
        return;
    sheet->view_w = width;
    gtk_image_set_from_pixbuf(GTK_IMAGE(sheet->image), pixbuf);
    g_object_unref(pixbuf);
}

static void sheet_on_size(GtkWidget *widget, GdkRectangle *allocation, gpointer data)
{
    Sheet *sheet = data;
    int width = allocation->width - 24;

    (void)widget;
    if (!sheet->svg || width < 80)
        return;
    if (sheet->view_w > 0 && abs(width - sheet->view_w) < 8)
        return;
    sheet_redraw(sheet);
}

Sheet *sheet_new(void)
{
    Sheet *sheet = g_new0(Sheet, 1);
    GtkWidget *stack = gtk_stack_new();
    GtkWidget *text_scroll = gtk_scrolled_window_new(NULL, NULL);
    GtkWidget *text = gtk_text_view_new();
    GtkWidget *svg_scroll = gtk_scrolled_window_new(NULL, NULL);
    GtkWidget *image = gtk_image_new();

    sheet->stack = stack;
    sheet->text_scroll = text_scroll;
    sheet->text = text;
    sheet->svg_scroll = svg_scroll;
    sheet->image = image;

    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(text), 12);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(text), 12);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(text), 12);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(text)),
        "чтение. перетащи сюда SVG или открой схему из чата.", -1);
    gtk_container_add(GTK_CONTAINER(text_scroll), text);

    gtk_widget_set_halign(image, GTK_ALIGN_START);
    gtk_widget_set_valign(image, GTK_ALIGN_START);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(svg_scroll),
        GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(svg_scroll), image);
    g_signal_connect(svg_scroll, "size-allocate", G_CALLBACK(sheet_on_size), sheet);

    gtk_stack_add_named(GTK_STACK(stack), text_scroll, "text");
    gtk_stack_add_named(GTK_STACK(stack), svg_scroll, "svg");
    return sheet;
}

GtkWidget *sheet_widget(Sheet *sheet)
{
    return sheet->stack;
}

GtkTextView *sheet_text(Sheet *sheet)
{
    return GTK_TEXT_VIEW(sheet->text);
}

void sheet_show_text(Sheet *sheet, const char *text)
{
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(sheet->text));

    gtk_text_buffer_set_text(buf, text ? text : "", -1);
    gtk_stack_set_visible_child_name(GTK_STACK(sheet->stack), "text");
}

int sheet_open_svg(Sheet *sheet, const char *path, char *err, int err_len)
{
    GError *gerr = NULL;
    RsvgHandle *svg;

    svg = rsvg_handle_new_from_file(path, &gerr);
    if (!svg) {
        if (err && err_len > 0)
            snprintf(err, err_len, "%s", gerr ? gerr->message : "файл не открылся");
        if (gerr)
            g_error_free(gerr);
        return -1;
    }
    if (sheet->svg)
        g_object_unref(sheet->svg);
    sheet->svg = svg;
    sheet->view_w = 0;
    gtk_stack_set_visible_child_name(GTK_STACK(sheet->stack), "svg");
    sheet_redraw(sheet);
    return 0;
}
