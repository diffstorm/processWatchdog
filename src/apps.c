/**
    @file apps.c
    @brief Process Watchdog Application Manager

    The Process Watchdog application manages the processes listed in the configuration file.
    It listens to a specified UDP port for heartbeat messages from these processes, which must
    periodically send their PID. If any process stops running or fails to send its PID over UDP
    within the expected interval, the Process Watchdog application will restart the process.

    The application ensures high reliability and availability by continuously monitoring and
    restarting processes as necessary. It also logs various statistics about the monitored
    processes, including start times, crash times, and heartbeat intervals.

    @date 2023-01-01
    @version 1.0
    @author by Eray Ozturk | erayozturk1@gmail.com
    @url github.com/diffstorm
    @license GPL-3 License
*/

#include "apps.h"
#include "config.h"
#include "log.h"
#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <signal.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <errno.h>

static Application_t apps[MAX_APPS]; /**< Array of Application_t structures representing applications defined in the ini file. */
static AppState_t app_state = {0};

//------------------------------------------------------------------

void print_app(int i)
{
    LOGN("## Application info [%d]", i);
    LOGN("%d- name              : %s", i, apps[i].name);
    LOGN("%d- start_delay       : %d", i, apps[i].start_delay);
    LOGN("%d- heartbeat_delay   : %d", i, apps[i].heartbeat_delay);
    LOGN("%d- heartbeat_interval: %d", i, apps[i].heartbeat_interval);
    LOGN("%d- cmd               : %s", i, apps[i].cmd);
    LOGN("%d- started           : %d", i, apps[i].started);
    LOGN("%d- first_heartbeat   : %d", i, apps[i].first_heartbeat);
    LOGN("%d- pid               : %d", i, apps[i].pid);
    LOGN("%d- last_heartbeat    : %d", i, apps[i].last_heartbeat);
}

//------------------------------------------------------------------

int find_pid(int pid)
{
    for(int i = 0; i < app_state.app_count; i++)
    {
        if(0 < apps[i].pid && pid == apps[i].pid)
        {
            return i;
        }
    }

    return -1;
}

int find_app_by_name(const char *name)
{
    if(!name || name[0] == '\0')
    {
        return -1;
    }

    for(int i = 0; i < app_state.app_count; i++)
    {
        if(0 == strncmp(apps[i].name, name, MAX_APP_NAME_LENGTH - 1))
        {
            return i;
        }
    }

    return -1;
}

int read_ini_file()
{
    // Use default ini file if not already set
    if(config_validate_file(app_state.ini_file))
    {
        LOGD("Using default ini file %s", INI_FILE);
        snprintf(app_state.ini_file, sizeof(app_state.ini_file), "%s", INI_FILE);
    }

    // Use the config module to parse the file
    return config_parse_file(app_state.ini_file, apps, MAX_APPS, &app_state);
}

bool is_ini_updated()
{
    return config_is_file_updated(app_state.ini_file, app_state.ini_last_modified_time);
}

int set_ini_file(char *path)
{
    if(config_validate_file(path))
    {
        LOGE("Invalid path");
        return 1;
    }

    snprintf(app_state.ini_file, sizeof(app_state.ini_file), "%s", path);
    LOGD("INI file set to: %s", app_state.ini_file);
    return 0;
}

int get_app_count(void)
{
    return app_state.app_count;
}

char *get_app_name(int i)
{
    return apps[i].name;
}

int get_app_pid(int i)
{
    return apps[i].pid;
}

int get_udp_port(void)
{
    return app_state.udp_port;
}

Application_t *apps_get_array(void)
{
    return apps;
}

AppState_t *apps_get_state(void)
{
    return &app_state;
}
