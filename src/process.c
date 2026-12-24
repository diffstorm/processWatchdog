/**
    @file process.c
    @brief Process Lifecycle Management Module

    This module handles process lifecycle operations including starting, stopping,
    restarting, and monitoring processes for the Process Watchdog application.
    It provides functions to manage individual application processes.

    @date 2023-01-01
    @version 1.0
    @author by Eray Ozturk | erayozturk1@gmail.com
    @url github.com/diffstorm
    @license GPL-3 License
*/

#include "process.h"
#include "apps.h"
#include "heartbeat.h"
#include "hook.h"
#include "log.h"
#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <errno.h>
#include <ctype.h>

/**
    @brief Calculates the exponential backoff delay.

    @param retry_count Current retry count (1-based).
    @param base_delay Base delay in seconds.
    @return Delay in seconds to wait before next retry.
*/
int calculate_backoff_delay(int retry_count, int base_delay)
{
    // delay = base_delay * 2^(retry_count-1), capped at 3600s. Clamp inputs first: an
    // unclamped shift is UB and the product can overflow negative past the cap (restart storm).
    if(base_delay >= 3600)
    {
        return 3600;
    }

    int shift = retry_count - 1;

    if(shift < 0)
    {
        shift = 0;
    }

    if(shift > 12) // 2^12 = 4096 already exceeds the 3600s cap
    {
        return 3600;
    }

    long delay = (long)base_delay * (1L << shift);

    if(delay > 3600)
    {
        delay = 3600;
    }

    return (int)delay;
}

/**
    @brief Checks if the process should be restarted based on backoff policy.

    @param app_index Index of the application.
    @return true if restart should proceed, false if waiting for backoff.
*/
static bool should_restart_with_backoff(int app_index)
{
    Application_t *apps = apps_get_array();
    Application_t *app = &apps[app_index];

    // If backoff is disabled (max_retries <= 0), always restart
    if(app->max_retries <= 0)
    {
        return true;
    }

    // Check if we've exceeded max retries
    if(app->retry_count >= app->max_retries)
    {
        LOGE("Process %s has reached max_retries (%d), stopping retries permanently",
             app->name, app->max_retries);
        return false;
    }

    // Check if we need to wait for backoff delay
    if(app->last_failure_time > 0)
    {
        int delay = calculate_backoff_delay(app->retry_count + 1, app->base_delay);
        time_t now = (time_t)get_monotonic_time(); // checked wrapper (raw clock_gettime left ts uninitialized on failure)
        time_t elapsed = now - app->last_failure_time;

        if(elapsed < delay)
        {
            LOGD("Process %s waiting for backoff: %d/%d seconds remaining",
                 app->name, (int)(delay - elapsed), delay);
            return false;
        }
    }

    return true;
}

/**
    @brief Terminates and reaps a child whose identity could not be verified.
*/
static void terminate_unverified_child(pid_t pid, const char *name)
{
    int status;

    if(kill(pid, SIGTERM) < 0 && errno != ESRCH)
    {
        LOGE("Failed to terminate unverified process %s (PID %d): %s",
             name, pid, strerror(errno));
    }

    for(int attempt = 0; attempt < 10; attempt++)
    {
        pid_t result = waitpid(pid, &status, WNOHANG);

        if(result == pid || (result < 0 && errno == ECHILD))
        {
            return;
        }

        if(result < 0 && errno != EINTR)
        {
            LOGE("Failed to wait for unverified process %s (PID %d): %s",
                 name, pid, strerror(errno));
            return;
        }

        usleep(100000);
    }

    LOGE("Unverified process %s (PID %d) did not stop; sending SIGKILL", name, pid);

    if(kill(pid, SIGKILL) < 0 && errno != ESRCH)
    {
        LOGE("Failed to kill unverified process %s (PID %d): %s",
             name, pid, strerror(errno));
    }

    while(waitpid(pid, &status, 0) < 0 && errno == EINTR)
    {
        // Retry interrupted waits so the child is reaped before returning.
    }
}

