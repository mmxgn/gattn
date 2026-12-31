#include "agents.h"
#include "jsonlite.h"
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char *
run_capture(const char *cwd, const char *const *args, int *exit_status)
{
    char   *out = NULL;
    int     st  = -1;
    GError *err = NULL;
    if (!g_spawn_sync(cwd, (char **)args, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, &out, NULL, &st, &err)) {
        g_clear_error(&err);
        if (exit_status)
            *exit_status = -1;
        return NULL;
    }
    if (exit_status)
        *exit_status = st;
    return out;
}

static gboolean
paths_equal(const char *a, const char *b)
{
    if (!a || !b)
        return FALSE;
    while (*a == '/' && a[1] == '/')
        a++;
    while (*b == '/' && b[1] == '/')
        b++;
    char *ca = g_strdup(a);
    char *cb = g_strdup(b);
    for (char *p = ca + strlen(ca); p > ca && p[-1] == '/'; p--)
        p[-1] = '\0';
    for (char *p = cb + strlen(cb); p > cb && p[-1] == '/'; p--)
        p[-1] = '\0';
    gboolean eq = strcmp(ca, cb) == 0;
    g_free(ca);
    g_free(cb);
    return eq;
}

static char *
clean_title(const char *raw)
{
    if (!raw)
        return NULL;
    char *s = g_strdup(raw);
    g_strstrip(s);
    GString *out   = g_string_new(NULL);
    gboolean space = FALSE;
    for (const char *p = s; *p; p++) {
        if (g_ascii_isspace(*p)) {
            space = TRUE;
            continue;
        }
        if (space && out->len)
            g_string_append_c(out, ' ');
        space = FALSE;
        g_string_append_c(out, *p);
    }
    g_free(s);
    char *res = g_string_free(out, FALSE);
    if (!*res) {
        g_free(res);
        return NULL;
    }
    if (g_utf8_strlen(res, -1) > 90) {
        char *end   = g_utf8_offset_to_pointer(res, 90);
        *end        = '\0';
        char *trunc = g_strdup_printf("%s…", res);
        g_free(res);
        res = trunc;
    }
    return res;
}

static char *
content_to_title(const JsonValue *content)
{
    if (!content)
        return NULL;
    if (json_type(content) == JSON_STRING)
        return clean_title(json_string(content));
    if (json_type(content) != JSON_ARRAY)
        return NULL;
    GString *s = g_string_new(NULL);
    guint    n = json_array_len(content);
    for (guint i = 0; i < n; i++) {
        JsonValue *block = json_array_get(content, i);
        if (json_type(block) != JSON_OBJECT)
            continue;
        const char *type = json_string(json_object_get(block, "type"));
        if (!type || strcmp(type, "text") != 0)
            continue;
        const char *text = json_string(json_object_get(block, "text"));
        if (!text)
            continue;
        if (s->len)
            g_string_append_c(s, ' ');
        g_string_append(s, text);
    }
    if (!s->len) {
        g_string_free(s, TRUE);
        return NULL;
    }
    char *res = clean_title(s->str);
    g_string_free(s, TRUE);
    return res;
}

static void
mtime_string(guint64 mtime, char *out, gsize out_len)
{
    GDateTime *dt = g_date_time_new_from_unix_local((gint64)mtime);
    if (dt) {
        char *tmp = g_date_time_format(dt, "%Y-%m-%d %H:%M");
        g_strlcpy(out, tmp ? tmp : "unknown", out_len);
        g_free(tmp);
        g_date_time_unref(dt);
    } else {
        g_strlcpy(out, "unknown", out_len);
    }
}

/* -- Pi session discovery -- */

static char *
pi_agent_dir(void)
{
    const char *env = g_getenv("PI_CODING_AGENT_DIR");
    if (env && *env)
        return g_strdup(env);
    return g_build_filename(g_get_home_dir(), ".pi", "agent", NULL);
}

static char *
pi_sessions_root(void)
{
    const char *env = g_getenv("PI_CODING_AGENT_SESSION_DIR");
    if (env && *env)
        return g_strdup(env);
    char *agent = pi_agent_dir();
    char *dir   = g_build_filename(agent, "sessions", NULL);
    g_free(agent);
    return dir;
}

