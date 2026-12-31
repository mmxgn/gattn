#include "session_picker.h"
#include "../agents.h"
#include "../prefs_store.h"
#include "../recents.h"
#include <adwaita.h>
#include <gio/gio.h>
#include <string.h>

typedef enum {
    PICK_NEW_AGENT,
    PICK_NEW_DEFAULT,
    PICK_RESUME_LIST,
    PICK_RESUME_SESSION,
    PICK_OPEN_SHELL,
} PickKind;

typedef struct {
    AdwDialog      *dialog;
    GtkWindow      *parent_win;
    SessionPickedFn picked;
    gpointer        picked_data;
    PickKind        kind;
    AgentKind       agent;
    char            default_agent[16];
    char            custom_cmd[256];
    char            dir[512];
    char            session_id[160];
} ActionData;

static GtkWidget *make_action_row(const char *icon, const char *title, const char *subtitle,
                                  ActionData *ad);
static GtkWidget *make_listbox(void);
static void       on_row_activated(GtkListBox *lb, GtkListBoxRow *row, gpointer data);
static void       show_session_list(const char *dir, AgentKind filter, SessionPickedFn picked,
                                    gpointer picked_data, GtkWindow *parent_win);

static void
launch_with_dir(ActionData *ad, const char *dir, gboolean close_dialog)
{
    /* Copy everything before invoking the callback; the callback may trigger
       UI changes and the dialog could be destroyed once closed. */
    SessionPickedFn picked      = ad->picked;
    gpointer        picked_data = ad->picked_data;
    PickKind        kind        = ad->kind;
    AgentKind       agent       = ad->agent;
    char            sid[sizeof(ad->session_id)];
    g_strlcpy(sid, ad->session_id, sizeof(sid));
    AdwDialog *dlg = (close_dialog && ad->dialog) ? g_object_ref(ad->dialog) : NULL;

    char *cmd     = NULL;
    char *new_sid = NULL;
    if (kind == PICK_NEW_DEFAULT) {
        cmd = agent_default_new_cmd(ad->default_agent, ad->custom_cmd, &agent, &new_sid);
    } else if (kind == PICK_NEW_AGENT) {
        cmd = agent_new_cmd(agent, &new_sid);
    } else if (kind == PICK_RESUME_SESSION) {
        new_sid = g_strdup(sid);
        cmd     = agent_resume_cmd(agent, sid);
    } else if (kind == PICK_OPEN_SHELL) {
        agent = AGENT_NONE;
    }
    picked(cmd, dir && *dir ? dir : NULL, agent, new_sid, picked_data);
    g_free(cmd);
    g_free(new_sid);
    if (dlg) {
        adw_dialog_close(dlg);
        g_object_unref(dlg);
    }
}

