/**
    @file utils.h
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

#ifndef UTILS_H
#define UTILS_H

#ifdef __cplusplus
extern "C" {
#endif

#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/time.h>
#include <signal.h>
#include <dirent.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <inttypes.h> // PRIu64
#include <stddef.h>
#include <limits.h>
#include <errno.h>
#include <ctype.h>
#include <time.h>
#include <sys/sysinfo.h>

#if __STDC_VERSION__ >= 199901L
#define C99
#endif

#ifdef C99
#include <stdbool.h>
#elif __cplusplus
#else
typedef enum
{
    false = 0,
    true = 1
} bool;
#endif

typedef uint64_t clk_t;

/**
    @file utils.h
    @brief Utility functions for common operations.
*/

/* app exit codes */
#define EXIT_NORMALLY   0 /**< Exit code for normal termination. */
#define EXIT_CRASHED    1 /**< Exit code for termination due to a crash. */
#define EXIT_RESTART    2 /**< Exit code for restarting the application. */
#define EXIT_REBOOT     3 /**< Exit code for rebooting the system. */

/* macros */
#define UNUSED(x) (void)(x) /**< Macro to suppress compiler warnings about unused variables. */
#define MAX(a,b) ((a) > (b) ? (a) : (b))
#define MIN(a,b) ((a) < (b) ? (a) : (b))

/* functions */

/**
    @brief Copies a string with a pointer to the end position.

    @param s1 Destination string.
    @param s2 Source string.
    @return Pointer to the destination string.
*/
char *pstrcpy(char *s1, const char *s2);

/**
    @brief Gets the system uptime in seconds.

    @return System uptime in seconds.
*/
long get_uptime();

/**
    @brief Gets the monotonic time in seconds.

    @return Monotonic time in seconds.
*/
long get_monotonic_time(void);

/**
    @struct proc_stat_t
    @brief Parsed CPU tick counters and start time from /proc/<pid>/stat.
*/
typedef struct
{
    unsigned long long utime;   /**< Field 14: user-mode CPU ticks. */
    unsigned long long stime;   /**< Field 15: kernel-mode CPU ticks. */
    unsigned long long cutime;  /**< Field 16: waited-for children user ticks. */
    unsigned long long cstime;  /**< Field 17: waited-for children kernel ticks. */
    unsigned long start_time;   /**< Field 22: start time in ticks since boot. */
} proc_stat_t;

/**
    @brief Parses CPU tick fields (14-17) and start_time (22) from a /proc/<pid>/stat line.

    Handles process comm fields containing spaces and nested parentheses via strrchr(')').

    @param line NUL-terminated contents of /proc/<pid>/stat.
    @param out Output struct filled on success.
    @return true if parsed successfully, false otherwise.
*/
bool parse_proc_stat_line(const char *line, proc_stat_t *out);

/**
    @brief Reads and parses /proc/<pid>/stat for the given process ID.

    @param pid Process ID to query.
    @param out Output struct filled on success.
    @return true on success, false on error.
*/
bool read_proc_stat(pid_t pid, proc_stat_t *out);

/**
    @brief Gets the process start time from /proc/<pid>/stat in clock ticks since boot.

    @param pid Process ID to query.
    @return Process start time in clock ticks since boot, or 0 on error.
*/
unsigned long get_process_start_time(pid_t pid);

/**
    @brief Waits for a specified number of milliseconds.

    @param ms Number of milliseconds to wait.
*/
void delay_ms(int ms);

/**
    @brief Waits for a specified number of seconds.

    @param sec Number of seconds to wait.
*/
void delay(int sec);

/**
    @brief Initializes a clock for measuring time.

    This can be used with elapsed_ms() for measuring a duration.
    This function initializes a MONOTONIC clock for time measurement.
    For *nix operating systems, this initializes a MONOTONIC clock.

    @return The clk_t initialized to the current time.
*/
clk_t time_ms(void);

/**
    @brief Return the elapsed time in milliseconds since time_ms() was last called.

    @param clk The clock initialized by time_ms().
    @return The number of milliseconds elapsed since time_ms() was last called.
*/
clk_t elapsed_ms(clk_t clk);

/**
    @brief Executes a shell command using execv.

    @param command The shell command to execute.
*/
void run_command(char *command);

/**
    @brief Renames a file.

    @param fromfilename Current filename.
    @param tofilename New filename.
*/
void f_rename(const char *fromfilename, const char *tofilename);