static char *
pi_encode_cwd(const char *cwd)
{
    const char *p = cwd;
    while (*p == '/')
        p++;
    GString *s = g_string_new("--");
    for (; *p; p++) {
        char c = *p;
        if (c == '/' || c == '\\' || c == ':')
            c = '-';
        g_string_append_c(s, c);
    }
    g_string_append(s, "--");
    return g_string_free(s, FALSE);
}

typedef struct {
    char  id[160];
    char  cwd[512];
    char *title;
} PiMeta;

static void
pi_meta_clear(PiMeta *m)
{
    m->id[0]  = '\0';
    m->cwd[0] = '\0';
    g_free(m->title);
    m->title = NULL;
}

static void
pi_scan_line(PiMeta *m, const char *line, gsize len)
{
    if (!line || !len || line[0] != '{')
        return;
    JsonValue *root = json_parse(line, (gssize)len);
    if (!root)
        return;
    const char *type = json_string(json_object_get(root, "type"));
    if (!type) {
        json_free(root);
        return;
    }
    if (strcmp(type, "session") == 0) {
        const char *id  = json_string(json_object_get(root, "id"));
        const char *cwd = json_string(json_object_get(root, "cwd"));
        if (id && !m->id[0])
            g_strlcpy(m->id, id, sizeof(m->id));
        if (cwd && !m->cwd[0])
            g_strlcpy(m->cwd, cwd, sizeof(m->cwd));
    } else if (strcmp(type, "session_info") == 0) {
        const char *name = json_string(json_object_get(root, "name"));
        if (name && *name) {
            char *clean = clean_title(name);
            if (clean) {
                g_free(m->title);
                m->title = clean;
            }
        }
    } else if (strcmp(type, "message") == 0 && !m->title) {
        JsonValue  *msg  = json_object_get(root, "message");
        const char *role = json_string(json_object_get(msg, "role"));
        if (role && strcmp(role, "user") == 0) {
            char *title = content_to_title(json_object_get(msg, "content"));
            if (title)
                m->title = title;
        }
    }
    json_free(root);
}

static void
pi_scan_tail(const char *path, PiMeta *m)
{
    GFile            *f  = g_file_new_for_path(path);
    GFileInputStream *in = g_file_read(f, NULL, NULL);
    g_object_unref(f);
    if (!in)
        return;
    if (!g_seekable_seek(G_SEEKABLE(in), 0, G_SEEK_END, NULL, NULL)) {
        g_object_unref(in);
        return;
    }
    goffset end   = g_seekable_tell(G_SEEKABLE(in));
    goffset start = end > 32768 ? end - 32768 : 0;
    if (!g_seekable_seek(G_SEEKABLE(in), start, G_SEEK_SET, NULL, NULL)) {
        g_object_unref(in);
        return;
    }
    GByteArray *arr = g_byte_array_new();
    guint8      chunk[4096];
    gssize      n;
    while ((n = g_input_stream_read(G_INPUT_STREAM(in), chunk, sizeof(chunk), NULL, NULL)) > 0)
        g_byte_array_append(arr, chunk, (guint)n);
    g_object_unref(in);
    if (arr->len == 0) {
        g_byte_array_unref(arr);
        return;
    }
    const char *data = (const char *)arr->data;
    gsize       l    = arr->len;
    gsize       pos  = 0;
    if (start > 0) {
        const char *nl = memchr(data, '\n', l);
        if (nl)
            pos = (gsize)(nl - data) + 1;
        else
            pos = l;
    }
    char *last_name = NULL;
    while (pos < l) {
        const char *nl = memchr(data + pos, '\n', l - pos);
        gsize       ll = nl ? (gsize)(nl - (data + pos)) : l - pos;
        if (ll && data[pos] == '{') {
            JsonValue *root = json_parse(data + pos, (gssize)ll);
            if (root) {
                const char *type = json_string(json_object_get(root, "type"));
                if (type && strcmp(type, "session_info") == 0) {
                    const char *name = json_string(json_object_get(root, "name"));
                    if (name && *name) {
                        char *clean = clean_title(name);
                        if (clean) {
                            g_free(last_name);
                            last_name = clean;
                        }
                    }
                }
                json_free(root);
            }
        }
        if (!nl)
            break;
        pos += ll + 1;
    }
    if (last_name) {
        g_free(m->title);
        m->title = last_name;
    }
    g_byte_array_unref(arr);
}