static void
show_session_list(const char *dir, AgentKind filter, SessionPickedFn picked, gpointer picked_data,
                  GtkWindow *parent_win)
{
    GPtrArray *sessions = agent_list_sessions(dir, filter);
    guint      n        = sessions ? sessions->len : 0;

    /* Exactly one matching session: resume it directly. */
    if (n == 1) {
        AgentSession *s   = g_ptr_array_index(sessions, 0);
        char         *cmd = agent_resume_cmd(s->kind, s->id);
        picked(cmd, s->dir[0] ? s->dir : dir, s->kind, s->id, picked_data);
        g_free(cmd);
        agent_sessions_free(sessions);
        return;
    }

    const char *base = strrchr(dir, '/');
    const char *name = (base && base[1]) ? base + 1 : dir;
    char        title[160];
    if (filter == AGENT_NONE)
        g_snprintf(title, sizeof(title), "Resume session in %s", name);
    else
        g_snprintf(title, sizeof(title), "Resume %s session in %s", agent_display_name(filter),
                   name);

    AdwDialog *dialog = ADW_DIALOG(adw_dialog_new());
    adw_dialog_set_title(dialog, title);
    adw_dialog_set_content_width(dialog, 540);
    adw_dialog_set_content_height(dialog, 400);

    GtkWidget *toolbar = adw_toolbar_view_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), adw_header_bar_new());

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);

    GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_start(inner, 16);
    gtk_widget_set_margin_end(inner, 16);
    gtk_widget_set_margin_top(inner, 16);
    gtk_widget_set_margin_bottom(inner, 16);

    if (n == 0) {
        GtkWidget *lbl = gtk_label_new("No OpenCode or Pi sessions found in this directory.");
        gtk_widget_add_css_class(lbl, "dim-label");
        gtk_widget_set_margin_top(lbl, 20);
        gtk_box_append(GTK_BOX(inner), lbl);
    } else {
        GtkWidget *lb = make_listbox();
        for (guint i = 0; i < n; i++) {
            AgentSession *se = g_ptr_array_index(sessions, i);
            char          short_id[24];
            g_strlcpy(short_id, se->id, sizeof(short_id));
            if (strlen(short_id) > 12)
                short_id[12] = '\0';

            char sub[320];
            g_snprintf(sub, sizeof(sub), "%s · %s · %s", agent_display_name(se->kind), short_id,
                       se->mtime_str);

            ActionData *ad  = g_new0(ActionData, 1);
            ad->dialog      = dialog;
            ad->parent_win  = parent_win;
            ad->picked      = picked;
            ad->picked_data = picked_data;
            ad->kind        = PICK_RESUME_SESSION;
            ad->agent       = se->kind;
            g_strlcpy(ad->dir, se->dir[0] ? se->dir : dir, sizeof(ad->dir));
            g_strlcpy(ad->session_id, se->id, sizeof(ad->session_id));

            gtk_list_box_append(GTK_LIST_BOX(lb),
                                make_action_row("document-open-recent-symbolic",
                                                se->title && *se->title ? se->title : short_id, sub,
                                                ad));
        }
        g_signal_connect(lb, "row-activated", G_CALLBACK(on_row_activated), NULL);
        gtk_box_append(GTK_BOX(inner), lb);
    }
    agent_sessions_free(sessions);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), inner);
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), scroll);
    adw_dialog_set_child(dialog, toolbar);
    adw_dialog_present(dialog, GTK_WIDGET(parent_win));
}

static void
on_folder_chosen(GObject *src, GAsyncResult *res, gpointer data)
{
    ActionData *ad   = data;
    GFile      *file = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(src), res, NULL);
    if (file) {
        char *path = g_file_get_path(file);
        g_object_unref(file);
        if (path) {
            if (ad->kind == PICK_RESUME_LIST)
                show_session_list(path, ad->agent, ad->picked, ad->picked_data, ad->parent_win);
            else
                launch_with_dir(ad, path, FALSE);
            g_free(path);
        }
    }
    g_free(ad);
}

/* Close picker first (avoids modal conflict), then open file dialog. */
static void
open_folder_chooser(ActionData *ad_src)
{
    ActionData *ad = g_new(ActionData, 1);
    *ad            = *ad_src;

    AdwDialog *dialog = ad_src->dialog;
    ad->dialog        = NULL;
    if (dialog)
        adw_dialog_close(dialog);

    GtkFileDialog *fd = gtk_file_dialog_new();
    GFile         *home;
    if (ad->dir[0] && g_file_test(ad->dir, G_FILE_TEST_IS_DIR))
        home = g_file_new_for_path(ad->dir);
    else
        home = g_file_new_for_path(g_get_home_dir());
    gtk_file_dialog_set_title(fd, "Choose working directory");
    gtk_file_dialog_set_initial_folder(fd, home);
    g_object_unref(home);
    gtk_file_dialog_select_folder(fd, ad->parent_win, NULL, on_folder_chosen, ad);
    g_object_unref(fd);
}

