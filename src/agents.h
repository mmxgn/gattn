#pragma once
#include "session.h"

typedef struct {
    AgentKind kind;
    char      id[160];
    char     *title;
    char      dir[512];
    guint64   mtime;
    char      mtime_str[32];
} AgentSession;

void        agent_session_free(gpointer data);
GPtrArray  *agent_list_sessions(const char *dir, AgentKind filter); /* GPtrArray of AgentSession* */
void        agent_sessions_free(GPtrArray *sessions);

AgentKind   agent_from_cmd(const char *cmd);
AgentKind   agent_from_id(const char *id);
const char *agent_to_id(AgentKind kind);
const char *agent_display_name(AgentKind kind);
gboolean    agent_is_agent(AgentKind kind);
gboolean    agent_supports_fork(AgentKind kind);
gboolean    agent_is_generic_name(const char *name);

char       *agent_new_cmd(AgentKind kind, char **out_session_id);
char       *agent_default_new_cmd(const char *default_agent, const char *custom_cmd,
                                  AgentKind *out_agent, char **out_session_id);
char       *agent_resume_cmd(AgentKind kind, const char *session_id);
char       *agent_fork_cmd(AgentKind kind, const char *parent_session_id, const char *cwd,
                           char **out_new_session_id);

gboolean    agent_poll_state(Session *s, SessionState *out_state);
/* Discover a provider session id created by a new `opencode` launch. */
gboolean    agent_discover_session(Session *s);