static void
pi_read_meta(const char *path, const char *filename, PiMeta *m)
{
    pi_meta_clear(m);
    GFile            *f  = g_file_new_for_path(path);
    GFileInputStream *in = g_file_read(f, NULL, NULL);
    g_object_unref(f);
    if (in) {
        GDataInputStream *dis = g_data_input_stream_new(G_INPUT_STREAM(in));
        for (int i = 0; i < 400; i++) {
            gsize len  = 0;
            char *line = g_data_input_stream_read_line(dis, &len, NULL, NULL);
            if (!line)
                break;
            pi_scan_line(m, line, len);
            g_free(line);
            if (m->id[0] && m->cwd[0] && m->title)
                break;
        }
        g_object_unref(dis);
    }
    if (m->id[0] || m->title)
        pi_scan_tail(path, m);
    if (!m->id[0]) {
        const char *base = strrchr(filename, '_');
        if (base) {
            char *id = g_strdup(base + 1);
            if (g_str_has_suffix(id, ".jsonl"))
                id[strlen(id) - 6] = '\0';
            g_strlcpy(m->id, id, sizeof(m->id));
            g_free(id);
        }
    }
    if (!m->title && m->id[0]) {
        char short_id[16];
        g_strlcpy(short_id, m->id, sizeof(short_id));
        m->title = g_strdup(short_id);
    }
}

static void
pi_list_sessions(const char *dir, GPtrArray *out)
{
    char *root = pi_sessions_root();
    char *enc  = pi_encode_cwd(dir);
    char *path = g_build_filename(root, enc, NULL);
    g_free(root);
    g_free(enc);
    GDir *d = g_dir_open(path, 0, NULL);
    if (!d) {
        g_free(path);
        return;
    }
    const char *name;
    while ((name = g_dir_read_name(d))) {
        if (name[0] == '.' || !g_str_has_suffix(name, ".jsonl"))
            continue;
        char    *full = g_build_filename(path, name, NULL);
        GStatBuf st;
        if (g_stat(full, &st) != 0) {
            g_free(full);
            continue;
        }
        PiMeta m = { 0 };
        pi_read_meta(full, name, &m);
        g_free(full);
        if (m.cwd[0] && !paths_equal(m.cwd, dir)) {
            pi_meta_clear(&m);
            continue;
        }
        AgentSession *s = g_new0(AgentSession, 1);
        s->kind         = AGENT_PI;
        g_strlcpy(s->id, m.id, sizeof(s->id));
        g_strlcpy(s->dir, m.cwd[0] ? m.cwd : dir, sizeof(s->dir));
        s->title = m.title;
        m.title  = NULL;
        if (!s->title || !*s->title) {
            g_free(s->title);
            s->title = g_strdup(s->id[0] ? s->id : name);
        }
        s->mtime = (guint64)st.st_mtime;
        mtime_string(s->mtime, s->mtime_str, sizeof(s->mtime_str));
        g_ptr_array_add(out, s);
        pi_meta_clear(&m);
    }
    g_dir_close(d);
    g_free(path);
}

/* -- OpenCode session discovery -- */

static int
opencode_major_version(void)
{
    static int cached = -2;
    if (cached != -2)
        return cached;
    cached             = 0;
    const char *args[] = { "opencode", "--version", NULL };
    int         st     = -1;
    char       *raw    = run_capture(NULL, args, &st);
    if (raw && st == 0) {
        char *digit = raw;
        while (*digit && !g_ascii_isdigit(*digit))
            digit++;
        int major = atoi(digit);
        if (major > 0)
            cached = major;
    }
    g_free(raw);
    return cached;
}

static char *
sql_quote(const char *s)
{
    GString *out = g_string_new(NULL);
    for (const char *p = s ? s : ""; *p; p++) {
        if (*p == '\'')
            g_string_append_c(out, '\'');
        g_string_append_c(out, *p);
    }
    return g_string_free(out, FALSE);
}

