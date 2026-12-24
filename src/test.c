/**
    @file test.c
    @brief Integration / runtime checks reachable via `-t <name>`.

    These run through the built binary end-to-end (real config parsing, the app array,
    status building, heartbeat logic) — the things an operator wants to verify on a box
    and that CI gates on via `-t all`. Pure-function unit tests (parsing, backoff, JSON
    field extraction) live in the GTest suite (test/server_test.cpp), not here.

    The exit_* entries are manual supervisor fixtures (they call exit() with a specific
    code); they are intentionally excluded from `-t all`.

    @author by Eray Ozturk | erayozturk1@gmail.com
    @url github.com/diffstorm
    @license GPL-3 License
*/

#include "apps.h"
#include "config.h"
#include "filecmd.h"
#include "log.h"
#include "stats.h"
#include "utils.h"
#include "cmd.h"
#include "process.h"
#include "status.h"
#include "heartbeat.h"
#include "hook.h"
#include "ini.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define INI_TEST_LONG_LINE (INI_MAX_LINE + 100)

/* internal macros */
#define cmp(x)  if(0 == strcmp(testname, x))

// Writes a small multi-app INI to path; returns 0 on success.
static int write_sample_ini(const char *path)
{
    FILE *f = fopen(path, "w");
    if(!f)
    {
        return -1;
    }

    fprintf(f,
            "[processWatchdog]\n"
            "udp_port = 12345\n"
            "\n"
            "[app:WithProgress]\n"
            "start_delay = 5\n"
            "heartbeat_delay = 10\n"
            "heartbeat_interval = 15\n"
            "progress_timeout = 30\n"
            "cmd = /bin/true\n"
            "\n"
            "[app:Plain]\n"
            "start_delay = 5\n"
            "heartbeat_delay = 10\n"
            "heartbeat_interval = 15\n"
            "cmd = /bin/true\n");
    fclose(f);
    return 0;
}

// Asserts that a config (the given app-section body, with a [processWatchdog] header
// prepended) is REJECTED by the parser. Prints and returns 0 on failure to reject, else 1.
static int config_is_rejected(const char *label, const char *app_body)
{
    const char *path = "test_pw_reject.ini";
    FILE *f = fopen(path, "w");
    if(!f)
    {
        printf("config_parse: could not create temp ini for '%s'\n", label);
        return 0;
    }
    fprintf(f, "[processWatchdog]\nudp_port = 12345\n\n%s", app_body);
    fclose(f);

    Application_t apps[MAX_APPS];
    AppState_t state = {0};
    int rc = config_parse_file(path, apps, MAX_APPS, &state);
    remove(path);

    if(rc == 0)
    {
        printf("config_parse: invalid config '%s' was NOT rejected\n", label);
        return 0;
    }
    return 1;
}

