/**
    @file hook.h
    @brief Event Hook Execution Module

    Provides asynchronous, isolated hook script execution for application
    lifecycle and heartbeat events. Each triggered hook runs in a detached
    throwaway pthread that forks a child process (/bin/sh -c) and waits for
    it with a configurable timeout, so a slow or failing user script cannot
    block or crash the watchdog.

    @date 2026-12-07
    @version 1.0
    @author by Eray Ozturk | erayozturk1@gmail.com
    @url github.com/diffstorm
    @license GPL-3 License
*/

#ifndef HOOK_H
#define HOOK_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_CMD_LENGTH       1024 /**< Maximum length of a command line (app or hook). */
#define HOOK_DEFAULT_TIMEOUT 10 /**< Default hook execution timeout in seconds. */
#define HOOK_MAX_ACTIVE      32 /**< Maximum concurrent throwaway hook threads. */
#define MAX_HOOK_CMD_LENGTH  MAX_CMD_LENGTH /**< Maximum length of a hook command (fits curl/webhook one-liners). */
#define HOOK_OUTPUT_MAX      512 /**< Bytes of hook stdout/stderr kept for the watchdog log. */

/**
    @enum hook_event_t
    @brief Supported watchdog lifecycle and heartbeat events.
*/
typedef enum
{
    HOOK_EVENT_APP_START = 0,     /**< Application started (initial start). */
    HOOK_EVENT_APP_RESTART,       /**< Application restarted. */
    HOOK_EVENT_APP_CRASH,         /**< Application process exited unexpectedly. */
    HOOK_EVENT_APP_STOP,          /**< Application stopped. */
    HOOK_EVENT_HEARTBEAT,         /**< Heartbeat ping received from application. */
    HOOK_EVENT_FIRST_HEARTBEAT,   /**< First heartbeat received after start/restart. */
    HOOK_EVENT_HEARTBEAT_TIMEOUT, /**< Application missed heartbeat deadline. */
    HOOK_EVENT_PROGRESS_TIMEOUT,  /**< Application missed progress signal deadline. */
    HOOK_EVENT_CIRCUIT_OPEN,      /**< Circuit-breaker opened due to repeated failures. */
    HOOK_EVENT_COOLDOWN_START,    /**< Cooldown period started after circuit open. */
    HOOK_EVENT_COUNT              /**< Total number of hook event types. */
} hook_event_t;

/**
    @brief Returns the INI key name for a hook event (e.g. "on_crash").

    @param event Hook event type.
    @return Static INI key string, or NULL if invalid.
*/
const char *hook_event_key(hook_event_t event);

/**
    @brief Returns the short event name exported in WATCHDOG_EVENT (e.g. "crash").

    @param event Hook event type.
    @return Static event name string, or "unknown" if invalid.
*/
const char *hook_event_name(hook_event_t event);

/**
    @brief Looks up a hook event type from its INI key name.

    @param key INI key name (e.g. "on_crash").
    @return Matching hook_event_t, or HOOK_EVENT_COUNT if not a hook key.
*/
hook_event_t hook_event_from_key(const char *key);

/**
    @brief Triggers the configured hook for an application event asynchronously.

    Resolves the per-app hook command first, falling back to the global hook
    command in AppState_t. If a command is configured, snapshots the event
    context and spawns a detached throwaway thread to run it in an isolated
    child process. Returns immediately without blocking the caller.

    @param app_index Index of the application in apps_get_array().
    @param event Event that occurred.
*/
void hook_trigger(int app_index, hook_event_t event);

/**
    @brief Returns the current number of active hook threads (for diagnostics/tests).

    @return Active hook thread count.
*/
int hook_active_count(void);

/**
    @brief Returns how many hooks have failed (non-zero exit, signal or timeout) since start.

    @return Failed hook count (for diagnostics/tests).
*/
int hook_failed_count(void);

/**
    @brief Waits until all active hooks have finished, or the timeout expires.

    Used on watchdog shutdown so hooks triggered for the final stop events get a chance
    to run before the process exits (detached threads die with the process).

    @param timeout_ms Maximum time to wait in milliseconds.
    @return true if no hooks are active anymore, false on timeout.
*/
bool hook_wait_idle(int timeout_ms);

#ifdef __cplusplus
}
#endif

#endif // HOOK_H
