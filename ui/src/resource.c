#include "resource.h"

#include <string.h>

enum {
    RESOURCE_NAME = 0,
    RESOURCE_URI,
    RESOURCE_MIME,
    RESOURCE_COLUMNS
};

struct Resource {
    GtkTreeStore *store;
    GtkWidget *view;
    GtkWidget *scroll;
    void (*pick)(const char *uri, gpointer user);
    gpointer pick_user;
};

static void resource_row(GtkTreeView *view, GtkTreePath *path, GtkTreeViewColumn *col, gpointer user)
{
    Resource *res = user;
    GtkTreeIter iter;
    char *uri = NULL;

    (void)view;
    (void)col;
    if (!gtk_tree_model_get_iter(GTK_TREE_MODEL(res->store), &iter, path))
        return;
    gtk_tree_model_get(GTK_TREE_MODEL(res->store), &iter, RESOURCE_URI, &uri, -1);
    if (res->pick && uri)
        res->pick(uri, res->pick_user);
    g_free(uri);
}

static gboolean resource_find(GtkTreeModel *model, GtkTreeIter *parent, const char *uri, GtkTreeIter *out)
{
    GtkTreeIter iter;
    gboolean ok;

    ok = parent
        ? gtk_tree_model_iter_children(model, &iter, parent)
        : gtk_tree_model_get_iter_first(model, &iter);
    while (ok) {
        char *have = NULL;

        gtk_tree_model_get(model, &iter, RESOURCE_URI, &have, -1);
        if (have && strcmp(have, uri) == 0) {
            g_free(have);
            *out = iter;
            return TRUE;
        }
        g_free(have);
        ok = gtk_tree_model_iter_next(model, &iter);
    }
    return FALSE;
}

static void resource_folder(GtkTreeStore *store, GtkTreeIter *parent, GtkTreeIter *out,
    const char *name, size_t namelen, const char *uri)
{
    GtkTreeModel *model = GTK_TREE_MODEL(store);
    char *shown;

    if (resource_find(model, parent, uri, out))
        return;
    shown = g_strndup(name, namelen);
    gtk_tree_store_append(store, out, parent);
    gtk_tree_store_set(store, out,
        RESOURCE_NAME, shown,
        RESOURCE_URI, uri,
        RESOURCE_MIME, "",
        -1);
    g_free(shown);
}

static void resource_reveal(Resource *res, GtkTreeIter *iter)
{
    GtkTreePath *path = gtk_tree_model_get_path(GTK_TREE_MODEL(res->store), iter);

    gtk_tree_view_expand_to_path(GTK_TREE_VIEW(res->view), path);
    gtk_tree_path_free(path);
}

Resource *resource_new(void)
{
    Resource *res = g_new0(Resource, 1);
    GtkWidget *view;
    GtkWidget *scroll;
    GtkCellRenderer *cell;

    res->store = gtk_tree_store_new(RESOURCE_COLUMNS, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(res->store));
    g_object_unref(res->store);
    cell = gtk_cell_renderer_text_new();
    gtk_tree_view_append_column(GTK_TREE_VIEW(view),
        gtk_tree_view_column_new_with_attributes("имя", cell, "text", RESOURCE_NAME, NULL));
    gtk_tree_view_append_column(GTK_TREE_VIEW(view),
        gtk_tree_view_column_new_with_attributes("uri", gtk_cell_renderer_text_new(), "text", RESOURCE_URI, NULL));
    gtk_tree_view_append_column(GTK_TREE_VIEW(view),
        gtk_tree_view_column_new_with_attributes("mimeType", gtk_cell_renderer_text_new(), "text", RESOURCE_MIME, NULL));
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(view), TRUE);
    gtk_tree_view_column_set_resizable(gtk_tree_view_get_column(GTK_TREE_VIEW(view), RESOURCE_NAME), TRUE);
    gtk_tree_view_column_set_resizable(gtk_tree_view_get_column(GTK_TREE_VIEW(view), RESOURCE_URI), TRUE);
    res->view = view;

    scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
        GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    res->scroll = scroll;
    return res;
}

GtkWidget *resource_widget(Resource *res)
{
    return res->scroll;
}

void resource_on_pick(Resource *res, void (*fn)(const char *uri, gpointer user), gpointer user)
{
    if (!res)
        return;
    res->pick = fn;
    res->pick_user = user;
    g_signal_connect(res->view, "row-activated", G_CALLBACK(resource_row), res);
}

void resource_clear(Resource *res)
{
    if (res)
        gtk_tree_store_clear(res->store);
}

void resource_add(Resource *res, const char *name, const char *uri, const char *mime)
{
    const char *path;
    const char *scheme;
    const char *seg;
    char prefix[1024];
    size_t head;
    GtkTreeIter nodes[2];
    int side = 0;
    GtkTreeIter *parent = NULL;
    GtkTreeIter leaf;

    if (!res || !uri || !*uri)
        return;
    if (!name)
        name = "";
    if (!mime)
        mime = "";

    scheme = strstr(uri, "://");
    if (scheme) {
        head = (size_t)(scheme - uri) + 3;
        if (head >= sizeof prefix)
            return;
        memcpy(prefix, uri, head);
        prefix[head] = 0;
        path = scheme + 3;
    } else {
        prefix[0] = 0;
        path = uri;
    }

    seg = path;
    while (*seg) {
        const char *slash = strchr(seg, '/');
        size_t seglen = slash ? (size_t)(slash - seg) : strlen(seg);
        size_t used;
        int last = slash == NULL || slash[1] == 0;

        if (seglen == 0) {
            seg = slash ? slash + 1 : seg + strlen(seg);
            continue;
        }
        used = strlen(prefix);
        if (used && prefix[used - 1] != '/' && prefix[used - 1] != ':') {
            if (used + 1 >= sizeof prefix)
                return;
            prefix[used++] = '/';
            prefix[used] = 0;
        }
        if (used + seglen >= sizeof prefix)
            return;
        memcpy(prefix + used, seg, seglen);
        prefix[used + seglen] = 0;

        if (!last) {
            resource_folder(res->store, parent, &nodes[side], seg, seglen, prefix);
            parent = &nodes[side];
            side ^= 1;
            if (used + seglen + 1 < sizeof prefix) {
                prefix[used + seglen] = '/';
                prefix[used + seglen + 1] = 0;
            }
            seg = slash + 1;
            continue;
        }

        if (resource_find(GTK_TREE_MODEL(res->store), parent, uri, &leaf)) {
            gtk_tree_store_set(res->store, &leaf,
                RESOURCE_NAME, *name ? name : prefix + used,
                RESOURCE_URI, uri,
                RESOURCE_MIME, mime,
                -1);
        } else {
            const char *shown = *name ? name : prefix + used;
            gtk_tree_store_append(res->store, &leaf, parent);
            gtk_tree_store_set(res->store, &leaf,
                RESOURCE_NAME, shown,
                RESOURCE_URI, uri,
                RESOURCE_MIME, mime,
                -1);
        }
        resource_reveal(res, &leaf);
        return;
    }
}