/*
    Config parse (end-to-end): the real parser must load every app, preserve a configured
    progress_timeout (regression B1: it was reset to 0 after parse), and default it to 0 for
    apps that omit it.
*/
static int test_config_parse(void)
{
    const char *path = "test_pw_config.ini";
    if(write_sample_ini(path))
    {
        printf("config_parse: could not create temp ini\n");
        return 1;
    }

    Application_t apps[MAX_APPS];
    AppState_t state = {0};
    int rc = config_parse_file(path, apps, MAX_APPS, &state);
    remove(path);

    if(rc != 0)
    {
        printf("config_parse: parse failed (rc=%d)\n", rc);
        return 1;
    }

    int pass = 1;
    if(state.app_count != 2)
    {
        printf("config_parse: expected 2 apps, got %d\n", state.app_count);
        pass = 0;
    }

    for(int i = 0; i < state.app_count; i++)
    {
        if(0 == strcmp(apps[i].name, "WithProgress") && apps[i].progress_timeout != 30)
        {
            printf("config_parse: progress_timeout not preserved (got %d, want 30)\n",
                   apps[i].progress_timeout);
            pass = 0;
        }
        if(0 == strcmp(apps[i].name, "Plain") && apps[i].progress_timeout != 0)
        {
            printf("config_parse: omitted progress_timeout should default 0 (got %d)\n",
                   apps[i].progress_timeout);
            pass = 0;
        }
    }

    // Invalid configs must be rejected at load time, not booted with bad state:
    //  - app name outside [A-Za-z0-9_-] (would break status JSON / file-command names)
    //  - an app section with no cmd (would try to run an empty command)
    //  - a duplicate [app:X] section (would silently overwrite the first)
    pass &= config_is_rejected("bad name",
                               "[app:bad\"name]\nheartbeat_interval = 15\ncmd = /bin/true\n");
    pass &= config_is_rejected("missing cmd",
                               "[app:NoCmd]\nheartbeat_interval = 15\n");
    pass &= config_is_rejected("duplicate section",
                               "[app:Dup]\ncmd = /bin/true\n\n[app:Other]\ncmd = /bin/true\n\n"
                               "[app:Dup]\ncmd = /bin/false\n");

    // Key order independence: progress_timeout placed BEFORE heartbeat_interval must still parse
    // and preserve its configured value.
    {
        const char *order_path = "test_pw_order.ini";
        FILE *of = fopen(order_path, "w");
        if(!of)
        {
            printf("config_parse: could not create temp order ini\n");
            pass = 0;
        }
        else
        {
            fprintf(of,
                    "[processWatchdog]\n"
                    "udp_port = 12345\n"
                    "\n"
                    "[app:OrderApp]\n"
                    "progress_timeout = 10\n"
                    "heartbeat_interval = 30\n"
                    "cmd = /bin/true\n");
            fclose(of);

            Application_t oapps[MAX_APPS];
            AppState_t ostate = {0};
            int orc = config_parse_file(order_path, oapps, MAX_APPS, &ostate);
            remove(order_path);

            if(orc != 0 || ostate.app_count != 1 || oapps[0].progress_timeout != 10 || oapps[0].heartbeat_interval != 30)
            {
                printf("config_parse: key-order parse failed (rc=%d, pt=%d, hb=%d)\n",
                       orc, oapps[0].progress_timeout, oapps[0].heartbeat_interval);
                pass = 0;
            }
        }
    }

    return pass ? 0 : 1;
}

/*
    Status pipeline (end-to-end): load config, build an app's status JSON, and read it back
    with the same field reader the client uses. Guards the operator-facing status contract.
*/
static int test_status_json(void)
{
    const char *path = "test_pw_status.ini";
    if(write_sample_ini(path))
    {
        printf("status_json: could not create temp ini\n");
        return 1;
    }

    Application_t apps[MAX_APPS];
    AppState_t state = {0};
    int rc = config_parse_file(path, apps, MAX_APPS, &state);
    remove(path);

    if(rc != 0 || state.app_count < 1)
    {
        printf("status_json: config load failed\n");
        return 1;
    }

    // build_status_json reads the live app array, so publish the parsed apps into it.
    memcpy(apps_get_array(), apps, sizeof(Application_t) * state.app_count);
    *apps_get_state() = state;

    char json[256];
    if(build_status_json(0, json, sizeof(json)) <= 0)
    {
        printf("status_json: build failed\n");
        return 1;
    }

    int pass = 1;
    char v[32];
    // A not-started app must report "stopped", and the app name must round-trip.
    if(status_extract_field(json, "app", v, sizeof(v)) != 0 || 0 != strcmp(v, "WithProgress"))
    {
        printf("status_json: app field wrong ('%s')\n", v);
        pass = 0;
    }
    if(status_extract_field(json, "status", v, sizeof(v)) != 0 || 0 != strcmp(v, "stopped"))
    {
        printf("status_json: status should be 'stopped' for a not-started app (got '%s')\n", v);
        pass = 0;
    }

    // Verify find_app_by_name() against the loaded live app table.
    if(find_app_by_name("WithProgress") != 0 || find_app_by_name("Plain") != 1 ||
       find_app_by_name("NoSuchApp") != -1 || find_app_by_name("") != -1 ||
       find_app_by_name(NULL) != -1)
    {
        printf("status_json: find_app_by_name returned unexpected index\n");
        pass = 0;
    }

    return pass ? 0 : 1;
}