static void
append_opencode_session(JsonValue *obj, const char *fallback_dir, GPtrArray *out)
{
    if (!obj || json_type(obj) != JSON_OBJECT)
        return;
    const char *id = json_string(json_object_get(obj, "id"));
    if (!id || !*id)
        return;
    const char *directory = json_string(json_object_get(obj, "directory"));
    if (directory && *directory && !paths_equal(directory, fallback_dir))
        return;
    const char *title   = json_string(json_object_get(obj, "title"));
    double      updated = json_number(json_object_get(obj, "updated"));
    double      created = json_number(json_object_get(obj, "created"));
    if (updated == 0)
        updated = json_number(json_object_get(obj, "time_updated"));
    if (created == 0)
        created = json_number(json_object_get(obj, "time_created"));
    AgentSession *s = g_new0(AgentSession, 1);
    s->kind         = AGENT_OPENCODE;
    g_strlcpy(s->id, id, sizeof(s->id));
    g_strlcpy(s->dir, directory && *directory ? directory : fallback_dir, sizeof(s->dir));
    s->title     = clean_title(title && *title ? title : id);
    double stamp = updated > created ? updated : created;
    /* v2 CLI timestamps are milliseconds; v1 db timestamps are also ms. */
    s->mtime = stamp > 0 ? (guint64)(stamp / 1000.0) : 0;
    mtime_string(s->mtime, s->mtime_str, sizeof(s->mtime_str));
    g_ptr_array_add(out, s);
}

static void
opencode_list_sessions_v1_db(const char *dir, GPtrArray *out)
{
    char *q   = sql_quote(dir);
    char *sql = g_strdup_printf(
        "SELECT id, title, directory, time_created, time_updated FROM session "
        "WHERE directory = '%s' AND parent_id IS NULL ORDER BY time_updated DESC LIMIT 100",
        q);
    g_free(q);
    const char *args[] = { "opencode", "db", sql, "--format", "json", NULL };
    char       *raw    = run_capture(dir, args, NULL);
    g_free(sql);
    if (!raw)
        return;
    JsonValue *root = json_parse(raw, -1);
    g_free(raw);
    if (!root || json_type(root) != JSON_ARRAY) {
        json_free(root);
        return;
    }
    guint n = json_array_len(root);
    for (guint i = 0; i < n; i++)
        append_opencode_session(json_array_get(root, i), dir, out);
    json_free(root);
}

static void
opencode_list_sessions(const char *dir, GPtrArray *out)
{
    int major = opencode_major_version();
    if (major == 1) {
        opencode_list_sessions_v1_db(dir, out);
        return;
    }
    const char *args[]
        = { "opencode", "session", "list", "--format", "json", "--max-count", "100", NULL };
    char *raw = run_capture(dir, args, NULL);
    if (raw) {
        JsonValue *root = json_parse(raw, -1);
        g_free(raw);
        if (root && json_type(root) == JSON_ARRAY) {
            guint n = json_array_len(root);
            for (guint i = 0; i < n; i++)
                append_opencode_session(json_array_get(root, i), dir, out);
            json_free(root);
            return;
        }
        json_free(root);
    }
    if (major == 0)
        opencode_list_sessions_v1_db(dir, out);
}

/* -- Public list API -- */

void
agent_session_free(gpointer data)
{
    AgentSession *s = data;
    if (!s)
        return;
    g_free(s->title);
    g_free(s);
}

void
agent_sessions_free(GPtrArray *sessions)
{
    if (sessions)
        g_ptr_array_unref(sessions);
}

static gint
cmp_sessions(gconstpointer a, gconstpointer b)
{
    const AgentSession *sa = *(AgentSession *const *)a;
    const AgentSession *sb = *(AgentSession *const *)b;
    if (sa->mtime < sb->mtime)
        return 1;
    if (sa->mtime > sb->mtime)
        return -1;
    return g_strcmp0(sa->title, sb->title);
}

GPtrArray *
agent_list_sessions(const char *dir, AgentKind filter)
{
    GPtrArray *out = g_ptr_array_new_with_free_func(agent_session_free);
    if (!dir || !*dir)
        return out;
    if (filter == AGENT_NONE || filter == AGENT_OPENCODE)
        opencode_list_sessions(dir, out);
    if (filter == AGENT_NONE || filter == AGENT_PI)
        pi_list_sessions(dir, out);
    g_ptr_array_sort(out, cmp_sessions);
    return out;
}

/* -- Kind / command helpers -- */