/* Single handler for all action buttons — works because GtkButton::clicked is unconditional. */
static void
on_action_clicked(GtkButton *btn, gpointer data)
{
    (void)btn;
    ActionData *ad = data;

    if (ad->kind == PICK_RESUME_LIST) {
        if (ad->dir[0]) {
            /* Copy everything before closing the picker: closing may destroy
               this row/button and free `ad`. */
            char dir[sizeof(ad->dir)];
            g_strlcpy(dir, ad->dir, sizeof(dir));
            AgentKind       agent       = ad->agent;
            SessionPickedFn picked      = ad->picked;
            gpointer        picked_data = ad->picked_data;
            GtkWindow      *parent_win  = ad->parent_win;
            AdwDialog      *picker      = ad->dialog;
            if (picker)
                adw_dialog_close(picker);
            show_session_list(dir, agent, picked, picked_data, parent_win);
        } else {
            open_folder_chooser(ad);
        }
    } else if (ad->dir[0]) {
        launch_with_dir(ad, ad->dir, TRUE);
    } else {
        open_folder_chooser(ad);
    }
}

static gboolean
filter_row(GtkListBoxRow *row, gpointer data)
{
    const char *q = gtk_editable_get_text(GTK_EDITABLE(data));
    if (!q || !*q)
        return TRUE;

    const char *text = g_object_get_data(G_OBJECT(row), "search-text");
    if (!text)
        return TRUE;

    char    *qf    = g_utf8_casefold(q, -1);
    char    *tf    = g_utf8_casefold(text, -1);
    gboolean match = !!strstr(tf, qf);
    g_free(qf);
    g_free(tf);
    return match;
}

static GtkWidget *
make_section_label(const char *text)
{
    GtkWidget *lbl = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_widget_add_css_class(lbl, "heading");
    gtk_widget_set_margin_top(lbl, 12);
    gtk_widget_set_margin_bottom(lbl, 4);
    return lbl;
}

static GtkWidget *
make_listbox(void)
{
    GtkWidget *lb = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(lb), GTK_SELECTION_BROWSE);
    gtk_widget_add_css_class(lb, "boxed-list");
    return lb;
}

static void
on_row_activated(GtkListBox *lb, GtkListBoxRow *row, gpointer data)
{
    (void)lb;
    (void)data;
    GtkWidget *btn = g_object_get_data(G_OBJECT(row), "main-btn");
    if (btn)
        gtk_widget_activate(btn);
}

static gboolean
activate_first_visible(GtkListBox *lb)
{
    if (!lb)
        return FALSE;
    for (int i = 0;; i++) {
        GtkListBoxRow *row = gtk_list_box_get_row_at_index(lb, i);
        if (!row)
            return FALSE;
        if (gtk_widget_get_child_visible(GTK_WIDGET(row))) {
            GtkWidget *btn = g_object_get_data(G_OBJECT(row), "main-btn");
            if (btn) {
                gtk_widget_activate(btn);
                return TRUE;
            }
        }
    }
}

typedef struct {
    GtkListBox *lb1, *lb2;
} SearchCtx;

static void
on_search_activate(GtkSearchEntry *e, gpointer data)
{
    (void)e;
    SearchCtx *ctx = data;
    if (!activate_first_visible(ctx->lb1))
        activate_first_visible(ctx->lb2);
}

