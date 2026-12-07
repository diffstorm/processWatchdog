/**
    @file hook.c
    @brief Event Hook Execution Module

    @date 2026-12-07
    @version 1.0
    @author by Eray Ozturk | erayozturk1@gmail.com
    @url github.com/diffstorm
    @license GPL-3 License
*/

#include "hook.h"
#include "apps.h"
#include "log.h"
#include "utils.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

typedef struct
{
    hook_event_t event;
    const char *key;
    const char *name;
} hook_event_meta_t;

static const hook_event_meta_t hook_event_table[HOOK_EVENT_COUNT] =
{
    { HOOK_EVENT_APP_START,         "on_start",             "start"             },
    { HOOK_EVENT_APP_RESTART,       "on_restart",           "restart"           },
    { HOOK_EVENT_APP_CRASH,         "on_crash",             "crash"             },
    { HOOK_EVENT_APP_STOP,          "on_stop",              "stop"              },
    { HOOK_EVENT_HEARTBEAT,         "on_heartbeat",         "heartbeat"         },
    { HOOK_EVENT_FIRST_HEARTBEAT,   "on_first_heartbeat",   "first_heartbeat"   },
    { HOOK_EVENT_HEARTBEAT_TIMEOUT, "on_heartbeat_timeout", "heartbeat_timeout" },
    { HOOK_EVENT_PROGRESS_TIMEOUT,  "on_progress_timeout",  "progress_timeout"  },
    { HOOK_EVENT_CIRCUIT_OPEN,      "on_circuit_open",      "circuit_open"      },
    { HOOK_EVENT_COOLDOWN_START,    "on_cooldown_start",    "cooldown_start"    }
};

typedef struct
{
    char cmd[MAX_APP_CMD_LENGTH];
    char app_name[MAX_APP_NAME_LENGTH];
    char event_name[32];
    int pid;
    int retry_count;
    int failure_count;
    long timestamp;
    int timeout_sec;
} hook_task_t;

static pthread_mutex_t active_hooks_mutex = PTHREAD_MUTEX_INITIALIZER;
static int active_hooks = 0;

static void active_hooks_dec(void)
{
    pthread_mutex_lock(&active_hooks_mutex);

    if(active_hooks > 0)
    {
        active_hooks--;
    }

    pthread_mutex_unlock(&active_hooks_mutex);
}

const char *hook_event_key(hook_event_t event)
{
    if((int)event < 0 || (int)event >= HOOK_EVENT_COUNT)
    {
        return NULL;
    }

    return hook_event_table[event].key;
}

const char *hook_event_name(hook_event_t event)
{
    if((int)event < 0 || (int)event >= HOOK_EVENT_COUNT)
    {
        return "unknown";
    }

    return hook_event_table[event].name;
}

hook_event_t hook_event_from_key(const char *key)
{
    if(!key)
    {
        return HOOK_EVENT_COUNT;
    }

    for(int i = 0; i < HOOK_EVENT_COUNT; i++)
    {
        if(strcmp(key, hook_event_table[i].key) == 0)
        {
            return hook_event_table[i].event;
        }
    }

    return HOOK_EVENT_COUNT;
}

int hook_active_count(void)
{
    pthread_mutex_lock(&active_hooks_mutex);
    int count = active_hooks;
    pthread_mutex_unlock(&active_hooks_mutex);
    return count;
}

static char **hook_build_envp(const hook_task_t *task, char env_buf[6][64])
{
    snprintf(env_buf[0], 64, "WATCHDOG_EVENT=%s", task->event_name);
    snprintf(env_buf[1], 64, "WATCHDOG_APP=%s", task->app_name);
    snprintf(env_buf[2], 64, "WATCHDOG_PID=%d", task->pid);
    snprintf(env_buf[3], 64, "WATCHDOG_RETRY_COUNT=%d", task->retry_count);
    snprintf(env_buf[4], 64, "WATCHDOG_FAILURE_COUNT=%d", task->failure_count);
    snprintf(env_buf[5], 64, "WATCHDOG_TIMESTAMP=%ld", task->timestamp);

    size_t env_count = 0;

    if(environ)
    {
        while(environ[env_count] != NULL)
        {
            env_count++;
        }
    }

    char **envp = (char **)calloc(env_count + 7, sizeof(char *));

    if(!envp)
    {
        return NULL;
    }

    size_t idx = 0;

    if(environ)
    {
        for(size_t i = 0; environ[i] != NULL; i++)
        {
            if(strncmp(environ[i], "WATCHDOG_", 9) != 0)
            {
                envp[idx++] = environ[i];
            }
        }
    }

    for(int i = 0; i < 6; i++)
    {
        envp[idx++] = env_buf[i];
    }

    envp[idx] = NULL;
    return envp;
}

static void hook_child_exec(char *cmd, char *const envp[])
{
    // Detach from parent's session/process group so signals to watchdog don't hit hooks,
    // and we can kill the entire hook process group on timeout.
    setsid();

    // Redirect stdin to /dev/null and close all inherited FDs >= 3 (e.g. UDP socket).
    int devnull = open("/dev/null", O_RDONLY);

    if(devnull >= 0)
    {
        dup2(devnull, STDIN_FILENO);

        if(devnull > STDERR_FILENO)
        {
            close(devnull);
        }
    }

    int max_fd = (int)sysconf(_SC_OPEN_MAX);

    if(max_fd < 0)
    {
        max_fd = 1024;
    }

    for(int fd = 3; fd < max_fd; fd++)
    {
        close(fd);
    }

    // Reset watchdog signal handlers to default.
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);

    // Async-signal-safe execve with prebuilt envp (no malloc/setenv after fork).
    char sh_arg[] = "sh";
    char c_arg[] = "-c";
    char *const argv[] = { sh_arg, c_arg, cmd, NULL };
    execve("/bin/sh", argv, envp);
    _exit(127);
}