bool process_is_running(int app_index)
{
    int pid = get_app_pid(app_index);

    if(pid <= 0)
    {
        return false;
    }

    // Reap our child if it has exited. SIGCHLD is no longer ignored (so hook exit statuses
    // are observable), which means an exited app stays a zombie until waited for - and
    // kill(pid, 0) succeeds on a zombie, so without this a crashed app would look alive.
    int wstatus = 0;
    pid_t reaped = waitpid((pid_t)pid, &wstatus, WNOHANG);

    if(reaped == (pid_t)pid)
    {
        if(WIFEXITED(wstatus))
        {
            LOGN("Process %s (PID %d) exited with status %d",
                 get_app_name(app_index), pid, WEXITSTATUS(wstatus));
        }
        else if(WIFSIGNALED(wstatus))
        {
            LOGN("Process %s (PID %d) was killed by signal %d",
                 get_app_name(app_index), pid, WTERMSIG(wstatus));
        }

        return false;
    }

    // Check if the application is running
    if(kill(pid, 0) == 0)
    {
        // Verify process identity by checking start time to prevent PID reuse issues
        unsigned long recorded_start_time = apps_get_array()[app_index].start_time;
        unsigned long current_start_time = get_process_start_time(pid);

        if(current_start_time == 0 || recorded_start_time == 0)
        {
            LOGE("Unable to verify identity for process %s (PID %d)",
                 get_app_name(app_index), pid);
            return false;
        }

        if(current_start_time != recorded_start_time)
        {
            LOGE("Process %s PID %d has different start time (PID reused), treating as different process",
                 get_app_name(app_index), pid);
            return false;
        }

        return true;  // Process is running
    }
    else if(errno == EPERM)
    {
        unsigned long recorded_start_time = apps_get_array()[app_index].start_time;
        unsigned long current_start_time = get_process_start_time(pid);

        if(recorded_start_time > 0 && current_start_time == recorded_start_time)
        {
            LOGE("No permission to signal process %s (PID %d), but its identity is verified",
                 get_app_name(app_index), pid);
            return true;
        }

        LOGE("No permission to verify process %s (PID %d); treating it as not running",
             get_app_name(app_index), pid);
        return false;
    }
    else
    {
        LOGD("Process %s is not running : %s", get_app_name(app_index), strerror(errno));
    }

    return false;
}

bool process_is_started(int app_index)
{
    Application_t *apps = apps_get_array();
    return apps[app_index].started;
}

bool process_is_start_time(int app_index)
{
    Application_t *apps = apps_get_array();
    AppState_t *state = apps_get_state();
    return (get_uptime() - state->uptime) >= (long)apps[app_index].start_delay;
}

void process_start(int app_index)
{
    Application_t *apps = apps_get_array();
    apps[app_index].pid = 0;
    apps[app_index].start_time = 0;
    apps[app_index].last_progress_time = (time_t)get_monotonic_time();
    // Start the application on Linux
    pid_t pid = fork();

    if(pid < 0)
    {
        LOGE("Failed to start process %s, error code: %d - %s", apps[app_index].name, errno, strerror(errno));
    }
    else if(pid == 0)
    {
        // Child process
        // Create new session to detach from parent's terminal/process group
        // The child processes should be started in their own process group so they don't receive signals meant for the watchdog
        setsid();
        // Close inherited file descriptors (except stdin/stdout/stderr)
        int max_fd = (int)sysconf(_SC_OPEN_MAX);

        if(max_fd < 0)
        {
            max_fd = 1024; // Fallback if sysconf fails
        }

        for(int fd = 3; fd < max_fd; fd++)
        {
            close(fd);
        }

        // Reset signals to default
        struct sigaction sa;
        sa.sa_handler = SIG_DFL;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGQUIT, &sa, NULL);
        sigaction(SIGUSR1, &sa, NULL);
        sigaction(SIGUSR2, &sa, NULL);
        LOGD("Starting the process %s with CMD : %s", apps[app_index].name, apps[app_index].cmd);
        run_command(apps[app_index].cmd);
        LOGE("Process %s stopped running", apps[app_index].name);
        exit(EXIT_FAILURE); // exit child process
    }
    else
    {
        // Parent process
        apps[app_index].started = true;
        apps[app_index].first_heartbeat = false;
        apps[app_index].pid = pid;

        // /proc entries can be momentarily unavailable after fork. Retry briefly
        // before treating the child as unverified.
        for(int attempt = 0; attempt < 3 && apps[app_index].start_time == 0; attempt++)
        {
            apps[app_index].start_time = get_process_start_time(pid);

            if(apps[app_index].start_time == 0 && attempt < 2)
            {
                usleep(10000);
            }
        }

        if(apps[app_index].start_time == 0)
        {
            LOGE("Failed to verify identity for process %s (PID %d); terminating it",
                 apps[app_index].name, pid);
            terminate_unverified_child(pid, apps[app_index].name);
            apps[app_index].started = false;
            apps[app_index].first_heartbeat = false;
            apps[app_index].pid = 0;
            return;
        }

        LOGI("Process %s started (PID %d): %s", apps[app_index].name, apps[app_index].pid, apps[app_index].cmd);
        // A fresh run: its next failure must be reported (hooks, stats, circuit-breaker).
        apps[app_index].failure_reported = false;
        // Use heartbeat module to update heartbeat time
        heartbeat_update_time(app_index);
    }
}