/* Build a flat button with icon + title + optional subtitle + chevron. */
static GtkWidget *
make_content_button(const char *icon, const char *title, const char *subtitle)
{
    GtkWidget *btn  = gtk_button_new();
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_set_hexpand(btn, TRUE);
    gtk_widget_set_margin_start(hbox, 6);
    gtk_widget_set_margin_end(hbox, 6);
    gtk_widget_set_margin_top(hbox, 8);
    gtk_widget_set_margin_bottom(hbox, 8);

    GtkWidget *img = gtk_image_new_from_icon_name(icon);
    gtk_image_set_pixel_size(GTK_IMAGE(img), 32);
    gtk_box_append(GTK_BOX(hbox), img);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(vbox, TRUE);
    gtk_widget_set_valign(vbox, GTK_ALIGN_CENTER);

    GtkWidget *title_lbl = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(title_lbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(title_lbl), PANGO_ELLIPSIZE_END);
    gtk_box_append(GTK_BOX(vbox), title_lbl);

    if (subtitle && *subtitle) {
        GtkWidget *sub = gtk_label_new(subtitle);
        gtk_label_set_xalign(GTK_LABEL(sub), 0.0f);
        gtk_widget_add_css_class(sub, "caption");
        gtk_widget_add_css_class(sub, "dim-label");
        gtk_box_append(GTK_BOX(vbox), sub);
    }
    gtk_box_append(GTK_BOX(hbox), vbox);

    GtkWidget *chevron = gtk_image_new_from_icon_name("go-next-symbolic");
    gtk_widget_add_css_class(chevron, "dim-label");
    gtk_box_append(GTK_BOX(hbox), chevron);

    gtk_button_set_child(GTK_BUTTON(btn), hbox);
    return btn;
}

/* Fixed action row: one flat button spanning the whole row. */
static GtkWidget *
make_action_row(const char *icon, const char *title, const char *subtitle, ActionData *ad)
{
    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);

    GtkWidget *btn = make_content_button(icon, title, subtitle);
    g_signal_connect_data(btn, "clicked", G_CALLBACK(on_action_clicked), ad, (GClosureNotify)g_free,
                          0);
    g_object_set_data(G_OBJECT(row), "main-btn", btn);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), btn);

    char search[768];
    g_snprintf(search, sizeof(search), "%s %s", title, subtitle ? subtitle : "");
    g_object_set_data_full(G_OBJECT(row), "search-text", g_strdup(search), g_free);
    return row;
}

/* Recent-dir row: main flat button (resume latest / new OpenCode) + provider buttons. */
static GtkWidget *
make_recent_row(const char *path, const ActionData *tmpl)
{
    const char *base = strrchr(path, '/');
    const char *name = (base && base[1]) ? base + 1 : path;

    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    GtkWidget *main_btn = make_content_button("folder-symbolic", name, path);

    ActionData *ad_main = g_new(ActionData, 1);
    *ad_main            = *tmpl;
    g_strlcpy(ad_main->dir, path, sizeof(ad_main->dir));
    GPtrArray *existing = agent_list_sessions(path, AGENT_NONE);
    if (existing && existing->len > 0) {
        AgentSession *se = g_ptr_array_index(existing, 0);
        ad_main->kind    = PICK_RESUME_SESSION;
        ad_main->agent   = se->kind;
        g_strlcpy(ad_main->session_id, se->id, sizeof(ad_main->session_id));
    } else {
        ad_main->kind  = PICK_NEW_DEFAULT;
        ad_main->agent = AGENT_NONE;
    }
    agent_sessions_free(existing);
    g_signal_connect_data(main_btn, "clicked", G_CALLBACK(on_action_clicked), ad_main,
                          (GClosureNotify)g_free, 0);
    g_object_set_data(G_OBJECT(row), "main-btn", main_btn);
    gtk_box_append(GTK_BOX(outer), main_btn);

    static const struct {
        const char *icon;
        const char *tip;
        PickKind    kind;
        AgentKind   agent;
    } btns[] = {
        { "starred-symbolic", "New OpenCode session", PICK_NEW_AGENT, AGENT_OPENCODE },
        { "system-run-symbolic", "New Pi session", PICK_NEW_AGENT, AGENT_PI },
        { "document-open-recent-symbolic", "Resume OpenCode session", PICK_RESUME_LIST,
          AGENT_OPENCODE },
        { "folder-download-symbolic", "Resume Pi session", PICK_RESUME_LIST, AGENT_PI },
        { "utilities-terminal-symbolic", "Open Shell", PICK_OPEN_SHELL, AGENT_NONE },
    };
    for (gsize i = 0; i < sizeof(btns) / sizeof(*btns); i++) {
        ActionData *ad = g_new(ActionData, 1);
        *ad            = *tmpl;
        ad->kind       = btns[i].kind;
        ad->agent      = btns[i].agent;
        g_strlcpy(ad->dir, path, sizeof(ad->dir));
        ad->session_id[0] = '\0';

        GtkWidget *btn = gtk_button_new_from_icon_name(btns[i].icon);
        gtk_widget_add_css_class(btn, "flat");
        gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(btn, btns[i].tip);
        g_signal_connect_data(btn, "clicked", G_CALLBACK(on_action_clicked), ad,
                              (GClosureNotify)g_free, 0);
        gtk_box_append(GTK_BOX(outer), btn);
    }

    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), outer);

    char search[1024];
    g_snprintf(search, sizeof(search), "%s %s", name, path);
    g_object_set_data_full(G_OBJECT(row), "search-text", g_strdup(search), g_free);
    return row;
}