AgentKind
agent_from_id(const char *id)
{
    if (!id)
        return AGENT_NONE;
    if (strcmp(id, "opencode") == 0)
        return AGENT_OPENCODE;
    if (strcmp(id, "pi") == 0)
        return AGENT_PI;
    if (strcmp(id, "custom") == 0)
        return AGENT_CUSTOM;
    return AGENT_NONE;
}

const char *
agent_to_id(AgentKind kind)
{
    switch (kind) {
    case AGENT_OPENCODE:
        return "opencode";
    case AGENT_PI:
        return "pi";
    case AGENT_CUSTOM:
        return "custom";
    default:
        return "";
    }
}

const char *
agent_display_name(AgentKind kind)
{
    switch (kind) {
    case AGENT_OPENCODE:
        return "OpenCode";
    case AGENT_PI:
        return "Pi";
    case AGENT_CUSTOM:
        return "Custom";
    default:
        return "Shell";
    }
}

gboolean
agent_is_agent(AgentKind kind)
{
    return kind == AGENT_OPENCODE || kind == AGENT_PI || kind == AGENT_CUSTOM;
}

gboolean
agent_supports_fork(AgentKind kind)
{
    return kind == AGENT_PI || kind == AGENT_OPENCODE;
}

AgentKind
agent_from_cmd(const char *cmd)
{
    if (!cmd || !*cmd)
        return AGENT_NONE;
    char  **argv  = NULL;
    GError *err   = NULL;
    char   *first = NULL;
    if (g_shell_parse_argv(cmd, NULL, &argv, &err)) {
        if (argv && argv[0])
            first = g_strdup(argv[0]);
        g_strfreev(argv);
    } else {
        g_clear_error(&err);
        char *tmp = g_strdup(cmd);
        char *sp  = tmp;
        while (*sp && !g_ascii_isspace(*sp))
            sp++;
        *sp   = '\0';
        first = g_strdup(tmp);
        g_free(tmp);
    }
    if (!first)
        return AGENT_NONE;
    const char *base = strrchr(first, '/');
    base             = base ? base + 1 : first;
    AgentKind kind   = AGENT_NONE;
    if (strcmp(base, "opencode") == 0)
        kind = AGENT_OPENCODE;
    else if (strcmp(base, "pi") == 0)
        kind = AGENT_PI;
    g_free(first);
    return kind;
}

gboolean
agent_is_generic_name(const char *name)
{
    static const char *const names[]
        = { "",        "shell", "opencode", "pi",     "pi-coding-agent",
            "bun",     "deno",  "node",     "nodejs", "python",
            "python3", "bash",  "sh",       "zsh",    "fish",
            "dash",    "ksh",   "agent",    NULL };
    if (!name)
        return TRUE;
    for (int i = 0; names[i]; i++)
        if (g_ascii_strcasecmp(name, names[i]) == 0)
            return TRUE;
    return FALSE;
}

static char *
make_pi_id(void)
{
    static gint counter = 0;
    return g_strdup_printf("gattn-%d-%d-%08x", (int)getpid(), ++counter, (guint)g_random_int());
}

char *
agent_new_cmd(AgentKind kind, char **out_session_id)
{
    if (out_session_id)
        *out_session_id = NULL;
    if (kind == AGENT_OPENCODE) {
        /* Both OpenCode v1 and v2 can start a new interactive session with no
           arguments; the session id is discovered after launch. */
        return g_strdup("opencode");
    }
    if (kind == AGENT_PI) {
        char *sid = make_pi_id();
        char *q   = g_shell_quote(sid);
        char *cmd = g_strdup_printf("pi --session-id %s", q);
        g_free(q);
        if (out_session_id)
            *out_session_id = sid;
        else
            g_free(sid);
        return cmd;
    }
    return NULL;
}

char *
agent_default_new_cmd(const char *default_agent, const char *custom_cmd, AgentKind *out_agent,
                      char **out_session_id)
{
    if (out_session_id)
        *out_session_id = NULL;
    if (default_agent && strcmp(default_agent, "pi") == 0) {
        if (out_agent)
            *out_agent = AGENT_PI;
        return agent_new_cmd(AGENT_PI, out_session_id);
    }
    if (default_agent && strcmp(default_agent, "custom") == 0 && custom_cmd && *custom_cmd) {
        if (out_agent)
            *out_agent = AGENT_CUSTOM;
        return g_strdup(custom_cmd);
    }
    if (out_agent)
        *out_agent = AGENT_OPENCODE;
    return agent_new_cmd(AGENT_OPENCODE, out_session_id);
}

