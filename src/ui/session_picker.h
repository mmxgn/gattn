#pragma once
#include "../session.h"
#include <gtk/gtk.h>

typedef void (*SessionPickedFn)(const char *cmd, const char *dir, AgentKind agent,
                                const char *session_id, gpointer data);
void session_picker_show(GtkWidget *parent_win, SessionPickedFn picked, gpointer data,
                         const char *initial_dir);
void session_resume_show(GtkWidget *parent_win, SessionPickedFn picked, gpointer data,
                         const char *dir);