void process_kill(int app_index)
{
    Application_t *apps = apps_get_array();
    bool killed = false;
    int stop_timeout = apps[app_index].stop_timeout;
    LOGD("Killing process %s with timeout %d seconds", apps[app_index].name, stop_timeout);

    if(apps[app_index].pid <= 0)
    {
        return;
    }

    if(kill(apps[app_index].pid, SIGTERM) < 0 && errno != ESRCH)
    {
        LOGE("Failed to terminate process %s, error: %d - %s", apps[app_index].name, errno, strerror(errno));
    }

    int status;
    int max_wait = stop_timeout; // Use configurable timeout
    LOGD("Waiting for the process %s for up to %d seconds", apps[app_index].name, stop_timeout);

    do
    {
        sleep(1);
        int ret = waitpid(apps[app_index].pid, &status, WNOHANG | WUNTRACED | WCONTINUED);

        if(ret == 0)
        {
            LOGD("Process %s is still running", apps[app_index].name);
        }
        else if(ret < 0)
        {
            if(errno == ECHILD)
            {
                LOGD("Process %s already terminated", apps[app_index].name);
                max_wait = 0;
            }
            else
            {
                LOGE("Failed to wait for process %s, error: %d - %s", apps[app_index].name, errno, strerror(errno));
            }
        }
        else if(ret > 0)
        {
            if(WIFEXITED(status))
            {
                LOGD("Process %s exited, status=%d", apps[app_index].name, WEXITSTATUS(status));
                max_wait = 0;
            }
            else if(WIFSIGNALED(status))
            {
                LOGD("Process %s killed by signal %d", apps[app_index].name, WTERMSIG(status));
                max_wait = 0;
            }
            else if(WIFSTOPPED(status))
            {
                LOGD("Process %s stopped by signal %d", apps[app_index].name, WSTOPSIG(status));
                max_wait = 0;
            }
        }

        max_wait--;
    }
    while(max_wait > 0);

    if(process_is_running(app_index))
    {
        LOGD("Sending SIGKILL to process %s", apps[app_index].name);

        if(kill(apps[app_index].pid, SIGKILL) < 0 && errno != ESRCH)
        {
            LOGE("Failed to kill process %s, error: %d - %s", apps[app_index].name, errno, strerror(errno));
        }
        else
        {
            LOGI("Process %s killed", apps[app_index].name);

            // SIGKILL delivery is asynchronous: give the kernel a moment, and let
            // process_is_running() reap the zombie, before declaring failure.
            for(int attempt = 0; attempt < 20; attempt++)
            {
                if(!process_is_running(app_index))
                {
                    killed = true;
                    break;
                }

                usleep(50000);
            }
        }
    }
    else
    {
        LOGI("Process %s terminated", apps[app_index].name);
        killed = true;
    }

    if(killed)
    {
        apps[app_index].started = false;
        apps[app_index].first_heartbeat = false;
        apps[app_index].pid = 0;
        apps[app_index].start_time = 0;
    }
    else
    {
        LOGE("Failed to terminate process %s", apps[app_index].name);
    }
}