char *
agent_resume_cmd(AgentKind kind, const char *session_id)
{
    if (!session_id || !*session_id)
        return NULL;
    char *q   = g_shell_quote(session_id);
    char *cmd = NULL;
    if (kind == AGENT_OPENCODE)
        cmd = g_strdup_printf("opencode --session %s", q);
    else if (kind == AGENT_PI)
        cmd = g_strdup_printf("pi --session %s", q);
    g_free(q);
    return cmd;
}

char *
agent_fork_cmd(AgentKind kind, const char *parent_session_id, const char *cwd,
               char **out_new_session_id)
{
    if (out_new_session_id)
        *out_new_session_id = NULL;
    if (!parent_session_id || !*parent_session_id)
        return NULL;
    if (kind == AGENT_PI) {
        char *new_id = make_pi_id();
        char *qold   = g_shell_quote(parent_session_id);
        char *qnew   = g_shell_quote(new_id);
        char *cmd    = g_strdup_printf("pi --fork %s --session-id %s", qold, qnew);
        g_free(qold);
        g_free(qnew);
        if (out_new_session_id)
            *out_new_session_id = new_id;
        else
            g_free(new_id);
        return cmd;
    }
    if (kind == AGENT_OPENCODE) {
        if (opencode_major_version() < 2) {
            /* OpenCode v1 has a native interactive --fork flag. The new
               session id is discovered after launch. */
            char *q   = g_shell_quote(parent_session_id);
            char *cmd = g_strdup_printf("opencode --fork --session %s", q);
            g_free(q);
            return cmd;
        }
        char       *path   = g_strdup_printf("/api/session/%s/fork", parent_session_id);
        const char *args[] = { "opencode", "api", "POST", path, "--data", "{}", NULL };
        int         st     = -1;
        char       *raw    = run_capture(cwd, args, &st);
        g_free(path);
        if (!raw)
            return NULL;
        char *new_id = NULL;
        if (st == 0) {
            JsonValue  *root = json_parse(raw, -1);
            JsonValue  *data = json_object_get(root, "data");
            const char *id   = json_string(json_object_get(data, "id"));
            if (id && *id)
                new_id = g_strdup(id);
            json_free(root);
        }
        g_free(raw);
        if (!new_id)
            return NULL;
        char *cmd = agent_resume_cmd(AGENT_OPENCODE, new_id);
        if (out_new_session_id)
            *out_new_session_id = new_id;
        else
            g_free(new_id);
        return cmd;
    }
    return NULL;
}

/* -- State detection -- */

static char *
pi_find_session_file(const char *cwd, const char *session_id)
{
    if (!cwd || !session_id || !*session_id)
        return NULL;
    char *root = pi_sessions_root();
    char *enc  = pi_encode_cwd(cwd);
    char *dir  = g_build_filename(root, enc, NULL);
    g_free(root);
    g_free(enc);
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d) {
        g_free(dir);
        return NULL;
    }
    char  *best    = NULL;
    gint64 best_mt = 0;
    char   suffix[200];
    g_snprintf(suffix, sizeof(suffix), "_%s.jsonl", session_id);
    const char *name;
    while ((name = g_dir_read_name(d))) {
        if (!g_str_has_suffix(name, suffix))
            continue;
        char    *full = g_build_filename(dir, name, NULL);
        GStatBuf st;
        if (g_stat(full, &st) == 0 && st.st_mtime >= best_mt) {
            best_mt = st.st_mtime;
            g_free(best);
            best = full;
        } else {
            g_free(full);
        }
    }
    g_dir_close(d);
    g_free(dir);
    return best;
}

