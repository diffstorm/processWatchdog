/**
    @file config.c
    @brief Configuration Management Module

    This module handles INI file parsing, validation, and configuration management
    for the Process Watchdog application. It provides functions to load, validate,
    and monitor configuration files.

    @date 2023-01-01
    @version 1.0
    @author by Eray Ozturk | erayozturk1@gmail.com
    @url github.com/diffstorm
    @license GPL-3 License
*/

#include "config.h"
#include "ini.h"
#include "log.h"
#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <errno.h>
#include <limits.h>

#define MAX_REBOOT_MINUTES 525600 // 1 year in minutes

static time_t config_get_file_modified_time(const char *path)
{
    struct stat attr;

    if(stat(path, &attr) != 0)
    {
        // On failure attr is uninitialized (reading st_mtime would be UB); -1 reads as
        // "changed" in config_is_file_updated (conservative, never a stale accept).
        LOGW("stat failed for %s: %s", path, strerror(errno));
        return (time_t)-1;
    }

    return attr.st_mtime;
}

/*
    inih reads fixed-size line chunks: a line longer than INI_MAX_LINE is silently split, the
    value truncated and the remainder parsed as a separate (bogus) line. For hook commands
    containing a URL the remainder even parses as "key:value" and is ignored, so the hook
    just silently never works. Reject such files loudly instead.
*/
static int config_check_line_lengths(const char *ini_path)
{
    FILE *f = fopen(ini_path, "r");

    if(!f)
    {
        return 0; // ini_parse reports the open error
    }

    char buf[INI_MAX_LINE];
    int lineno = 0;
    int rc = 0;

    while(fgets(buf, sizeof(buf), f) != NULL)
    {
        lineno++;
        size_t len = strlen(buf);

        if(len == sizeof(buf) - 1 && buf[len - 1] != '\n' && !feof(f))
        {
            LOGE("%s line %d is longer than %d characters", ini_path, lineno, INI_MAX_LINE - 3);
            rc = 1;
            break;
        }
    }

    fclose(f);
    return rc;
}

static int config_parse_hook(char (*hooks)[MAX_HOOK_CMD_LENGTH], const char *name,
                             const char *value, const char *scope)
{
    hook_event_t ev = hook_event_from_key(name);

    if(ev == HOOK_EVENT_COUNT)
    {
        return -1; // Not a hook key
    }

    if(strlen(value) >= MAX_HOOK_CMD_LENGTH)
    {
        LOGE("Invalid hook %s for %s - longer than %d characters", name, scope, MAX_HOOK_CMD_LENGTH - 1);
        return 0; // Error
    }

    snprintf(hooks[ev], MAX_HOOK_CMD_LENGTH, "%s", value);
    return 1; // Parsed
}