/*
    Heartbeat timeout (end-to-end): with a fresh heartbeat the app is healthy; once the
    interval elapses (simulated by ageing last_heartbeat) it must be reported as timed out.
*/
static int test_heartbeat_timeout(void)
{
    Application_t *app = &apps_get_array()[0];
    memset(app, 0, sizeof(*app));
    app->started = true;
    app->heartbeat_interval = 10;
    app->first_heartbeat = true; // use the regular interval, not the first-heartbeat grace

    int pass = 1;

    heartbeat_update_time(0);            // fresh heartbeat now
    if(heartbeat_is_timeout(0))
    {
        printf("heartbeat_timeout: fresh heartbeat wrongly reported as timed out\n");
        pass = 0;
    }

    // Age the last heartbeat well past the interval.
    app->last_heartbeat = (time_t)(get_monotonic_time() - (app->heartbeat_interval + 5));
    if(!heartbeat_is_timeout(0))
    {
        printf("heartbeat_timeout: aged heartbeat not reported as timed out\n");
        pass = 0;
    }

    return pass ? 0 : 1;
}

/*
    Event hooks: verifies INI parsing (global + per-app override + hook_timeout validation)
    and asynchronous throwaway-thread execution with WATCHDOG_* environment variables.
*/
static int test_hooks(void)
{
    const char *ini_path = "test_pw_hooks.ini";
    const char *out_path = "test_pw_hook.out";
    const char *global_out_path = "test_pw_hook_global.out";
    remove(out_path);
    remove(global_out_path);
    // Same disposition as the watchdog sets in udp_start() (and not inherited SIG_IGN).
    signal(SIGCHLD, SIG_DFL);

    FILE *f = fopen(ini_path, "w");
    if(!f)
    {
        printf("hooks: could not create temp ini\n");
        return 1;
    }

    // A realistic webhook one-liner longer than inih's old 200-char line limit: it used to be
    // split silently (the URL tail parsed as a bogus "key:value" line) and never ran.
    char long_hook[600];
    int lh = snprintf(long_hook, sizeof(long_hook),
                      "curl -s -m 5 -X POST https://api.example.com/bot123456789:ABCDEFGHIJKLMNOPQRSTUVWXYZ/sendMessage"
                      " -d chat_id=-1001234567890 -d text=watchdog_stop_event");
    while(lh < 400 && lh < (int)sizeof(long_hook) - 1)
    {
        long_hook[lh++] = 'x';
    }
    long_hook[lh] = '\0';

    fprintf(f,
            "[processWatchdog]\n"
            "udp_port = 12345\n"
            "hook_timeout = 5\n"
            "on_crash = echo global_crash\n"
            "on_start = printf '%%s:%%s' \"$WATCHDOG_EVENT\" \"$WATCHDOG_APP\" > %s\n"
            "\n"
            "[app:HookApp]\n"
            "start_delay = 1\n"
            "heartbeat_delay = 10\n"
            "heartbeat_interval = 10\n"
            "on_crash = printf '%%s:%%s:%%s' \"$WATCHDOG_EVENT\" \"$WATCHDOG_APP\" \"$WATCHDOG_PID\" > %s\n"
            "on_heartbeat = false\n"
            "on_stop = %s\n"
            "cmd = /bin/true\n",
            global_out_path,
            out_path,
            long_hook);
    fclose(f);

    Application_t *apps = apps_get_array();
    AppState_t *state = apps_get_state();
    int rc = config_parse_file(ini_path, apps, MAX_APPS, state);
    remove(ini_path);

    if(rc != 0)
    {
        printf("hooks: config_parse_file failed\n");
        return 1;
    }

    int pass = 1;

    if(state->hook_timeout != 5)
    {
        printf("hooks: expected hook_timeout=5, got %d\n", state->hook_timeout);
        pass = 0;
    }

    if(0 != strcmp(state->hooks[HOOK_EVENT_APP_CRASH], "echo global_crash"))
    {
        printf("hooks: global on_crash mismatch: '%s'\n", state->hooks[HOOK_EVENT_APP_CRASH]);
        pass = 0;
    }

    // Invalid hook_timeout must be rejected
    pass &= config_is_rejected("hook_timeout=0",
                               "hook_timeout = 0\n\n[app:A]\ncmd = /bin/true\n");

    // Long hook command must survive parsing intact
    if(0 != strcmp(apps[0].hooks[HOOK_EVENT_APP_STOP], long_hook))
    {
        printf("hooks: long on_stop hook truncated (%zu of %zu chars)\n",
               strlen(apps[0].hooks[HOOK_EVENT_APP_STOP]), strlen(long_hook));
        pass = 0;
    }

    // A line longer than the INI line limit must be rejected, not silently split
    {
        static char body[INI_TEST_LONG_LINE + 64];
        int n = snprintf(body, sizeof(body), "[app:A]\ncmd = /bin/true\non_crash = echo ");
        while(n < INI_TEST_LONG_LINE)
        {
            body[n++] = 'y';
        }
        body[n++] = '\n';
        body[n] = '\0';
        pass &= config_is_rejected("over-long line", body);
    }

    int failed_before = hook_failed_count();
    // Out-of-bounds triggers must be harmless no-ops
    hook_trigger(-1, HOOK_EVENT_APP_CRASH);
    hook_trigger(0, HOOK_EVENT_COUNT);

    // Trigger per-app override (on_crash), global fallback (on_start), and failing hook (on_heartbeat)
    apps[0].pid = 4242;
    hook_trigger(0, HOOK_EVENT_APP_CRASH);
    hook_trigger(0, HOOK_EVENT_APP_START);
    hook_trigger(0, HOOK_EVENT_HEARTBEAT);

    // Wait up to 2 seconds for throwaway threads to finish
    for(int attempt = 0; attempt < 40; attempt++)
    {
        if(f_exist(out_path) && f_exist(global_out_path) && hook_active_count() == 0)
        {
            break;
        }
        usleep(50000);
    }

    char buf[128] = {0};

    // The failing hook (on_heartbeat = false) must be observed as a failure: this needs a
    // real exit status, which was lost while SIGCHLD was ignored (auto-reaped children).
    if(hook_failed_count() != failed_before + 1)
    {
        printf("hooks: expected 1 failed hook, got %d\n", hook_failed_count() - failed_before);
        pass = 0;
    }
    FILE *out = fopen(out_path, "r");
    if(!out)
    {
        printf("hooks: hook output file was not created\n");
        pass = 0;
    }
    else
    {
        size_t n = fread(buf, 1, sizeof(buf) - 1, out);
        buf[n] = '\0';
        fclose(out);

        if(0 != strcmp(buf, "crash:HookApp:4242"))
        {
            printf("hooks: unexpected hook output '%s' (want 'crash:HookApp:4242')\n", buf);
            pass = 0;
        }
    }

    FILE *gout = fopen(global_out_path, "r");
    if(!gout)
    {
        printf("hooks: global fallback hook output file was not created\n");
        pass = 0;
    }
    else
    {
        size_t n = fread(buf, 1, sizeof(buf) - 1, gout);
        buf[n] = '\0';
        fclose(gout);

        if(0 != strcmp(buf, "start:HookApp"))
        {
            printf("hooks: unexpected global fallback output '%s' (want 'start:HookApp')\n", buf);
            pass = 0;
        }
    }

    return pass ? 0 : 1;
}

