/**
    @file cmd.c
    @brief Network Command Parsing Module

    This module handles parsing of commands received over network protocols
    (UDP/TCP) for the Process Watchdog application. It provides functions to
    parse and identify different types of network commands.

    The heartbeat format supports:
    - p<pid>          : Standard liveness heartbeat (e.g., p12345)
    - p<pid>+         : Liveness + progress signal (e.g., p12345+)

    The '+' suffix indicates the process just completed a unit of work.

    @date 2023-01-01
    @version 1.0
    @author by Eray Ozturk | erayozturk1@gmail.com
    @url github.com/diffstorm
    @license GPL-3 License
*/

#include "cmd.h"
#include "log.h"
#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <limits.h>

static void copy_bounded_name(char *dst, const char *data, int length)
{
    int max_len = length - 1;

    if(max_len > MAX_APP_NAME_LENGTH - 1)
    {
        max_len = MAX_APP_NAME_LENGTH - 1;
    }

    int i = 0;

    for(; i < max_len && data[1 + i] != '\0'; i++)
    {
        dst[i] = data[1 + i];
    }

    dst[i] = '\0';
}

net_command_t cmd_parse_network(const char *data, int length)
{
    net_command_t cmd = {0};
    cmd.type = NET_CMD_UNKNOWN;
    cmd.pid = 0;
    cmd.app_name[0] = '\0';
    cmd.has_progress_flag = false;

    if(!data || length <= 0)
    {
        return cmd;
    }

    switch(data[0])
    {
        case 'p':
        {
            int cnt;
            int n = parse_number(data, length, &cnt);
            LOGD("Heartbeat command received from pid %d : %.*s", n, length, data);

            if(0 < n && INT32_MAX > n)
            {
                cmd.type = NET_CMD_HEARTBEAT;
                cmd.pid = n;

                if(cnt < length && data[cnt] == '+')
                {
                    cmd.has_progress_flag = true;
                }
            }
            else
            {
                LOGE("Invalid pid received, pid %d : %.*s", n, length, data);
                cmd.type = NET_CMD_UNKNOWN;
            }
        }
        break;

        case 'a': // stArt : a<name> e.g. aBot
        {
            LOGD("Start command received: %.*s", length, data);
            cmd.type = NET_CMD_START;
            copy_bounded_name(cmd.app_name, data, length);
        }
        break;

        case 'o': // stOp : o<name> e.g. oBot
        {
            LOGD("Stop command received: %.*s", length, data);
            cmd.type = NET_CMD_STOP;
            copy_bounded_name(cmd.app_name, data, length);
        }
        break;

        case 'r': // Restart : r<name> e.g. rBot
        {
            LOGD("Restart command received: %.*s", length, data);
            cmd.type = NET_CMD_RESTART;
            copy_bounded_name(cmd.app_name, data, length);
        }
        break;

        case 's': // Status : s<name> e.g. sBot
        {
            LOGD("Status command received: %.*s", length, data);
            cmd.type = NET_CMD_STATUS;
            copy_bounded_name(cmd.app_name, data, length);
        }
        break;

        case 'k': // resume (manual cooldown ack) : k<name> e.g. kBot
        {
            LOGD("Resume command received: %.*s", length, data);
            cmd.type = NET_CMD_RESUME;
            copy_bounded_name(cmd.app_name, data, length);
        }
        break;

        default:
        {
            const int max_bytes = MAX_APP_NAME_LENGTH;
            const int max_length = max_bytes * 3;
            char hexStr[max_length];
            memset(hexStr, 0, sizeof(hexStr));
            int safe_length = length;

            if(safe_length > max_bytes)
            {
                safe_length = max_bytes;
            }

            for(int i = 0; i < safe_length; i++)
            {
                snprintf(&hexStr[i * 3], sizeof(hexStr) - (i * 3), "%02X ", (unsigned char)data[i]);
            }

            char printableStr[max_bytes + 1];
            memset(printableStr, 0, sizeof(printableStr));

            for(int i = 0; i < safe_length; i++)
            {
                printableStr[i] = (data[i] >= 32 && data[i] < 127) ? data[i] : '.';
            }

            LOGE("Unknown command received : %s | %s", printableStr, hexStr);
            cmd.type = NET_CMD_UNKNOWN;
        }
        break;
    }

    return cmd;
}
