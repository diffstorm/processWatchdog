/**
    @file utils.c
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

#include "utils.h"

char *pstrcpy(char *s1, const char *s2)
{
    char *dst = s1;
    const char *src = s2;
    unsigned int len = 0;

    while((*dst++ = *src++) != '\0')
    {
        len++;
    }

    return s1 + len;
}

long get_uptime()
{
    struct sysinfo s_info;

    if(sysinfo(&s_info) != 0)
    {
        // s_info is uninitialized on failure; return 0 rather than read it (UB).
        fprintf(stderr, "sysinfo failed: %s\n", strerror(errno));
        return 0;
    }

    return s_info.uptime;
}

/**
    @brief Gets the monotonic time in seconds.
    @return Monotonic time in seconds.
*/
long get_monotonic_time(void)
{
    struct timespec ts;

    if(clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
    {
        // ts is uninitialized on failure; return 0 (as time_ms() does) rather than read it
        // (UB). CLOCK_MONOTONIC does not fail in practice with a valid timespec.
        fprintf(stderr, "clock_gettime(CLOCK_MONOTONIC) failed: %s\n", strerror(errno));
        return 0;
    }

    return ts.tv_sec;
}

bool parse_proc_stat_line(const char *line, proc_stat_t *out)
{
    if(!line || !out)
    {
        return false;
    }

    memset(out, 0, sizeof(*out));
    // Field 2 (comm) is enclosed in parentheses and may contain spaces or ')'.
    // Find the last ')' so fields 3..22 follow cleanly.
    const char *ptr = strrchr(line, ')');

    if(ptr == NULL)
    {
        return false;
    }

    ptr++; // advance past ')'

    for(int field = 3; field <= 22; field++)
    {
        while(*ptr == ' ')
        {
            ptr++;
        }

        if(*ptr == '\0' || *ptr == '\n')
        {
            return false;
        }

        if(field >= 14 && field <= 17)
        {
            if(*ptr == '-')
            {
                return false;
            }

            errno = 0;
            char *end = NULL;
            unsigned long long val = strtoull(ptr, &end, 10);

            if(errno != 0 || end == ptr || (*end != ' ' && *end != '\0' && *end != '\n'))
            {
                return false;
            }

            if(field == 14)
            {
                out->utime = val;
            }
            else if(field == 15)
            {
                out->stime = val;
            }
            else if(field == 16)
            {
                out->cutime = val;
            }
            else
            {
                out->cstime = val;
            }

            ptr = end;
        }
        else if(field == 22)
        {
            if(*ptr == '-')
            {
                return false;
            }

            errno = 0;
            char *end = NULL;
            unsigned long val = strtoul(ptr, &end, 10);

            if(errno != 0 || end == ptr || (*end != ' ' && *end != '\0' && *end != '\n'))
            {
                return false;
            }

            out->start_time = val;
            return true;
        }
        else
        {
            while(*ptr != ' ' && *ptr != '\0' && *ptr != '\n')
            {
                ptr++;
            }
        }
    }

    return false;
}

bool read_proc_stat(pid_t pid, proc_stat_t *out)
{
    if(pid <= 0 || !out)
    {
        return false;
    }

    char path[64];
    char buffer[1024];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    FILE *fp = fopen(path, "r");

    if(fp == NULL)
    {
        return false;
    }

    size_t bytes_read = fread(buffer, 1, sizeof(buffer) - 1, fp);
    fclose(fp);

    if(bytes_read == 0)
    {
        return false;
    }

    buffer[bytes_read] = '\0';
    return parse_proc_stat_line(buffer, out);
}

/**
    @brief Gets the process start time from /proc/<pid>/stat in clock ticks since boot.

    According to proc(5), field 22 in /proc/<pid>/stat is the process start time
    in clock ticks since system boot.

    @param pid Process ID to query.
    @return Process start time in clock ticks since boot, or 0 on error.
*/
unsigned long get_process_start_time(pid_t pid)
{
    proc_stat_t st;
    return read_proc_stat(pid, &st) ? st.start_time : 0;
}

void delay_ms(int ms)
{
    if(ms > 1000)
    {
        sleep(ms / 1000);
    }
    else
    {
        usleep(ms * 1000);
    }
}

void delay(int sec)
{
    delay_ms(sec * 1000);
}

clk_t time_ms(void)
{
    struct timespec now;

    if(clock_gettime(CLOCK_MONOTONIC, &now))
    {
        return 0;
    }

    return (clk_t)((now.tv_sec * 1000) + (now.tv_nsec / 1e6));
}

clk_t elapsed_ms(clk_t clk)
{
    clk_t c = time_ms();
    return (c - clk);
}

void run_command(char *command)
{
    char *token;
    char *argv[1024] = {NULL};
    int i = 0;
    token = strtok(command, " ");

    while(token != NULL && i < (int)(sizeof(argv) / sizeof(argv[0])) - 1)
    {
        argv[i++] = token;
        token = strtok(NULL, " ");
    }

    argv[i] = NULL;

    if(argv[0] == NULL)
    {
        return;
    }

    execv(argv[0], argv);
    perror("execv");
}

void f_rename(const char *fromfilename, const char *tofilename)
{
    int ret = rename(fromfilename, tofilename);

    if(ret != 0)
    {
        fprintf(stderr, "Cannot rename file %s: %s\n",
                fromfilename, strerror(errno));
    }
}

bool f_exist(const char *filename)
{
    struct stat st;
    return (stat(filename, &st) == 0);
}

int f_size(const char *filename)
{
    struct stat st;

    if(stat(filename, &st) == 0)
    {
        return (int)st.st_size;
    }

    fprintf(stderr, "Cannot determine size of %s: %s\n",
            filename, strerror(errno));
    return -1;
}

int f_read(const char *filename, char *buf, size_t size)
{
    size_t len = 0;
    FILE *fp = fopen(filename, "r");

    if(fp != NULL)
    {
        len = fread(buf, sizeof(char), size, fp);

        if(ferror(fp) != 0 || len != size)
        {
            fprintf(stderr, "Error reading file %s: %s\n",
                    filename, strerror(errno));
        }

        fclose(fp);
    }

    return (int)len;
}

int f_write(const char *filename, char *buf, size_t size)
{
    size_t len = 0;
    FILE *fp = fopen(filename, "w");

    if(fp != NULL)
    {
        len = fwrite(buf, sizeof(char), size, fp);

        if(ferror(fp) != 0 || len != size)
        {
            fprintf(stderr, "Error writing into file %s: %s\n",
                    filename, strerror(errno));
        }

        fclose(fp);
    }

    return (int)len;
}

void f_create(const char *filename)
{
    FILE *fp = fopen(filename, "w");

    if(fp != NULL)
    {
        if(ferror(fp) != 0)
        {
            fprintf(stderr, "Error creating file %s: %s\n",
                    filename, strerror(errno));
        }

        fclose(fp);
    }
}

void f_remove(const char *filename)
{
    if(remove(filename) != 0)
    {
        fprintf(stderr, "File %s not deleted: %s\n",
                filename, strerror(errno));
    }
}

char *sgets(char *s, int n, const char **strp)
{
    if(**strp == '\0')
    {
        return NULL;
    }

    int i;

    for(i = 0; i < n - 1; ++i, ++(*strp))
    {
        s[i] = **strp;

        if(**strp == '\0')
        {
            break;
        }

        if(**strp == '\n')
        {
            s[i + 1] = '\0';
            ++(*strp);
            break;
        }
    }

    if(i == n - 1)
    {
        s[i] = '\0';
    }

    return s;
}

unsigned short crc16(const unsigned char *data_p, unsigned char length)
{
    unsigned char x;
    unsigned short crc = 0xFFFF;

    while(length--)
    {
        x = crc >> 8 ^ *data_p++;
        x ^= x >> 4;
        crc = (crc << 8) ^ ((unsigned short)(x << 12)) ^ ((unsigned short)(x << 5)) ^ ((unsigned short)x);
    }

    return crc;
}

void *findin(void *haystack, size_t haystacksize, void *needle, size_t needlesize)
{
    unsigned char *hptr = (unsigned char *)haystack;
    unsigned char *nptr = (unsigned char *)needle;
    unsigned int i;

    /* Check sizes */
    if(needlesize > haystacksize)
    {
        /* Needle is greater than haystack = nothing in memory */
        return 0;
    }

    /* Check if same length */
    if(haystacksize == needlesize)
    {
        if(memcmp(hptr, nptr, needlesize) == 0)
        {
            return hptr;
        }

        return 0;
    }

    /* Set haystack size pointers */
    haystacksize -= needlesize;

    /* Go through entire memory */
    for(i = 0; i < haystacksize; i++)
    {
        /* Check memory match */
        if(memcmp(&hptr[i], nptr, needlesize) == 0)
        {
            return &hptr[i];
        }
    }

    return 0;
}

int parse_number(const char *ptr, int length, int *cnt)
{
    char minus = 0;
    int i = 0;
    int sum = 0;

    /* Skip leading non-digits, bounded by length and NUL (else a digit-less datagram reads
       past the buffer); unsigned-char cast because isdigit() on a negative char is UB. */
    while(i < length && *ptr != '\0' && !isdigit((unsigned char)*ptr) && *ptr != '-')
    {
        ptr++;
        i++;
    }

    /* Check for minus character */
    if(i < length && *ptr == '-')
    {
        minus = 1;
        ptr++;
        i++;
    }

    /* Parse digits (length checked before the deref). Clamp at INT32_MAX rather than let
       sum = 10*sum + d overflow (signed overflow is UB) on a long digit run from untrusted UDP. */
    while(i < length && isdigit((unsigned char)*ptr))
    {
        int digit = *ptr - '0';

        if(sum > (INT32_MAX - digit) / 10)
        {
            sum = INT32_MAX;
        }
        else
        {
            sum = 10 * sum + digit;
        }

        ptr++;
        i++;
    }

    /* Save number of characters used for number */
    if(cnt != NULL)
    {
        *cnt = i;
    }

    /* Minus detected */
    if(minus)
    {
        return 0 - sum;
    }

    /* Return number */
    return sum;
}

bool parse_int(const char *ptr, int min_val, int max_val, int *result)
{
    char *endptr;
    errno = 0;
    long tmp = strtol(ptr, &endptr, 10);

    if(errno != 0 || *endptr != '\0' || tmp < min_val || tmp > max_val)
    {
        return false;
    }

    *result = (int)tmp;
    return true;
}

char *format_timestamp(time_t t, char *buf, size_t len, const char *fallback)
{
    if(!buf || len == 0)
    {
        return buf;
    }

    struct tm tm_buf;

    // localtime_r + NULL guard (a bad time_t must not reach strftime)
    if(t > 0 && localtime_r(&t, &tm_buf) != NULL)
    {
        if(strftime(buf, len, "%Y-%m-%d %H:%M:%S", &tm_buf) == 0)
        {
            buf[0] = '\0';
        }
    }
    else if(fallback != NULL)
    {
        snprintf(buf, len, "%s", fallback);
    }
    else
    {
        buf[0] = '\0';
    }

    return buf;
}

char *timestamp(char *ts, int len)
{
    return format_timestamp(time(NULL), ts, len > 0 ? (size_t)len : 0, NULL);
}

char *humansize(uint64_t bytes, char *sz, int len)
{
    char *suffix[] = {"B", "KB", "MB", "GB", "TB"};
    char length = sizeof(suffix) / sizeof(suffix[0]);
    int i = 0;
    double dblBytes = bytes;

    if(bytes > 1024)
    {
        for(i = 0; (bytes / 1024) > 0 && i < length - 1; i++, bytes /= 1024)
        {
            dblBytes = bytes / 1024.0;
        }
    }

    snprintf(sz, len, "%.02lf %s", dblBytes, suffix[i]);
    return sz;
}

void toLower(char *s)
{
    if(!s)
    {
        return;
    }

    for(; *s; s++)
    {
        *s = (char)tolower((unsigned char)*s);
    }
}