/*
    Anti-flap state machine: failures open the circuit, the circuit starts a cooldown (the
    on_circuit_open / on_cooldown_start paths that were unreachable before), cooldown expiry
    allows one trial, a failed trial re-opens it, the Nth cooldown requires a manual ack, and
    a trial that survives a whole window closes the circuit again.
*/
#define AF_CHECK(cond, ...) do { if(!(cond)) { printf("anti_flap: " __VA_ARGS__); printf("\n"); pass = 0; } } while(0)

static int test_anti_flap(void)
{
    Application_t *apps = apps_get_array();
    AppState_t *state = apps_get_state();
    memset(apps, 0, sizeof(Application_t) * MAX_APPS);
    memset(state, 0, sizeof(AppState_t)); // no hooks configured
    state->app_count = 1;
    snprintf(apps[0].name, sizeof(apps[0].name), "FlapApp");
    apps[0].circuit_breaker_threshold = 3;
    apps[0].circuit_breaker_window = 300;
    apps[0].cooldown_period = 120;
    apps[0].cooldown_manual_ack_threshold = 2;

    Application_t *a = &apps[0];
    int pass = 1;

    // Below the threshold: still closed, restarts allowed.
    process_record_failure(0);
    process_record_failure(0);
    AF_CHECK(a->circuit_state == CIRCUIT_CLOSED && a->failure_count == 2, "expected CLOSED with 2 failures");
    AF_CHECK(process_circuit_allows_restart(0), "restart must be allowed while CLOSED");

    // Threshold reached: open + cooldown #1.
    process_record_failure(0);
    AF_CHECK(a->circuit_state == CIRCUIT_OPEN, "circuit should be OPEN (state %d)", (int)a->circuit_state);
    AF_CHECK(a->in_cooldown && a->cooldown_count == 1, "cooldown #1 should have started");
    AF_CHECK(!process_cooldown_ack_required(0), "cooldown #1 must not require manual ack yet");
    AF_CHECK(!process_circuit_allows_restart(0), "restart must be blocked during cooldown");

    // Extra failures while open are not counted again.
    process_record_failure(0);
    AF_CHECK(a->cooldown_count == 1, "failure while OPEN must not start another cooldown");

    // Cooldown expiry -> HALF_OPEN trial.
    a->cooldown_end_time = (time_t)(get_monotonic_time() - 1);
    AF_CHECK(process_circuit_allows_restart(0), "restart must be allowed after cooldown expiry");
    AF_CHECK(a->circuit_state == CIRCUIT_HALF_OPEN && !a->in_cooldown, "expected HALF_OPEN after cooldown");

    // Trial fails quickly -> OPEN again, cooldown #2 which requires a manual ack.
    process_record_failure(0);
    AF_CHECK(a->circuit_state == CIRCUIT_OPEN && a->cooldown_count == 2, "failed trial should re-open (cooldown #2)");
    AF_CHECK(process_cooldown_ack_required(0), "cooldown #2 must report manual ack required");
    a->cooldown_end_time = (time_t)(get_monotonic_time() - 1);
    AF_CHECK(!process_circuit_allows_restart(0), "cooldown #2 must wait for manual ack");

    char json[256];
    char v[16];
    AF_CHECK(build_status_json(0, json, sizeof(json)) > 0 &&
             status_extract_field(json, "ack_required", v, sizeof(v)) == 0 && 0 == strcmp(v, "true"),
             "status must report ack_required=true");

    // Manual ack (state part of process_resume, without forking a process).
    a->in_cooldown = false;
    a->cooldown_count = 0;
    a->circuit_state = CIRCUIT_CLOSED;
    a->failure_count = 0;
    a->window_start_time = 0;
    AF_CHECK(process_circuit_allows_restart(0), "restart must be allowed after manual ack");

    // Without cooldown: OPEN -> HALF_OPEN after 2x window; a trial that survives the window
    // closes the circuit on the next failure.
    a->cooldown_period = 0;
    for(int k = 0; k < 3; k++)
    {
        process_record_failure(0);
    }
    AF_CHECK(a->circuit_state == CIRCUIT_OPEN && !a->in_cooldown, "expected OPEN without cooldown");
    AF_CHECK(!process_circuit_allows_restart(0), "restart must be blocked while OPEN");
    a->window_start_time = (time_t)(get_monotonic_time() - 2 * a->circuit_breaker_window);
    AF_CHECK(process_circuit_allows_restart(0) && a->circuit_state == CIRCUIT_HALF_OPEN, "expected HALF_OPEN after 2x window");
    a->window_start_time = (time_t)(get_monotonic_time() - a->circuit_breaker_window);
    process_record_failure(0);
    AF_CHECK(a->circuit_state == CIRCUIT_CLOSED && a->failure_count == 1, "stable trial should close the circuit");

    memset(apps, 0, sizeof(Application_t) * MAX_APPS);
    memset(state, 0, sizeof(AppState_t));
    return pass ? 0 : 1;
}

