#include "sessions_store.h"
#include "agents.h"
#include "jsonlite.h"
#include <glib.h>
#include <string.h>

static char *
store_path(void)
{
    return g_build_filename(g_get_user_data_dir(), "gattn", "sessions.txt", NULL);
}

static void
append_json_string(GString *buf, const char *s)
{
    g_string_append_c(buf, '"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            switch (*p) {
            case '"':
                g_string_append(buf, "\\\"");
                break;
            case '\\':
                g_string_append(buf, "\\\\");
                break;
            case '\n':
                g_string_append(buf, "\\n");
                break;
            case '\r':
                g_string_append(buf, "\\r");
                break;
            case '\t':
                g_string_append(buf, "\\t");
                break;
            default:
                if (*p < 0x20)
                    g_string_append_printf(buf, "\\u%04x", *p);
                else
                    g_string_append_c(buf, (char)*p);
                break;
            }
        }
    }
    g_string_append_c(buf, '"');
}

static void
load_legacy_line(const char *line, SavedSession *out)
{
    /* Old format: cmd|dir[|name[|fork_parent_dir]]. */
    char **parts = g_strsplit(line, "|", 4);
    if (parts[0] && parts[1]) {
        g_strlcpy(out->cmd, parts[0], sizeof(out->cmd));
        g_strlcpy(out->dir, parts[1], sizeof(out->dir));
        if (parts[2])
            g_strlcpy(out->name, parts[2], sizeof(out->name));
        if (parts[3] && parts[3][0]) {
            out->is_fork = TRUE;
            g_strlcpy(out->fork_parent_dir, parts[3], sizeof(out->fork_parent_dir));
        }
    }
    g_strfreev(parts);
    AgentKind kind = agent_from_cmd(out->cmd);
    g_strlcpy(out->agent, agent_to_id(kind), sizeof(out->agent));
}

int
sessions_load(SavedSession *out, int max)
{
    char *path     = store_path();
    char *contents = NULL;
    if (!g_file_get_contents(path, &contents, NULL, NULL)) {
        g_free(path);
        return 0;
    }
    g_free(path);
    g_strstrip(contents);

    char **lines = g_strsplit(contents, "\n", -1);
    g_free(contents);

    int n = 0;
    for (int i = 0; lines[i] && n < max; i++) {
        if (!lines[i][0])
            continue;
        SavedSession *s = &out[n];
        *s              = (SavedSession){ 0 };
        if (lines[i][0] == '{') {
            JsonValue *root = json_parse(lines[i], -1);
            if (!root) {
                json_free(root);
                continue;
            }
            const char *v;
            if ((v = json_string(json_object_get(root, "cmd"))))
                g_strlcpy(s->cmd, v, sizeof(s->cmd));
            if ((v = json_string(json_object_get(root, "dir"))))
                g_strlcpy(s->dir, v, sizeof(s->dir));
            if ((v = json_string(json_object_get(root, "name"))))
                g_strlcpy(s->name, v, sizeof(s->name));
            if ((v = json_string(json_object_get(root, "agent"))))
                g_strlcpy(s->agent, v, sizeof(s->agent));
            if ((v = json_string(json_object_get(root, "session_id"))))
                g_strlcpy(s->session_id, v, sizeof(s->session_id));
            JsonValue *fork = json_object_get(root, "is_fork");
            s->is_fork      = json_bool(fork);
            if ((v = json_string(json_object_get(root, "fork_parent_session_id"))))
                g_strlcpy(s->fork_parent_session_id, v, sizeof(s->fork_parent_session_id));
            if ((v = json_string(json_object_get(root, "fork_parent_dir"))))
                g_strlcpy(s->fork_parent_dir, v, sizeof(s->fork_parent_dir));
            json_free(root);
            if (!s->dir[0])
                continue;
            if (!s->agent[0])
                g_strlcpy(s->agent, agent_to_id(agent_from_cmd(s->cmd)), sizeof(s->agent));
            n++;
        } else {
            load_legacy_line(lines[i], s);
            if (!s->dir[0])
                continue;
            n++;
        }
    }
    g_strfreev(lines);
    return n;
}

void
sessions_save(SessionList *list)
{
    char *path = store_path();
    char *dir  = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0700);
    g_free(dir);

    GString *buf = g_string_new(NULL);
    for (int i = 0; i < list->count; i++) {
        Session *s = list->items[i];
        if (!s || s->is_robot || !s->cwd[0])
            continue;
        g_string_append(buf, "{\"cmd\":");
        append_json_string(buf, s->cmd);
        g_string_append(buf, ",\"dir\":");
        append_json_string(buf, s->cwd);
        g_string_append(buf, ",\"name\":");
        append_json_string(buf, s->name);
        g_string_append(buf, ",\"agent\":");
        append_json_string(buf, agent_to_id(s->agent));
        g_string_append(buf, ",\"session_id\":");
        append_json_string(buf, s->session_id);
        g_string_append_printf(buf, ",\"is_fork\":%s", s->is_fork ? "true" : "false");
        g_string_append(buf, ",\"fork_parent_session_id\":");
        char        parent_sid[sizeof(s->fork_parent_session_id)] = "";
        const char *parent_dir                                    = s->fork_parent_dir;
        if (s->is_fork) {
            if (s->fork_parent_session_id[0]) {
                g_strlcpy(parent_sid, s->fork_parent_session_id, sizeof(parent_sid));
            } else if (s->fork_parent_id) {
                for (int j = 0; j < list->count; j++) {
                    Session *p = list->items[j];
                    if (p && p->id == s->fork_parent_id) {
                        g_strlcpy(parent_sid, p->session_id, sizeof(parent_sid));
                        parent_dir = p->cwd;
                        break;
                    }
                }
            }
        }
        append_json_string(buf, parent_sid);
        g_string_append(buf, ",\"fork_parent_dir\":");
        append_json_string(buf, s->is_fork ? parent_dir : "");
        g_string_append(buf, "}\n");
    }
    g_file_set_contents(path, buf->str, -1, NULL);
    g_string_free(buf, TRUE);
    g_free(path);
}
