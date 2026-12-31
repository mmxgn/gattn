#pragma once
#include "session.h"

typedef struct {
    char     cmd[256];
    char     dir[512];
    char     name[128];
    char     agent[16];
    char     session_id[160];
    gboolean is_fork;
    char     fork_parent_session_id[160];
    char     fork_parent_dir[512];
} SavedSession;

int  sessions_load(SavedSession *out, int max);
void sessions_save(SessionList *list);