/*
    File commands: create, check, remove lifecycle for start/stop/restart/resume and
    one-shot filecmd_exists().
*/
static int test_filecmd(void)
{
    Application_t *apps = apps_get_array();
    AppState_t *state = apps_get_state();
    memset(apps, 0, sizeof(Application_t) * MAX_APPS);
    memset(state, 0, sizeof(AppState_t));
    state->app_count = 1;
    snprintf(apps[0].name, sizeof(apps[0].name), "FcApp");

    int pass = 1;
    filecmd_remove_start(0);
    filecmd_remove_stop(0);
    filecmd_remove_restart(0);
    filecmd_remove_resume(0);

    filecmd_create_start(0);
    filecmd_create_stop(0);
    filecmd_create_restart(0);
    filecmd_create_resume(0);

    if(!filecmd_start(0) || !filecmd_stop(0) || !filecmd_restart(0) || !filecmd_resume(0))
    {
        printf("filecmd: created command files were not detected\n");
        pass = 0;
    }

    filecmd_remove_start(0);
    filecmd_remove_stop(0);
    filecmd_remove_restart(0);
    filecmd_remove_resume(0);

    if(filecmd_start(0) || filecmd_stop(0) || filecmd_restart(0) || filecmd_resume(0))
    {
        printf("filecmd: removed command files still detected\n");
        pass = 0;
    }

    const char *oneshot = "test_pw_oneshot_cmd";
    f_create(oneshot);
    if(!filecmd_exists(oneshot))
    {
        printf("filecmd: filecmd_exists did not detect created file\n");
        pass = 0;
    }
    if(filecmd_exists(oneshot))
    {
        printf("filecmd: filecmd_exists did not delete file on first check\n");
        pass = 0;
    }

    return pass ? 0 : 1;
}

