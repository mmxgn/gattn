#include "state_detector.h"
#include "agents.h"
#include "ui/sidebar.h"
#include <glib/gfileutils.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vte/vte.h>

static void
set_authoritative_state(Session *s, SessionState st)
{
    s->last_authoritative_state_us = g_get_monotonic_time();
    if (s->idle_timer_id) {
        g_source_remove(s->idle_timer_id);
        s->idle_timer_id = 0;
    }
    session_set_state(s, st);
}

/* Hook file path: set per session and exposed as GATTN_STATE_FILE to the child.
   An external hook/plugin can write working / needs_input / blocked / idle / done. */
static void
hook_path(Session *s, char *buf, gsize len)
{
    if (s->state_path[0]) {
        g_strlcpy(buf, s->state_path, len);
        return;
    }
    g_snprintf(buf, len, "%s/gattn/%d.state", g_get_user_runtime_dir(), s->pid);
}

static gboolean
poll_hook_file(gpointer data)
{
    Session *s = data;

    char path[512];
    hook_path(s, path, sizeof(path));

    FILE *f = fopen(path, "r");
    if (!f)
        return G_SOURCE_CONTINUE;

    char state[32] = { 0 };
    if (fgets(state, sizeof(state), f))
        state[strcspn(state, "\r\n")] = '\0';
    fclose(f);

    if (!strcmp(state, "working") || !strcmp(state, "compacting")) {
        s->hook_state_active = TRUE;
        set_authoritative_state(s, SESSION_WORKING);
    } else if (!strcmp(state, "needs_input")) {
        s->hook_state_active = TRUE;
        set_authoritative_state(s, SESSION_NEEDS_INPUT);
    } else if (!strcmp(state, "blocked")) {
        s->hook_state_active = TRUE;
        set_authoritative_state(s, SESSION_BLOCKED);
    } else if (!strcmp(state, "idle")) {
        s->hook_state_active = TRUE;
        set_authoritative_state(s, SESSION_IDLE);
    } else if (!strcmp(state, "done")) {
        s->hook_state_active = TRUE;
        set_authoritative_state(s, SESSION_DONE);
    }

    return G_SOURCE_CONTINUE;
}

static gboolean
on_silence(gpointer data)
{
    Session *s       = data;
    s->idle_timer_id = 0;
    if (g_get_monotonic_time() - s->last_authoritative_state_us < 5 * G_USEC_PER_SEC)
        return G_SOURCE_REMOVE;
    if (s->agent != AGENT_NONE && s->last_authoritative_state_us > 0)
        return G_SOURCE_REMOVE;
    session_set_state(s, SESSION_NEEDS_INPUT);
    return G_SOURCE_REMOVE;
}

static void
on_user_input(VteTerminal *term, const char *text, guint len, gpointer data)
{
    (void)term;
    Session *s = data;
    for (guint i = 0; i < len; i++) {
        if (text[i] == '\r' || text[i] == '\n')
            return; /* Enter: don't suppress — the agent is about to start working */
    }
    s->last_user_input_us = g_get_monotonic_time();
}

static void
on_contents_changed(VteTerminal *term, gpointer data)
{
    (void)term;
    Session *s = data;
    /* Ignore echoes of user keystrokes (within 500 ms of a non-Enter commit) */
    if (g_get_monotonic_time() - s->last_user_input_us < 500000)
        return;
    /* Hook/provider state is authoritative; only use terminal activity as a
       fallback when no fresh authoritative state is available. */
    if (s->last_authoritative_state_us > 0
        && g_get_monotonic_time() - s->last_authoritative_state_us < 5 * G_USEC_PER_SEC)
        return;
    session_set_state(s, SESSION_WORKING);
    if (s->idle_timer_id)
        g_source_remove(s->idle_timer_id);
    s->idle_timer_id = g_timeout_add_seconds(2, on_silence, s);
}

static char *
branch_from_head_file(const char *head_path)
{
    char *content = NULL;
    if (!g_file_get_contents(head_path, &content, NULL, NULL))
        return NULL;
    char       *branch = NULL;
    const char *prefix = "ref: refs/heads/";
    if (g_str_has_prefix(content, prefix)) {
        char *nl = strchr(content + strlen(prefix), '\n');
        if (nl)
            *nl = '\0';
        branch = g_strdup(content + strlen(prefix));
    }
    g_free(content);
    return branch;
}

/* Read branch name from .git/HEAD (or a worktree's gitdir file) by walking up
   from dir. Returns g_malloc'd string (caller frees) or NULL if not in a repo
   or HEAD is detached. */