/**
    @brief Checks if a file exists.

    @param filename Name of the file.
    @return true if the file exists, false otherwise.
*/
bool f_exist(const char *filename);

/**
    @brief Gets the size of a file.

    @param filename Name of the file.
    @return Size of the file in bytes.
*/
int f_size(const char *filename);

/**
    @brief Reads data from a file.

    @param filename Name of the file.
    @param buf Buffer to store the read data.
    @param size Size of the buffer.
    @return Number of bytes read.
*/
int f_read(const char *filename, char *buf, size_t size);

/**
    @brief Writes data to a file.

    @param filename Name of the file.
    @param buf Buffer containing the data to write.
    @param size Size of the data to write.
    @return Number of bytes written.
*/
int f_write(const char *filename, char *buf, size_t size);

/**
    @brief Creates a file.

    @param filename Name of the file to create.
*/
void f_create(const char *filename);

/**
    @brief Removes a file.

    @param filename Name of the file to remove.
*/
void f_remove(const char *filename);

/**
    @brief Reads a string from a memory location.

    This function is similar to fgets() but reads from a memory location instead of a file.

    @param s Pointer to the destination buffer.
    @param n Maximum number of characters to read.
    @param strp Pointer to the memory location to read from.
    @return Pointer to the destination buffer.

    @example
    int main(){
        const char *data = "abc\nefg\nhhh\nij";
        char buff[16];
        const char **p = &data;

        while(NULL!=sgets(buff, sizeof(buff), p))
            printf("%s", buff);
        return 0;
    }
*/
char *sgets(char *s, int n, const char **strp);

/**
    @brief Calculates the CRC16 checksum of data.

    @param data_p Pointer to the data.
    @param length Length of the data.
    @return CRC16 checksum.
*/
unsigned short crc16(const unsigned char *data_p, unsigned char length);

/**
    @brief Finds a needle in a haystack.

    @param haystack Pointer to the haystack.
    @param haystacksize Size of the haystack.
    @param needle Pointer to the needle.
    @param needlesize Size of the needle.
    @return Pointer to the found needle in the haystack, or NULL if not found.
*/
void *findin(void *haystack, size_t haystacksize, void *needle, size_t needlesize);

/**
    @brief Parses a leading integer from a bounded string.

    @param ptr Pointer to the string (need not be NUL-terminated).
    @param length Maximum number of bytes to inspect.
    @param cnt Optional out-param: number of characters consumed (0..length). May be NULL.
    @return The parsed integer (0 if no digits were found).
*/
int parse_number(const char *ptr, int length, int *cnt);

/**
    @brief Parses an integer from a string within a specified range.

    This function safely converts a string to an integer while ensuring it falls
    within the given range. If the conversion fails or the value is out of bounds,
    the function returns false.

    @param ptr Pointer to the string containing the number.
    @param min_val Minimum acceptable integer value.
    @param max_val Maximum acceptable integer value.
    @param result Pointer to store the parsed integer on success.
    @return true if parsing is successful, false otherwise.
*/
bool parse_int(const char *ptr, int min_val, int max_val, int *result);

/**
    @brief Formats a Unix timestamp as "YYYY-MM-DD HH:MM:SS" into buf.

    If t <= 0 or localtime_r() fails, writes fallback (or an empty string if fallback is NULL).

    @param t Timestamp to format.
    @param buf Destination buffer.
    @param len Size of buf.
    @param fallback Optional fallback string when t <= 0 or conversion fails.
    @return Pointer to buf.
*/
char *format_timestamp(time_t t, char *buf, size_t len, const char *fallback);

/**
    @brief Fills the given buffer with the current local timestamp.

    @param ts Buffer to store the timestamp.
    @param len Length of the buffer.
    @return Pointer to the buffer containing the timestamp.
*/
char *timestamp(char *ts, int len);

/**
    @brief Converts a size in bytes to a human-readable format (KB, MB, etc.).

    @param bytes Size in bytes.
    @param sz Buffer to store the human-readable size.
    @param len Length of the buffer.
    @return Pointer to the buffer containing the human-readable size.
*/
char *humansize(uint64_t bytes, char *sz, int len);

/**
    @brief Converts a string to lowercase.

    @param s String to convert.
*/
void toLower(char *s);

#ifdef __cplusplus
}
#endif

#endif // util.h