/*
    Anti-flap state machine (circuit-breaker + cooldown)

    Failures are counted once per detected failure via process_record_failure() (crash,
    heartbeat timeout, progress timeout) - NOT per process_restart() call, which the main
    loop repeats every tick while a restart is held back.

      CLOSED    : restarts allowed; threshold failures within the window -> OPEN
      OPEN      : restarts blocked.
                  cooldown_period > 0 : cooldown runs; on expiry -> HALF_OPEN (trial), unless
                                        this is the Nth consecutive cooldown and a manual ack is
                                        required (resume<app> file or k<app> UDP command).
                  cooldown_period = 0 : -> HALF_OPEN after 2x circuit_breaker_window.
      HALF_OPEN : one trial run. A failure within circuit_breaker_window re-opens the circuit;
                  a trial that survives the window closes it (evaluated at the next failure).
*/
bool process_cooldown_ack_required(int app_index)
{
    if(app_index < 0 || app_index >= get_app_count())
    {
        return false;
    }

    const Application_t *app = &apps_get_array()[app_index];
    return app->in_cooldown && app->cooldown_period > 0 &&
           app->cooldown_manual_ack_threshold > 0 &&
           app->cooldown_count >= app->cooldown_manual_ack_threshold;
}

static void circuit_open(int app_index, long now)
{
    Application_t *app = &apps_get_array()[app_index];

    app->circuit_state = CIRCUIT_OPEN;
    app->window_start_time = now; // OPEN timestamp (HALF_OPEN after 2x window w/o cooldown)
    LOGE("Circuit OPEN for %s after %d failure(s) within %ds",
         app->name, app->failure_count, app->circuit_breaker_window);
    hook_trigger(app_index, HOOK_EVENT_CIRCUIT_OPEN);

    if(app->cooldown_period > 0)
    {
        app->in_cooldown = true;
        app->cooldown_count++;
        app->cooldown_start_time = now;
        app->cooldown_end_time = now + app->cooldown_period;

        if(process_cooldown_ack_required(app_index))
        {
            // File commands are lower-case (see filecmd.c get_file_name).
            char lname[MAX_APP_NAME_LENGTH];
            size_t k = 0;

            for(; app->name[k] != '\0' && k < sizeof(lname) - 1; k++)
            {
                lname[k] = (char)tolower((unsigned char)app->name[k]);
            }

            lname[k] = '\0';
            LOGN("Cooldown %d for %s requires manual ack: create 'resume%s' file or send 'k%s' over UDP",
                 app->cooldown_count, app->name, lname, app->name);
        }
        else
        {
            LOGN("Cooldown started for %s (count: %d, period: %ds)",
                 app->name, app->cooldown_count, app->cooldown_period);
        }

        hook_trigger(app_index, HOOK_EVENT_COOLDOWN_START);
    }
}

void process_record_failure(int app_index)
{
    Application_t *app = &apps_get_array()[app_index];

    if(app->circuit_breaker_threshold <= 0)
    {
        return;
    }

    long now = get_monotonic_time();

    if(app->circuit_state == CIRCUIT_OPEN)
    {
        return; // already open; nothing more to count
    }

    if(app->circuit_state == CIRCUIT_HALF_OPEN)
    {
        if(now - app->window_start_time < app->circuit_breaker_window)
        {
            // Trial run failed too soon: re-open.
            app->failure_count++;
            circuit_open(app_index, now);
            return;
        }

        // Trial run survived a full window: the app has recovered.
        LOGN("Circuit CLOSED for %s, trial run was stable", app->name);
        app->circuit_state = CIRCUIT_CLOSED;
        app->cooldown_count = 0;
        app->window_start_time = 0;
    }

    if(app->window_start_time == 0 || now - app->window_start_time >= app->circuit_breaker_window)
    {
        if(app->window_start_time != 0)
        {
            // A whole window passed without the circuit opening: flapping episode is over.
            app->cooldown_count = 0;
        }

        app->window_start_time = now;
        app->failure_count = 0;
    }

    app->failure_count++;

    if(app->failure_count >= app->circuit_breaker_threshold)
    {
        circuit_open(app_index, now);
    }
}