static char *
git_branch_for(const char *cwd)
{
    char dir[512];
    g_strlcpy(dir, cwd, sizeof(dir));
    for (;;) {
        char    *dotgit     = g_build_filename(dir, ".git", NULL);
        char    *branch     = NULL;
        gboolean found_repo = FALSE;
        if (g_file_test(dotgit, G_FILE_TEST_IS_DIR)) {
            found_repo = TRUE;
            char *head = g_build_filename(dotgit, "HEAD", NULL);
            branch     = branch_from_head_file(head);
            g_free(head);
        } else if (g_file_test(dotgit, G_FILE_TEST_IS_REGULAR)) {
            found_repo    = TRUE;
            char *content = NULL;
            if (g_file_get_contents(dotgit, &content, NULL, NULL)) {
                const char *gitdir_prefix = "gitdir:";
                if (g_str_has_prefix(content, gitdir_prefix)) {
                    char *gitdir = g_strdup(content + strlen(gitdir_prefix));
                    g_strstrip(gitdir);
                    char *resolved;
                    if (g_path_is_absolute(gitdir))
                        resolved = g_strdup(gitdir);
                    else
                        resolved = g_build_filename(dir, gitdir, NULL);
                    char *head = g_build_filename(resolved, "HEAD", NULL);
                    branch     = branch_from_head_file(head);
                    g_free(head);
                    g_free(resolved);
                    g_free(gitdir);
                }
                g_free(content);
            }
        }
        g_free(dotgit);
        if (found_repo)
            return branch;
        char *slash = strrchr(dir, '/');
        if (!slash || slash == dir)
            break;
        *slash = '\0';
    }
    return NULL;
}

/* Cache the branch name on the session and mirror it to the sidebar label.
   Visibility (empty branch + compact level) is applied by the sidebar. */
static void
refresh_branch(Session *s)
{
    char       *branch = git_branch_for(s->cwd);
    const char *b      = branch ? branch : "";
    if (strcmp(b, s->branch) != 0) {
        g_strlcpy(s->branch, b, sizeof(s->branch));
        if (s->branch_label)
            gtk_label_set_text(GTK_LABEL(s->branch_label), s->branch);
        sidebar_refresh_branch(s);
        session_refresh_a11y(s);
    }
    g_free(branch);
}

static gboolean
poll_cwd(gpointer data)
{
    Session *s = data;
    if (s->pid == 0)
        return G_SOURCE_CONTINUE;

    char  path[64];
    char *link = NULL;

    /* For agent sessions, prefer the cwd of the most recently spawned child
       process (e.g. a tool shell). The TUI process itself may stay in its
       launch directory even while working in another directory/worktree.
       Plain shells should always follow their own /proc/<pid>/cwd. */
    if (s->parent_id == 0 && s->agent != AGENT_NONE) {
        for (int i = s->seen_child_count - 1; i >= 0 && !link; i--) {
            g_snprintf(path, sizeof(path), "/proc/%d/cwd", s->seen_child_pids[i]);
            link = g_file_read_link(path, NULL);
        }
    }
    if (!link) {
        g_snprintf(path, sizeof(path), "/proc/%d/cwd", s->pid);
        link = g_file_read_link(path, NULL);
    }
    if (!link)
        return G_SOURCE_CONTINUE;

    if (strcmp(link, s->cwd) != 0) {
        char previous[sizeof(s->cwd)];
        g_strlcpy(previous, s->cwd, sizeof(previous));
        g_strlcpy(s->cwd, link, sizeof(s->cwd));
        if (s->cwd_label) {
            const char *base = strrchr(s->cwd, '/');
            gtk_label_set_text(GTK_LABEL(s->cwd_label), (base && base[1]) ? base + 1 : s->cwd);
        }
        session_refresh_a11y(s);
        if (strcmp(previous, s->cwd) != 0 && s->on_meta_changed)
            s->on_meta_changed(s, s->on_meta_changed_data);
    }
    g_free(link);

    refresh_branch(s);
    return G_SOURCE_CONTINUE;
}

static gboolean
poll_proc_state(gpointer data)
{
    Session *s = data;
    if (s->pid == 0)
        return G_SOURCE_CONTINUE;

    char path[64];
    g_snprintf(path, sizeof(path), "/proc/%d/stat", s->pid);
    char *statbuf = NULL;
    if (!g_file_get_contents(path, &statbuf, NULL, NULL)) {
        session_set_state(s, SESSION_DONE);
        return G_SOURCE_CONTINUE;
    }
    /* comm is parenthesised and may itself contain spaces or ')'; the state
       character follows the final ')'. */
    char *rp = strrchr(statbuf, ')');
    if (!rp || !rp[1]) {
        g_free(statbuf);
        return G_SOURCE_CONTINUE;
    }
    char *p = rp + 1;
    while (*p == ' ')
        p++;
    char state = *p;
    g_free(statbuf);

    if (state == 'R') {
        session_set_state(s, SESSION_WORKING);
    } else if (state == 'Z') {
        session_set_state(s, SESSION_DONE);
    } else {
        /* distinguish "blocked on stdin read" (permission prompt) from other sleeps */
        char spath[64];
        g_snprintf(spath, sizeof(spath), "/proc/%d/syscall", s->pid);
        char        *sc   = NULL;
        SessionState next = SESSION_NEEDS_INPUT;
        if (g_file_get_contents(spath, &sc, NULL, NULL) && sc) {
            long nr = -1, fd = -1;
            if (sscanf(sc, "%ld %lx", &nr, &fd) == 2 && nr == __NR_read && fd == 0)
                next = SESSION_BLOCKED;
            g_free(sc);
        }
        session_set_state(s, next);
    }

    return G_SOURCE_CONTINUE;
}