static void *hook_thread_worker(void *arg)
{
    hook_task_t *task = (hook_task_t *)arg;
    char env_buf[6][64];
    char **envp = hook_build_envp(task, env_buf);

    if(!envp)
    {
        LOGE("Hook '%s' for %s: out of memory", task->event_name, task->app_name);
        free(task);
        active_hooks_dec();
        return NULL;
    }

    pid_t pid = fork();

    if(pid < 0)
    {
        LOGE("Hook '%s' for %s fork failed: %s",
             task->event_name, task->app_name, strerror(errno));
        free(envp);
        free(task);
        active_hooks_dec();
        return NULL;
    }

    if(pid == 0)
    {
        // Child process: async-signal-safe path only until execve/_exit.
        hook_child_exec(task->cmd, envp);
    }

    free(envp);

    // Parent (throwaway thread): wait for child with timeout so stuck scripts are reaped.
    long deadline = get_monotonic_time() + (long)task->timeout_sec;
    int status = 0;
    bool reaped = false;

    while(!reaped)
    {
        pid_t rc = waitpid(pid, &status, WNOHANG);

        if(rc == pid)
        {
            reaped = true;

            if(WIFEXITED(status) && WEXITSTATUS(status) != 0)
            {
                LOGW("Hook '%s' for %s exited with status %d",
                     task->event_name, task->app_name, WEXITSTATUS(status));
            }
            else if(WIFSIGNALED(status))
            {
                LOGW("Hook '%s' for %s killed by signal %d",
                     task->event_name, task->app_name, WTERMSIG(status));
            }
        }
        else if(rc < 0)
        {
            if(errno == EINTR)
            {
                continue;
            }

            if(errno != ECHILD)
            {
                LOGE("Hook '%s' for %s waitpid failed: %s",
                     task->event_name, task->app_name, strerror(errno));
            }

            reaped = true;
        }
        else
        {
            if(get_monotonic_time() >= deadline)
            {
                LOGW("Hook '%s' for %s timed out after %ds, terminating",
                     task->event_name, task->app_name, task->timeout_sec);
                // Kill the hook's process group (-pid, since child called setsid).
                kill(-pid, SIGTERM);
                usleep(200000);

                if(waitpid(pid, &status, WNOHANG) == 0)
                {
                    kill(-pid, SIGKILL);

                    while(waitpid(pid, &status, 0) < 0 && errno == EINTR)
                    {
                    }
                }

                reaped = true;
            }
            else
            {
                usleep(50000);
            }
        }
    }

    free(task);
    active_hooks_dec();
    return NULL;
}

void hook_trigger(int app_index, hook_event_t event)
{
    if((int)event < 0 || (int)event >= HOOK_EVENT_COUNT)
    {
        return;
    }

    if(app_index < 0 || app_index >= get_app_count())
    {
        return;
    }

    const Application_t *apps = apps_get_array();
    const AppState_t *state = apps_get_state();
    const Application_t *app = &apps[app_index];

    const char *cmd = (app->hooks[event][0] != '\0')
                      ? app->hooks[event]
                      : state->hooks[event];

    if(cmd[0] == '\0')
    {
        return;
    }

    pthread_mutex_lock(&active_hooks_mutex);

    if(active_hooks >= HOOK_MAX_ACTIVE)
    {
        pthread_mutex_unlock(&active_hooks_mutex);
        LOGW("Hook '%s' for %s skipped: max active hooks (%d) reached",
             hook_event_name(event), app->name, HOOK_MAX_ACTIVE);
        return;
    }

    active_hooks++;
    pthread_mutex_unlock(&active_hooks_mutex);

    hook_task_t *task = (hook_task_t *)calloc(1, sizeof(hook_task_t));

    if(!task)
    {
        LOGE("Hook '%s' for %s: out of memory", hook_event_name(event), app->name);
        active_hooks_dec();
        return;
    }

    snprintf(task->cmd, sizeof(task->cmd), "%s", cmd);
    snprintf(task->app_name, sizeof(task->app_name), "%s", app->name);
    snprintf(task->event_name, sizeof(task->event_name), "%s", hook_event_name(event));
    task->pid = app->pid;
    task->retry_count = app->retry_count;
    task->failure_count = app->failure_count;
    task->timestamp = (long)time(NULL);
    task->timeout_sec = (state->hook_timeout > 0) ? state->hook_timeout : HOOK_DEFAULT_TIMEOUT;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);

    pthread_t tid;
    int rc = pthread_create(&tid, &attr, hook_thread_worker, task);
    pthread_attr_destroy(&attr);

    if(rc != 0)
    {
        LOGE("Hook '%s' for %s pthread_create failed: %s",
             task->event_name, task->app_name, strerror(rc));
        free(task);
        active_hooks_dec();
        return;
    }

    LOGD("Hook '%s' triggered for %s", hook_event_name(event), app->name);
}