bool process_circuit_allows_restart(int app_index)
{
    Application_t *app = &apps_get_array()[app_index];

    if(app->circuit_breaker_threshold <= 0)
    {
        return true;
    }

    long now = get_monotonic_time();

    if(app->circuit_state != CIRCUIT_OPEN)
    {
        return true;
    }

    if(app->in_cooldown)
    {
        if(process_cooldown_ack_required(app_index))
        {
            LOGD("Process %s waiting for manual ack", app->name);
            return false;
        }

        if(now < app->cooldown_end_time)
        {
            LOGD("Process %s in cooldown: %lds remaining", app->name, (long)(app->cooldown_end_time - now));
            return false;
        }

        app->in_cooldown = false;
        app->cooldown_end_time = 0;
        LOGN("Cooldown expired for %s, circuit HALF_OPEN: allowing one trial restart", app->name);
    }
    else if(now - app->window_start_time >= (long)app->circuit_breaker_window * 2)
    {
        LOGN("Circuit HALF_OPEN for %s, allowing one trial restart", app->name);
    }
    else
    {
        LOGD("Circuit OPEN for %s, blocking restart", app->name);
        return false;
    }

    app->circuit_state = CIRCUIT_HALF_OPEN;
    app->failure_count = 0;
    app->window_start_time = now; // trial start
    return true;
}

void process_restart(int app_index)
{
    Application_t *apps = apps_get_array();
    Application_t *app = &apps[app_index];
    LOGD("Restarting process %s", app->name);

    if(!process_circuit_allows_restart(app_index))
    {
        return;
    }

    // Check if restart should proceed based on backoff policy
    if(!should_restart_with_backoff(app_index))
    {
        LOGD("Process %s restart delayed due to backoff policy", app->name);
        return;
    }

    if(process_is_running(app_index))
    {
        process_kill(app_index);
    }

    process_start(app_index);
    // Wait for the application to start
    int wait_time = 0;

    while(wait_time < MAX_WAIT_PROCESS_START)
    {
        sleep(1);

        if(process_is_running(app_index))
        {
            break;
        }

        wait_time++;
    }

    if(!process_is_running(app_index))
    {
        // Increment retry count on failure. The failure itself is counted for the
        // circuit-breaker when the main loop detects the dead process.
        app->retry_count++;
        app->last_failure_time = (time_t)get_monotonic_time(); // checked wrapper
        LOGE("Failed to start process %s (retry %d/%d)", app->name, app->retry_count, app->max_retries);
    }
    else
    {
        // Reset retry count on success. Circuit-breaker state is intentionally NOT reset
        // here: "process is running 1s after start" says nothing about a crash loop, and
        // resetting on it meant the circuit could never open for an app that crashes later.
        app->retry_count = 0;
        app->last_failure_time = 0;
        // Use heartbeat module to update heartbeat time
        heartbeat_update_time(app_index);
        LOGN("Process %s restarted (PID %d)", app->name, app->pid);
        hook_trigger(app_index, HOOK_EVENT_APP_RESTART);
    }
}

void process_resume(int app_index)
{
    Application_t *app = &apps_get_array()[app_index];

    LOGN("Manual ack received for %s, resuming operations", app->name);

    // Clear the anti-flap and backoff state BEFORE restarting: otherwise the still-open
    // circuit blocks the restart that the operator just asked for.
    app->in_cooldown = false;
    app->cooldown_count = 0;
    app->cooldown_start_time = 0;
    app->cooldown_end_time = 0;
    app->circuit_state = CIRCUIT_CLOSED;
    app->failure_count = 0;
    app->window_start_time = 0;
    app->retry_count = 0;
    app->last_failure_time = 0;

    process_restart(app_index);
}