/*
    Stats module: exercises /proc/<pid>/stat CPU reading, /proc/<pid>/status RSS reading,
    binary raw file round-trip (including the last slot MAX_APPS-1 to guard against OOB),
    and human-readable log generation.
*/
static int test_stats(void)
{
    const char *app_name = "StatsApp";
    const char *raw_file = "stats_StatsApp.raw";
    const char *log_file = "stats_StatsApp.log";
    const int idx = MAX_APPS - 1;
    int pass = 1;

    remove(raw_file);
    remove(log_file);

    // First read initializes magic and creates raw file.
    stats_read_from_file(idx, app_name);
    stats_started_at(idx);
    stats_update_first_heartbeat_time(idx, 3);
    stats_update_heartbeat_time(idx, 5);
    stats_update_memory_usage(idx, getpid());

    if(stats_get_memory_kb(idx) == 0)
    {
        printf("stats: expected non-zero VmRSS for self PID\n");
        pass = 0;
    }

    // Two CPU samples: first establishes baseline, second computes elapsed delta.
    stats_update_cpu_usage(idx, getpid());
    usleep(10000);
    stats_update_cpu_usage(idx, getpid());

    size_t mem_before = stats_get_memory_kb(idx);
    stats_write_to_file(idx, app_name);
    stats_print_to_file(idx, app_name);

    if(!f_exist(raw_file) || !f_exist(log_file))
    {
        printf("stats: expected stats raw and log files to exist\n");
        pass = 0;
    }

    // Round-trip read back from disk (also validates no OOB write at MAX_APPS - 1).
    stats_read_from_file(idx, app_name);
    if(stats_get_memory_kb(idx) != mem_before)
    {
        printf("stats: memory_kb did not round-trip (%zu vs %zu)\n",
               stats_get_memory_kb(idx), mem_before);
        pass = 0;
    }

    remove(raw_file);
    remove(log_file);
    return pass ? 0 : 1;
}