static int config_ini_handler(void *user, const char *section, const char *name, const char *value)
{
    // Extract apps and state from user data
    Application_t *apps = ((void **)user)[0];
    AppState_t *state = ((void **)user)[1];
    static char last_section[MAX_APP_NAME_LENGTH] = {0};
    const char *app_prefix = "app:";

    // New section detected
    if(strcmp(section, last_section) != 0)
    {
        if(strncmp(section, app_prefix, strlen(app_prefix)) == 0)
        {
            if(state->app_count < MAX_APPS)
            {
                const char *app_name = section + strlen(app_prefix);

                if(*app_name == '\0')
                {
                    LOGE("Empty app name in section header: [%s]", section);
                    return 0; // Error
                }

                // Restrict names to [A-Za-z0-9_-]: they flow into the status JSON (unescaped)
                // and into file-command filenames, so reject anything else at load time.
                for(const char *c = app_name; *c; c++)
                {
                    if(!((*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') ||
                         (*c >= '0' && *c <= '9') || *c == '_' || *c == '-'))
                    {
                        LOGE("Invalid app name [%s]: only A-Za-z0-9_- allowed", section);
                        return 0; // Error
                    }
                }

                // Reject a duplicate [app:X] rather than silently overwriting the first.
                // (Catches duplicates separated by other sections; two byte-identical headers
                // back-to-back collapse in inih before we see them, but that is not a realistic
                // hand-written config.)
                for(int j = 0; j < state->app_count; j++)
                {
                    if(strcmp(apps[j].name, app_name) == 0)
                    {
                        LOGE("Duplicate app section [%s]", section);
                        return 0; // Error
                    }
                }

                strncpy(apps[state->app_count].name, app_name, MAX_APP_NAME_LENGTH - 1);
                apps[state->app_count].name[MAX_APP_NAME_LENGTH - 1] = '\0';
                state->app_count++;
            }
            else
            {
                LOGW("MAX_APPS (%d) reached. Ignoring section [%s]", MAX_APPS, section);
            }
        }

        strncpy(last_section, section, sizeof(last_section) - 1);
        last_section[sizeof(last_section) - 1] = '\0';
    }

    // Find current app index
    int index = -1;

    if(strncmp(section, app_prefix, strlen(app_prefix)) == 0)
    {
        const char *app_name = section + strlen(app_prefix);

        for(int i = 0; i < state->app_count; i++)
        {
            if(strcmp(apps[i].name, app_name) == 0)
            {
                index = i;
                break;
            }
        }
    }

    // Process key-value pairs
    if(strcmp(section, "processWatchdog") == 0)
    {
        if(strcmp(name, "udp_port") == 0)
        {
            if(!parse_int(value, 1, 65535, &state->udp_port))
            {
                LOGE("Invalid UDP port: %s", value);
                return 0;
            }
        }
        else if(strcmp(name, "periodic_reboot") == 0)
        {
            state->periodic_reboot = REBOOT_MODE_DISABLED;
            int hour, min;

            if(sscanf(value, "%d:%d", &hour, &min) == 2)
            {
                if(hour >= 0 && hour <= 23 && min >= 0 && min <= 59)
                {
                    state->periodic_reboot = REBOOT_MODE_DAILY_TIME;
                    state->reboot_params.daily_time.hour = hour;
                    state->reboot_params.daily_time.min = min;
                    LOGN("Periodic reboot set to daily at %02d:%02d", hour, min);
                }
            }
            else
            {
                char unit = 'd';
                long interval = 0;
                char *endptr;
                interval = strtol(value, &endptr, 10);

                if(endptr != value)
                {
                    if(*endptr != '\0')
                    {
                        unit = *endptr;
                    }

                    long multiplier = 0;

                    switch(unit)
                    {
                        case 'h':
                        case 'H':
                            multiplier = 60;
                            break;

                        case 'd':
                        case 'D':
                            multiplier = 24 * 60;
                            break;

                        case 'w':
                        case 'W':
                            multiplier = 7 * 24 * 60;
                            break;

                        case 'm':
                        case 'M':
                            multiplier = 30 * 24 * 60;
                            break;

                        default:
                            break;
                    }

                    if(multiplier > 0 && interval > 0)
                    {
                        if(interval > LONG_MAX / multiplier)
                        {
                            LOGE("Reboot interval value is too large and would cause an overflow.");
                        }
                        else
                        {
                            long interval_minutes = interval * multiplier;

                            if(interval_minutes <= MAX_REBOOT_MINUTES)
                            {
                                state->periodic_reboot = REBOOT_MODE_INTERVAL;
                                state->reboot_params.interval_minutes = interval_minutes;
                                LOGN("Periodic reboot set to an interval of %ld minutes.", interval_minutes);
                            }
                            else
                            {
                                LOGW("Reboot interval of %ld minutes is too long (max is %d minutes).", interval_minutes, MAX_REBOOT_MINUTES);
                            }
                        }
                    }
                }
            }
        }
        else if(strcmp(name, "hook_timeout") == 0)
        {
            if(!parse_int(value, 1, 3600, &state->hook_timeout))
            {
                LOGE("Invalid hook_timeout: %s", value);
                return 0;
            }
        }
        else if(config_parse_hook(state->hooks, name, value, "global") == 0)
        {
            return 0;
        }
    }
    else if(index != -1)      // This is an app section we are tracking
    {
        if(strcmp(name, "start_delay") == 0)
        {
            if(!parse_int(value, 0, INT_MAX, &apps[index].start_delay))
            {
                LOGE("Invalid start_delay for app %s: %s", apps[index].name, value);
                return 0;
            }
        }
        else if(strcmp(name, "heartbeat_delay") == 0)
        {
            if(!parse_int(value, 0, INT_MAX, &apps[index].heartbeat_delay))
            {
                LOGE("Invalid heartbeat_delay for app %s: %s", apps[index].name, value);
                return 0;
            }
        }
        else if(strcmp(name, "heartbeat_interval") == 0)
        {
            if(!parse_int(value, 0, INT_MAX, &apps[index].heartbeat_interval))
            {
                LOGE("Invalid heartbeat_interval for app %s: %s", apps[index].name, value);
                return 0;
            }
        }
        else if(strcmp(name, "progress_timeout") == 0)
        {
            if(!parse_int(value, 0, INT_MAX, &apps[index].progress_timeout))
            {
                LOGE("Invalid progress_timeout for app %s: %s", apps[index].name, value);
                return 0;
            }

            // Warn about unreasonable progress timeouts
            if(apps[index].progress_timeout > 0)
            {
                if(apps[index].progress_timeout > MAX_PROGRESS_TIMEOUT_SEC) // 7 days
                {
                    LOGW("Progress timeout %ds > 7 days for %s, consider using smaller value",
                         apps[index].progress_timeout, apps[index].name);
                }

                if(apps[index].heartbeat_interval > 0 && apps[index].progress_timeout <= apps[index].heartbeat_interval)
                {
                    LOGW("Progress timeout %ds <= heartbeat interval %ds for %s, should be larger",
                         apps[index].progress_timeout, apps[index].heartbeat_interval, apps[index].name);
                }
            }
        }
        else if(strcmp(name, "max_retries") == 0)
        {
            if(!parse_int(value, 0, INT_MAX, &apps[index].max_retries))
            {
                LOGE("Invalid max_retries for app %s: %s", apps[index].name, value);
                return 0;
            }
        }
        else if(strcmp(name, "base_delay") == 0)
        {
            if(!parse_int(value, 1, INT_MAX, &apps[index].base_delay))
            {
                LOGE("Invalid base_delay for app %s: %s", apps[index].name, value);
                return 0;
            }
        }
        else if(strcmp(name, "stop_timeout") == 0)
        {
            if(!parse_int(value, 1, INT_MAX, &apps[index].stop_timeout))
            {
                LOGE("Invalid stop_timeout for app %s: %s", apps[index].name, value);
                return 0;
            }
        }
        else if(strcmp(name, "circuit_breaker_threshold") == 0)
        {
            if(!parse_int(value, 0, INT_MAX, &apps[index].circuit_breaker_threshold))
            {
                LOGE("Invalid circuit_breaker_threshold for app %s: %s", apps[index].name, value);
                return 0;
            }
        }
        else if(strcmp(name, "circuit_breaker_window") == 0)
        {
            if(!parse_int(value, 1, INT_MAX, &apps[index].circuit_breaker_window))
            {
                LOGE("Invalid circuit_breaker_window for app %s: %s", apps[index].name, value);
                return 0;
            }
        }
        else if(strcmp(name, "cooldown_period") == 0)
        {
            if(!parse_int(value, 0, INT_MAX, &apps[index].cooldown_period))
            {
                LOGE("Invalid cooldown_period for app %s: %s", apps[index].name, value);
                return 0;
            }
        }
        else if(strcmp(name, "cooldown_manual_ack_threshold") == 0)
        {
            if(!parse_int(value, 0, INT_MAX, &apps[index].cooldown_manual_ack_threshold))
            {
                LOGE("Invalid cooldown_manual_ack_threshold for app %s: %s", apps[index].name, value);
                return 0;
            }
        }
        else if(strcmp(name, "cmd") == 0)
        {
            // Reject before copying, so a too-long cmd is never stored truncated.
            if(strlen(value) >= MAX_APP_CMD_LENGTH)
            {
                LOGE("Invalid cmd for app %s - longer than %d characters", apps[index].name, MAX_APP_CMD_LENGTH);
                return 0;
            }

            snprintf(apps[index].cmd, MAX_APP_CMD_LENGTH, "%s", value);
        }
        else if(config_parse_hook(apps[index].hooks, name, value, apps[index].name) == 0)
        {
            return 0;
        }
    }

    return 1;
}



int config_validate_file(const char *ini_path)
{
    if(!ini_path || strlen(ini_path) == 0 || strlen(ini_path) >= MAX_PATH_LENGTH)
    {
        return 1;
    }

    if(!f_exist(ini_path))
    {
        return 1;
    }

    return 0;
}

bool config_is_file_updated(const char *ini_path, time_t last_modified)
{
    time_t file_last_modified_time = config_get_file_modified_time(ini_path);
    return (file_last_modified_time != last_modified);
}

int config_parse_file(const char *ini_path, Application_t *apps, int max_apps, AppState_t *state)
{
    // Initialize the application array and state
    memset(apps, 0, sizeof(Application_t) * max_apps);
    state->app_count = 0;
    state->uptime = get_uptime();
    state->udp_port = UDP_PORT;
    state->periodic_reboot = REBOOT_MODE_DISABLED;
    state->hook_timeout = HOOK_DEFAULT_TIMEOUT;
    memset(state->hooks, 0, sizeof(state->hooks));
    LOGD("Reading ini file %s", ini_path);
    // Prepare user data for the handler
    void *user_data[2] = { apps, state };

    if(config_check_line_lengths(ini_path))
    {
        LOGE("Failed to parse INI file %s", ini_path);
        return 1;
    }

    // ini_parse returns 0 on success, the line number of the first error on a handler
    // rejection (a positive value), or negative on file-open/alloc error. Treat ANY
    // non-zero result as failure — otherwise a handler that rejected a bad value (invalid
    // app name, duplicate section, out-of-range int) would be silently accepted.
    if(ini_parse(ini_path, config_ini_handler, user_data) != 0)
    {
        LOGE("Failed to parse INI file %s", ini_path);
        return 1;
    }

    // Set default values for all app parameters
    for(int i = 0; i < state->app_count; i++)
    {
        if(apps[i].max_retries <= 0)
        {
            apps[i].max_retries = 0; // 0 means backoff is disabled (current behavior)
        }

        if(apps[i].base_delay <= 0)
        {
            apps[i].base_delay = 1; // Default base delay is 1 second
        }

        if(apps[i].stop_timeout <= 0)
        {
            apps[i].stop_timeout = 10; // Default stop timeout is 10 seconds
        }

        // Do NOT reset progress_timeout here (parsed per-app above, memset to 0 for omitted
        // keys): a prior unconditional reset silently disabled stagnation detection for all.
        apps[i].last_progress_time = (time_t)get_monotonic_time();
        // Initialize retry_count and last_failure_time
        apps[i].retry_count = 0;
        apps[i].last_failure_time = 0;
        
        // Initialize circuit-breaker
        apps[i].circuit_state = CIRCUIT_CLOSED;
        apps[i].failure_count = 0;
        apps[i].window_start_time = 0;
        if(apps[i].circuit_breaker_threshold > 0 && apps[i].circuit_breaker_window == 0)
        {
            apps[i].circuit_breaker_window = 300; // Default 5 minutes
        }
        
        // Initialize cooldown
        apps[i].cooldown_count = 0;
        apps[i].in_cooldown = false;
        apps[i].cooldown_start_time = 0;
        apps[i].cooldown_end_time = 0;
    }

    // cmd is mandatory: an app with no cmd= would try to run an empty command. Reject loudly.
    for(int i = 0; i < state->app_count; i++)
    {
        if(apps[i].cmd[0] == '\0')
        {
            LOGE("App %s has no 'cmd' — refusing to start", apps[i].name);
            return 1;
        }
    }

    LOGD("%d processes have found in the ini file %s", state->app_count, ini_path);
    state->ini_last_modified_time = config_get_file_modified_time(ini_path);
    return 0;
}