static void
append_picker_row(GtkWidget *lb, const ActionData *tmpl, const char *icon, const char *title,
                  const char *subtitle, PickKind kind, AgentKind agent, const char *inherit_dir)
{
    ActionData *ad    = g_new(ActionData, 1);
    *ad               = *tmpl;
    ad->kind          = kind;
    ad->agent         = agent;
    ad->dir[0]        = '\0';
    ad->session_id[0] = '\0';
    if (inherit_dir && *inherit_dir)
        g_strlcpy(ad->dir, inherit_dir, sizeof(ad->dir));
    gtk_list_box_append(GTK_LIST_BOX(lb), make_action_row(icon, title, subtitle, ad));
}

void
session_picker_show(GtkWidget *parent_win, SessionPickedFn picked, gpointer data,
                    const char *initial_dir)
{
    AdwDialog *dialog = ADW_DIALOG(adw_dialog_new());
    adw_dialog_set_title(dialog, "New Session");
    adw_dialog_set_content_width(dialog, 540);
    adw_dialog_set_content_height(dialog, 520);

    GattnPrefs prefs = prefs_load();
    ActionData tmpl  = {
         .dialog      = dialog,
         .parent_win  = GTK_WINDOW(parent_win),
         .picked      = picked,
         .picked_data = data,
    };
    tmpl.dir[0]        = '\0';
    tmpl.session_id[0] = '\0';
    g_strlcpy(tmpl.default_agent,
              (strcmp(prefs.default_agent, "pi") == 0 || strcmp(prefs.default_agent, "custom") == 0)
                  ? prefs.default_agent
                  : "opencode",
              sizeof(tmpl.default_agent));
    g_strlcpy(tmpl.custom_cmd, prefs.custom_agent_cmd, sizeof(tmpl.custom_cmd));
    const char *effective_default
        = (strcmp(tmpl.default_agent, "custom") == 0 && !tmpl.custom_cmd[0]) ? "opencode"
                                                                             : tmpl.default_agent;

    GtkWidget *toolbar = adw_toolbar_view_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), adw_header_bar_new());

    GtkWidget *page   = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *search = gtk_search_entry_new();
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search), "Search…");
    gtk_widget_set_margin_start(search, 16);
    gtk_widget_set_margin_end(search, 16);
    gtk_widget_set_margin_top(search, 10);
    gtk_widget_set_margin_bottom(search, 6);
    gtk_box_append(GTK_BOX(page), search);

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);

    GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_start(inner, 16);
    gtk_widget_set_margin_end(inner, 16);
    gtk_widget_set_margin_bottom(inner, 16);

    char **recents = recents_list();

    gtk_box_append(GTK_BOX(inner), make_section_label("Open"));
    GtkWidget *action_lb = make_listbox();

    /* Default new-session action driven by the preference. New sessions from
       this picker open in the current workspace directory when one exists. */
    if (strcmp(effective_default, "pi") == 0) {
        append_picker_row(action_lb, &tmpl, "system-run-symbolic", "New Pi session",
                          "Start a fresh Pi session", PICK_NEW_DEFAULT, AGENT_PI, initial_dir);
    } else if (strcmp(effective_default, "custom") == 0) {
        char subtitle[300];
        g_snprintf(subtitle, sizeof(subtitle), "Custom: %s", tmpl.custom_cmd);
        append_picker_row(action_lb, &tmpl, "application-x-executable-symbolic",
                          "New custom session", subtitle, PICK_NEW_DEFAULT, AGENT_CUSTOM,
                          initial_dir);
    } else {
        append_picker_row(action_lb, &tmpl, "starred-symbolic", "New OpenCode session",
                          "Start a fresh OpenCode session", PICK_NEW_DEFAULT, AGENT_OPENCODE,
                          initial_dir);
    }
    if (strcmp(effective_default, "opencode") != 0)
        append_picker_row(action_lb, &tmpl, "starred-symbolic", "New OpenCode session",
                          "Start a fresh OpenCode session", PICK_NEW_AGENT, AGENT_OPENCODE,
                          initial_dir);
    if (strcmp(effective_default, "pi") != 0)
        append_picker_row(action_lb, &tmpl, "system-run-symbolic", "New Pi session",
                          "Start a fresh Pi session", PICK_NEW_AGENT, AGENT_PI, initial_dir);

    append_picker_row(action_lb, &tmpl, "document-open-recent-symbolic", "Resume OpenCode session",
                      "Continue a saved OpenCode conversation", PICK_RESUME_LIST, AGENT_OPENCODE,
                      NULL);
    append_picker_row(action_lb, &tmpl, "folder-download-symbolic", "Resume Pi session",
                      "Continue a saved Pi conversation", PICK_RESUME_LIST, AGENT_PI, NULL);
    append_picker_row(action_lb, &tmpl, "utilities-terminal-symbolic", "Open Shell",
                      "Open a terminal shell", PICK_OPEN_SHELL, AGENT_NONE, initial_dir);
    gtk_list_box_set_filter_func(GTK_LIST_BOX(action_lb), filter_row, search, NULL);
    g_signal_connect_swapped(search, "search-changed", G_CALLBACK(gtk_list_box_invalidate_filter),
                             action_lb);
    g_signal_connect(action_lb, "row-activated", G_CALLBACK(on_row_activated), NULL);
    gtk_box_append(GTK_BOX(inner), action_lb);

    SearchCtx *sctx = g_new0(SearchCtx, 1);
    sctx->lb1       = GTK_LIST_BOX(action_lb);

    if (recents && recents[0]) {
        gtk_box_append(GTK_BOX(inner), make_section_label("Recent Directories"));
        GtkWidget *recent_lb = make_listbox();
        for (int i = 0; recents[i]; i++)
            gtk_list_box_append(GTK_LIST_BOX(recent_lb), make_recent_row(recents[i], &tmpl));
        gtk_list_box_set_filter_func(GTK_LIST_BOX(recent_lb), filter_row, search, NULL);
        g_signal_connect_swapped(search, "search-changed",
                                 G_CALLBACK(gtk_list_box_invalidate_filter), recent_lb);
        g_signal_connect(recent_lb, "row-activated", G_CALLBACK(on_row_activated), NULL);
        gtk_box_append(GTK_BOX(inner), recent_lb);
        sctx->lb2 = GTK_LIST_BOX(recent_lb);
    }
    g_strfreev(recents);
    g_signal_connect_data(search, "activate", G_CALLBACK(on_search_activate), sctx,
                          (GClosureNotify)g_free, 0);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), inner);
    gtk_box_append(GTK_BOX(page), scroll);
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), page);
    adw_dialog_set_child(dialog, toolbar);
    adw_dialog_present(dialog, parent_win);
}

void
session_resume_show(GtkWidget *parent_win, SessionPickedFn picked, gpointer data, const char *dir)
{
    show_session_list(dir, AGENT_NONE, picked, data, GTK_WINDOW(parent_win));
}