/*
    Process lifecycle: real fork/exec/verify/kill/reap for both graceful SIGTERM and
    SIGTERM-ignoring (SIGKILL fallback) children. Guards Faz 4 refactoring.
*/
static int test_process_lifecycle(void)
{
    Application_t *apps = apps_get_array();
    AppState_t *state = apps_get_state();
    memset(apps, 0, sizeof(Application_t) * MAX_APPS);
    memset(state, 0, sizeof(AppState_t));
    state->app_count = 1;
    signal(SIGCHLD, SIG_DFL);

    int pass = 1;

    // Case 1: Graceful SIGTERM termination and zombie reaping.
    snprintf(apps[0].name, sizeof(apps[0].name), "SleepApp");
    snprintf(apps[0].cmd, sizeof(apps[0].cmd), "/bin/sleep 30");
    apps[0].stop_timeout = 3;

    process_start(0);
    if(!process_is_started(0) || apps[0].pid <= 0 || apps[0].start_time == 0 || !process_is_running(0))
    {
        printf("process_lifecycle: graceful child failed to start (started=%d pid=%d start_time=%lu)\n",
               apps[0].started, apps[0].pid, apps[0].start_time);
        pass = 0;
    }
    else
    {
        pid_t old_pid = (pid_t)apps[0].pid;
        process_kill(0);

        if(process_is_started(0) || apps[0].pid != 0 || apps[0].start_time != 0 || process_is_running(0))
        {
            printf("process_lifecycle: graceful child state not cleared after kill\n");
            pass = 0;
        }

        int wstatus = 0;
        pid_t wrc = waitpid(old_pid, &wstatus, WNOHANG);
        if(!(wrc < 0 && errno == ECHILD))
        {
            printf("process_lifecycle: graceful child (PID %d) was not reaped (waitpid=%d errno=%d)\n",
                   old_pid, (int)wrc, errno);
            pass = 0;
        }
    }

    // Case 2: Stubborn child ignoring SIGTERM must be killed by SIGKILL fallback and reaped.
    const char *script_path = "./test_pw_ignore_term.sh";
    FILE *sf = fopen(script_path, "w");
    if(!sf)
    {
        printf("process_lifecycle: could not create temp script\n");
        pass = 0;
    }
    else
    {
        // SIG_IGN for SIGTERM is preserved across exec (POSIX), so sleep inherits it with no extra child.
        fprintf(sf, "#!/bin/sh\ntrap '' TERM\nexec sleep 10\n");
        fclose(sf);
        chmod(script_path, 0700);

        memset(&apps[0], 0, sizeof(apps[0]));
        snprintf(apps[0].name, sizeof(apps[0].name), "StubbornApp");
        snprintf(apps[0].cmd, sizeof(apps[0].cmd), "%s", script_path);
        apps[0].stop_timeout = 1;

        process_start(0);
        // Give /bin/sh a brief moment to execute `trap '' TERM` before SIGTERM arrives.
        usleep(150000);

        if(!process_is_started(0) || apps[0].pid <= 0 || !process_is_running(0))
        {
            printf("process_lifecycle: stubborn child failed to start\n");
            pass = 0;
        }
        else
        {
            pid_t old_pid = (pid_t)apps[0].pid;
            process_kill(0);

            if(process_is_started(0) || apps[0].pid != 0 || process_is_running(0))
            {
                printf("process_lifecycle: stubborn child not terminated by SIGKILL fallback\n");
                pass = 0;
            }

            int wstatus = 0;
            pid_t wrc = waitpid(old_pid, &wstatus, WNOHANG);
            if(!(wrc < 0 && errno == ECHILD))
            {
                printf("process_lifecycle: stubborn child (PID %d) was not reaped\n", old_pid);
                pass = 0;
            }
        }

        remove(script_path);
    }

    memset(apps, 0, sizeof(Application_t) * MAX_APPS);
    memset(state, 0, sizeof(AppState_t));
    return pass ? 0 : 1;
}