static gboolean
poll_children(gpointer data)
{
    Session *s = data;
    if (s->pid == 0)
        return G_SOURCE_CONTINUE;

    /* collect current child PIDs from /proc/<pid>/task/<tid>/children */
    int  cur[32], cur_count = 0;
    char task_dir[64];
    g_snprintf(task_dir, sizeof(task_dir), "/proc/%d/task", s->pid);

    GDir *dir = g_dir_open(task_dir, 0, NULL);
    if (dir) {
        const char *tid;
        while ((tid = g_dir_read_name(dir)) != NULL) {
            char path[128];
            g_snprintf(path, sizeof(path), "%s/%s/children", task_dir, tid);
            char *buf = NULL;
            if (!g_file_get_contents(path, &buf, NULL, NULL))
                continue;
            char *p = buf;
            while (*p && cur_count < 32) {
                char *end;
                long  pid = strtol(p, &end, 10);
                if (end == p)
                    break;
                if (pid > 0)
                    cur[cur_count++] = (int)pid;
                p = end;
                while (*p == ' ' || *p == '\n')
                    p++;
            }
            g_free(buf);
        }
        g_dir_close(dir);
    }

    /* new children: in cur but not in seen */
    if (s->on_child_spawned) {
        for (int i = 0; i < cur_count; i++) {
            gboolean known = FALSE;
            for (int j = 0; j < s->seen_child_count; j++)
                if (s->seen_child_pids[j] == cur[i]) {
                    known = TRUE;
                    break;
                }
            if (!known)
                s->on_child_spawned(cur[i], s->id, s->on_child_spawned_data);
        }
    }

    /* gone children: in seen but not in cur */
    if (s->on_child_exited) {
        for (int j = 0; j < s->seen_child_count; j++) {
            gboolean still_here = FALSE;
            for (int i = 0; i < cur_count; i++)
                if (cur[i] == s->seen_child_pids[j]) {
                    still_here = TRUE;
                    break;
                }
            if (!still_here)
                s->on_child_exited(s->seen_child_pids[j], s->id, s->on_child_exited_data);
        }
    }

    /* update seen */
    s->seen_child_count = cur_count;
    memcpy(s->seen_child_pids, cur, (size_t)cur_count * sizeof(int));

    return G_SOURCE_CONTINUE;
}

static gboolean
poll_agent_state(gpointer data)
{
    Session *s = data;
    if (!agent_is_agent(s->agent))
        return G_SOURCE_REMOVE;
    if (s->pid == 0)
        return G_SOURCE_CONTINUE;
    SessionState st;
    if (agent_poll_state(s, &st)) {
        if (!s->hook_state_active)
            set_authoritative_state(s, st);
    }
    return G_SOURCE_CONTINUE;
}

void
state_detector_start_cwd(Session *s)
{
    if (!s->cwd_timer_id)
        s->cwd_timer_id = g_timeout_add_seconds(3, poll_cwd, s);
}

void
state_detector_start_child(Session *s)
{
    s->poll_id = g_timeout_add_seconds(1, poll_proc_state, s);
    if (!s->cwd_timer_id)
        s->cwd_timer_id = g_timeout_add_seconds(3, poll_cwd, s);
}

void
state_detector_start(Session *s)
{
    char dir[512];
    g_snprintf(dir, sizeof(dir), "%s/gattn", g_get_user_runtime_dir());
    g_mkdir_with_parents(dir, 0700);

    g_signal_connect(s->terminal, "commit", G_CALLBACK(on_user_input), s);
    g_signal_connect(s->terminal, "contents-changed", G_CALLBACK(on_contents_changed), s);
    s->poll_id       = g_timeout_add_seconds(1, poll_hook_file, s);
    s->cwd_timer_id  = g_timeout_add_seconds(3, poll_cwd, s);
    s->child_poll_id = g_timeout_add_seconds(2, poll_children, s);
    if (agent_is_agent(s->agent))
        s->agent_poll_id = g_timeout_add_seconds(2, poll_agent_state, s);
}

void
state_detector_stop(Session *s)
{
    if (s->poll_id) {
        g_source_remove(s->poll_id);
        s->poll_id = 0;
    }
    if (s->agent_poll_id) {
        g_source_remove(s->agent_poll_id);
        s->agent_poll_id = 0;
    }
    if (s->idle_timer_id) {
        g_source_remove(s->idle_timer_id);
        s->idle_timer_id = 0;
    }
    if (s->cwd_timer_id) {
        g_source_remove(s->cwd_timer_id);
        s->cwd_timer_id = 0;
    }
    if (s->child_poll_id) {
        g_source_remove(s->child_poll_id);
        s->child_poll_id = 0;
    }
    if (s->state_path[0])
        unlink(s->state_path);
}
