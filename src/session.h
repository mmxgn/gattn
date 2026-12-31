#pragma once
#include <gtk/gtk.h>

typedef enum {
    SESSION_IDLE,
    SESSION_WORKING,
    SESSION_NEEDS_INPUT,
    SESSION_BLOCKED, /* blocked on a question needing user decision */
    SESSION_DONE,
} SessionState;

typedef enum {
    AGENT_NONE = 0, /* plain shell / subprocess */
    AGENT_OPENCODE,
    AGENT_PI,
    AGENT_CUSTOM,
} AgentKind;

typedef struct Session Session;
typedef void (*SessionStateChangedFn)(Session *s, gpointer data);
typedef void (*SessionChildSpawnedFn)(int child_pid, int parent_id, gpointer data);
typedef void (*SessionMetaChangedFn)(Session *s, gpointer data);

struct Session {
    int          id;
    int          parent_id; /* 0 = top-level */
    gboolean     is_robot;  /* child of an agent session */
    AgentKind    agent;
    char         session_id[160]; /* provider session id (OpenCode/Pi) */
    char         state_path[512]; /* per-session hook state file */
    char         name[128];
    char         cmd[256];
    char         cwd[512];
    char         launch_dir[512]; /* directory the provider session was created in */
    char         branch[64];      /* current git branch of cwd; empty if not in a repo */
    SessionState state;
    GtkWidget   *terminal;     /* VteTerminal */
    GtkWidget   *dot;          /* sidebar state dot */
    GtkWidget   *grid_frame;   /* grid-view tile frame, NULL when not in grid */
    GtkWidget   *name_label;   /* sidebar name label */
    GtkWidget   *cwd_label;    /* sidebar cwd label */
    GtkWidget   *branch_label; /* sidebar branch label (right of name, dim) */
    GtkWidget   *branch_sep;   /* the middle-dot separator; hidden when branch is empty */
    int          pid;
    guint        poll_id;
    guint        agent_poll_id;
    guint        idle_timer_id;
    guint        cwd_timer_id;
    guint        child_poll_id;
    gint64       last_user_input_us;          /* suppress contents-changed while user types */
    gint64       last_authoritative_state_us; /* hook/provider update timestamp */
    gint64       spawned_at_ms;               /* wall-clock spawn time (OpenCode discovery) */
    gboolean     user_renamed;                /* TRUE once user explicitly renames */
    gboolean     hook_state_active;           /* a hook state file has provided state */
    gboolean     is_fork;                     /* TRUE for sessions created via the Fork button */
    int          fork_parent_id; /* id of the session this was forked from; 0 if not a fork */
    char         fork_parent_session_id[160]; /* provider session id of fork parent */
    char         fork_parent_dir[512];        /* parent's cwd when forked */
    int          seen_child_pids[32];
    int          seen_child_count;
    SessionStateChangedFn on_state_changed;
    gpointer              on_state_changed_data;
    SessionChildSpawnedFn on_child_spawned;
    gpointer              on_child_spawned_data;
    SessionChildSpawnedFn on_child_exited;
    gpointer              on_child_exited_data;
    SessionMetaChangedFn  on_meta_changed;
    gpointer              on_meta_changed_data;
};

/* ponytail: heap-allocated slots with stable pointers.
   Shifting the array on destroy invalidated Session* held by widget/data callbacks. */
typedef struct {
    struct Session *items[32];
    int             count;   /* high-water mark of used slots; may contain NULL holes */
    int             next_id; /* monotonic id counter */
} SessionList;

void     session_list_init(SessionList *list);
void     session_set_grid_frame(Session *s, GtkWidget *frame); /* NULL to clear */
Session *session_create(SessionList *list, const char *name);
void     session_destroy(SessionList *list, int id);
void     session_set_state(Session *s, SessionState state);
void     session_spawn(Session *s, const char *cmd, const char *working_dir);
void     session_refresh_a11y(Session *s);