/*
    Hook timeout: verifies a hung hook script is killed after hook_timeout seconds,
    counted as failed, and leaves no active hook threads behind.
*/
static int test_hook_timeout(void)
{
    Application_t *apps = apps_get_array();
    AppState_t *state = apps_get_state();
    memset(apps, 0, sizeof(Application_t) * MAX_APPS);
    memset(state, 0, sizeof(AppState_t));
    state->app_count = 1;
    state->hook_timeout = 1;
    snprintf(apps[0].name, sizeof(apps[0].name), "HookTimeoutApp");
    snprintf(apps[0].hooks[HOOK_EVENT_APP_CRASH], MAX_HOOK_CMD_LENGTH, "sleep 10");
    signal(SIGCHLD, SIG_DFL);

    int failed_before = hook_failed_count();
    hook_trigger(0, HOOK_EVENT_APP_CRASH);

    bool idle = hook_wait_idle(4000);
    usleep(50000); // allow detached thread to finish unwinding

    int pass = 1;
    if(!idle || hook_active_count() != 0)
    {
        printf("hook_timeout: hung hook did not finish within timeout (idle=%d active=%d)\n",
               idle, hook_active_count());
        pass = 0;
    }
    if(hook_failed_count() != failed_before + 1)
    {
        printf("hook_timeout: expected failed count +1, got +%d\n",
               hook_failed_count() - failed_before);
        pass = 0;
    }

    memset(apps, 0, sizeof(Application_t) * MAX_APPS);
    memset(state, 0, sizeof(AppState_t));
    return pass ? 0 : 1;
}

// --- Supervisor fixtures: exit with a specific code (manual use; not part of `-t all`) ---

static void test_exit_normal(void)  { printf("Exit normal\n");  exit(EXIT_NORMALLY); }
static void test_exit_crash(void)   { printf("Exit crash\n");   exit(EXIT_CRASHED); }
static void test_exit_restart(void) { printf("Exit restart\n"); exit(EXIT_RESTART); }
static void test_exit_reboot(void)  { printf("Exit reboot\n");  exit(EXIT_REBOOT); }
static void test_exit_unknown(void) { printf("Exit unknown\n"); exit(123); }

/* Table of automated integration tests: each returns 0 on pass. Run individually or via "all". */
typedef int (*test_fn_t)(void);
static const struct { const char *name; test_fn_t fn; } integration_tests[] =
{
    { "config_parse",      test_config_parse },
    { "status_json",       test_status_json },
    { "heartbeat_timeout", test_heartbeat_timeout },
    { "hooks",             test_hooks },
    { "anti_flap",         test_anti_flap },
    { "filecmd",           test_filecmd },
    { "stats",             test_stats },
    { "process_lifecycle", test_process_lifecycle },
    { "hook_timeout",      test_hook_timeout },
};

// Runs one integration test by name; prints PASS/FAIL. Returns 0 pass / 1 fail / -1 not found.
static int run_integration_test(const char *name)
{
    for(size_t i = 0; i < sizeof(integration_tests) / sizeof(integration_tests[0]); i++)
    {
        if(0 == strcmp(name, integration_tests[i].name))
        {
            int rc = integration_tests[i].fn();
            printf("%s: %s\n", integration_tests[i].name, rc == 0 ? "PASS" : "FAIL");
            return rc == 0 ? 0 : 1;
        }
    }

    return -1;
}

/*
    Runs a test by name and returns a process exit status: 0 = pass, non-zero = fail, so the
    caller (main) can propagate it to CI. "all" runs every automated integration test.
*/
int test(char *testname)
{
    if(0 == strlen(testname))
    {
        printf("Invalid testname!\n");
        return 1;
    }

    printf("\nTest: %s\n", testname);

    if(0 == strcmp(testname, "all"))
    {
        int failures = 0;

        for(size_t i = 0; i < sizeof(integration_tests) / sizeof(integration_tests[0]); i++)
        {
            failures += run_integration_test(integration_tests[i].name);
        }

        printf("Test finished: %d failure(s)\n", failures);
        return failures == 0 ? 0 : 1;
    }

    int rc = run_integration_test(testname);
    if(rc >= 0)
    {
        printf("Test finished\n");
        return rc;
    }

    // Supervisor fixtures (exit with a specific code; not part of `-t all`).
    cmp("exit_normal")  { test_exit_normal(); }
    cmp("exit_crash")   { test_exit_crash(); }
    cmp("exit_restart") { test_exit_restart(); }
    cmp("exit_reboot")  { test_exit_reboot(); }
    cmp("exit_unknown") { test_exit_unknown(); }

    printf("Unknown test: %s\n", testname);
    return 1;
}