static gboolean
pi_file_state(const char *path, SessionState *out)
{
    GFile            *f  = g_file_new_for_path(path);
    GFileInputStream *in = g_file_read(f, NULL, NULL);
    g_object_unref(f);
    if (!in)
        return FALSE;
    if (!g_seekable_seek(G_SEEKABLE(in), 0, G_SEEK_END, NULL, NULL)) {
        g_object_unref(in);
        return FALSE;
    }
    goffset end   = g_seekable_tell(G_SEEKABLE(in));
    goffset start = end > 131072 ? end - 131072 : 0;
    if (!g_seekable_seek(G_SEEKABLE(in), start, G_SEEK_SET, NULL, NULL)) {
        g_object_unref(in);
        return FALSE;
    }
    GByteArray *arr = g_byte_array_new();
    guint8      chunk[8192];
    gssize      n;
    while ((n = g_input_stream_read(G_INPUT_STREAM(in), chunk, sizeof(chunk), NULL, NULL)) > 0)
        g_byte_array_append(arr, chunk, (guint)n);
    g_object_unref(in);
    if (arr->len == 0) {
        g_byte_array_unref(arr);
        *out = SESSION_IDLE;
        return TRUE;
    }
    const char *data  = (const char *)arr->data;
    gsize       len   = arr->len;
    gsize       pos   = len;
    gboolean    found = FALSE;
    while (pos > 0) {
        while (pos > 0 && (data[pos - 1] == '\n' || data[pos - 1] == '\r'))
            pos--;
        if (pos == 0)
            break;
        gsize e = pos;
        while (pos > 0 && data[pos - 1] != '\n')
            pos--;
        gsize s = pos;
        if (e > s && data[s] == '{') {
            JsonValue *root = json_parse(data + s, (gssize)(e - s));
            if (root) {
                const char *type = json_string(json_object_get(root, "type"));
                if (type && strcmp(type, "message") == 0) {
                    JsonValue  *msg  = json_object_get(root, "message");
                    const char *role = json_string(json_object_get(msg, "role"));
                    if (role) {
                        if (strcmp(role, "user") == 0) {
                            *out  = SESSION_WORKING;
                            found = TRUE;
                        } else if (strcmp(role, "toolResult") == 0) {
                            *out  = SESSION_WORKING;
                            found = TRUE;
                        } else if (strcmp(role, "assistant") == 0) {
                            gboolean   tool_call = FALSE;
                            JsonValue *content   = json_object_get(msg, "content");
                            if (json_type(content) == JSON_ARRAY) {
                                guint cnt = json_array_len(content);
                                for (guint i = 0; i < cnt; i++) {
                                    JsonValue  *blk = json_array_get(content, i);
                                    const char *bt  = json_type(blk) == JSON_OBJECT
                                                          ? json_string(json_object_get(blk, "type"))
                                                          : NULL;
                                    if (bt
                                        && (strcmp(bt, "toolCall") == 0
                                            || strcmp(bt, "tool_call") == 0))
                                        tool_call = TRUE;
                                }
                            }
                            const char *stop = json_string(json_object_get(msg, "stopReason"));
                            if (stop
                                && (strcmp(stop, "toolUse") == 0 || strcmp(stop, "tool_use") == 0))
                                tool_call = TRUE;
                            *out  = tool_call ? SESSION_WORKING : SESSION_NEEDS_INPUT;
                            found = TRUE;
                        }
                    }
                } else if (type && strcmp(type, "compaction") == 0) {
                    *out  = SESSION_WORKING;
                    found = TRUE;
                }
                json_free(root);
                if (found)
                    break;
            }
        }
    }
    g_byte_array_unref(arr);
    if (!found)
        *out = SESSION_IDLE;
    return TRUE;
}

static gboolean
opencode_state(const char *session_id, SessionState *out)
{
    if (!session_id || !*session_id)
        return FALSE;
    if (opencode_major_version() < 2)
        return FALSE; /* v1: fall back to hook file / terminal activity */
    int         st            = -1;
    const char *active_args[] = { "opencode", "api", "GET", "/api/session/active", NULL };
    char       *raw           = run_capture(NULL, active_args, &st);
    if (!raw)
        return FALSE;
    JsonValue *root = json_parse(raw, -1);
    g_free(raw);
    if (!root) {
        return FALSE;
    }
    JsonValue *data = json_object_get(root, "data");
    if (json_type(data) != JSON_OBJECT) {
        json_free(root);
        return FALSE;
    }
    gboolean active = json_object_get(data, session_id) != NULL;
    json_free(root);
    if (!active) {
        *out = SESSION_NEEDS_INPUT;
        return TRUE;
    }
    char       *path        = g_strdup_printf("/api/session/%s/permission", session_id);
    const char *perm_args[] = { "opencode", "api", "GET", path, NULL };
    raw                     = run_capture(NULL, perm_args, &st);
    g_free(path);
    if (raw && st == 0) {
        JsonValue *proot = json_parse(raw, -1);
        JsonValue *pdata = json_object_get(proot, "data");
        if (json_type(pdata) == JSON_ARRAY && json_array_len(pdata) > 0)
            *out = SESSION_BLOCKED;
        else
            *out = SESSION_WORKING;
        json_free(proot);
    } else {
        *out = SESSION_WORKING;
    }
    g_free(raw);
    return TRUE;
}

gboolean
agent_discover_session(Session *s)
{
    if (!s || s->agent != AGENT_OPENCODE)
        return s && s->session_id[0];
    if (s->session_id[0])
        return TRUE;
    const char *dir     = s->launch_dir[0] ? s->launch_dir : s->cwd;
    gint64      cutoff  = (s->spawned_at_ms > 5000) ? s->spawned_at_ms - 5000 : 0;
    char       *best_id = NULL;
    if (opencode_major_version() == 1) {
        char *q   = sql_quote(dir);
        char *sql = g_strdup_printf(
            "SELECT id FROM session WHERE directory = '%s' AND time_created >= %" G_GINT64_FORMAT
            " ORDER BY time_created DESC LIMIT 1",
            q, cutoff);
        g_free(q);
        const char *args[] = { "opencode", "db", sql, "--format", "json", NULL };
        char       *raw    = run_capture(dir, args, NULL);
        g_free(sql);
        if (raw) {
            JsonValue *root = json_parse(raw, -1);
            g_free(raw);
            if (root && json_type(root) == JSON_ARRAY && json_array_len(root) > 0) {
                JsonValue  *obj = json_array_get(root, 0);
                const char *id  = json_string(json_object_get(obj, "id"));
                if (id && *id)
                    best_id = g_strdup(id);
            }
            json_free(root);
        }
    } else {
        const char *args[]
            = { "opencode", "session", "list", "--format", "json", "--max-count", "20", NULL };
        char *raw = run_capture(dir, args, NULL);
        if (raw) {
            JsonValue *root = json_parse(raw, -1);
            g_free(raw);
            if (root && json_type(root) == JSON_ARRAY) {
                double best_stamp = 0;
                guint  n          = json_array_len(root);
                for (guint i = 0; i < n; i++) {
                    JsonValue  *obj = json_array_get(root, i);
                    const char *id  = json_string(json_object_get(obj, "id"));
                    if (!id || !*id)
                        continue;
                    const char *directory = json_string(json_object_get(obj, "directory"));
                    if (directory && *directory && !paths_equal(directory, dir))
                        continue;
                    double updated = json_number(json_object_get(obj, "updated"));
                    double created = json_number(json_object_get(obj, "created"));
                    double stamp   = created > 0 ? created : updated;
                    if ((gint64)stamp < cutoff)
                        continue;
                    if (stamp >= best_stamp) {
                        best_stamp = stamp;
                        g_free(best_id);
                        best_id = g_strdup(id);
                    }
                }
            }
            json_free(root);
        }
    }
    if (!best_id)
        return FALSE;
    g_strlcpy(s->session_id, best_id, sizeof(s->session_id));
    g_free(best_id);
    /* Persist as a resume command so restoring this gattn session reopens
       the same OpenCode conversation instead of starting a fresh one. */
    char *resume = agent_resume_cmd(AGENT_OPENCODE, s->session_id);
    if (resume) {
        g_strlcpy(s->cmd, resume, sizeof(s->cmd));
        g_free(resume);
    }
    if (s->on_meta_changed)
        s->on_meta_changed(s, s->on_meta_changed_data);
    return TRUE;
}

gboolean
agent_poll_state(Session *s, SessionState *out)
{
    if (!s || !out)
        return FALSE;
    if (s->agent == AGENT_PI) {
        const char *dir  = s->launch_dir[0] ? s->launch_dir : s->cwd;
        char       *file = pi_find_session_file(dir, s->session_id);
        if (!file)
            return FALSE;
        gboolean ok = pi_file_state(file, out);
        g_free(file);
        return ok;
    }
    if (s->agent == AGENT_OPENCODE) {
        if (!s->session_id[0] && !agent_discover_session(s))
            return FALSE;
        return opencode_state(s->session_id, out);
    }
    return FALSE;
}
