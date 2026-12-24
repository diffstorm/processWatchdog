/**
    @file process.h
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

#ifndef PROCESS_H
#define PROCESS_H

#include <stdbool.h>
#include <sys/types.h>

/**
    @brief Checks if the specified application is currently running.

    @param app_index Index of the application.
    @return true if the application is running, false otherwise.
*/
bool process_is_running(int app_index);

/**
    @brief Checks if the specified application has been started.

    @param app_index Index of the application.
    @return true if the application has been started, false otherwise.
*/
bool process_is_started(int app_index);

/**
    @brief Checks if it is time to start the specified application based on the start delay.

    @param app_index Index of the application.
    @return true if it is time to start the application, false otherwise.
*/
bool process_is_start_time(int app_index);

/**
    @brief Starts the specified application.

    @param app_index Index of the application.
*/
void process_start(int app_index);

/**
    @brief Stops the specified application by killing its process.

    @param app_index Index of the application.
*/
void process_kill(int app_index);

/**
    @brief Restarts the specified application.

    @param app_index Index of the application.
*/
void process_restart(int app_index);

/**
    @brief Resumes an app after a manual cooldown acknowledgment.

    Restarts the app and clears its cooldown / circuit-breaker state. Shared by the
    resume<app> file command and the k<app> UDP command.

    @param app_index Index of the application.
*/
void process_resume(int app_index);

/**
    @brief Records one detected failure (crash, heartbeat or progress timeout) for the
    circuit-breaker. Call exactly once per failure, not once per restart attempt.

    May open the circuit (on_circuit_open hook) and start a cooldown (on_cooldown_start hook).

    @param app_index Index of the application.
*/
void process_record_failure(int app_index);

/**
    @brief Circuit-breaker / cooldown gate for restarts.

    Handles OPEN -> HALF_OPEN transitions (cooldown expiry, or 2x window without cooldown).
    Exposed for unit testing; used by process_restart().

    @param app_index Index of the application.
    @return true if a restart may proceed now.
*/
bool process_circuit_allows_restart(int app_index);

/**
    @brief Checks whether the application is currently in a cooldown that requires manual ack.

    @param app_index Index of the application.
    @return true if in cooldown and cooldown_count reached cooldown_manual_ack_threshold.
*/
bool process_cooldown_ack_required(int app_index);

/**
    @brief Computes the exponential-backoff delay in seconds (clamped to 1 hour).

    Exposed for unit testing; used by the restart policy.

    @param retry_count Current retry count (1-based).
    @param base_delay Base delay in seconds.
    @return Delay in seconds, in [0, 3600].
*/
int calculate_backoff_delay(int retry_count, int base_delay);

/**
    @brief Async-signal-safe post-fork child preparation shared by managed apps and hooks.

    Detaches from the parent session/process group (setsid), closes all inherited file
    descriptors >= 3, and resets watchdog signal handlers to SIG_DFL. Must only be called
    in a forked child process before exec; must remain strictly async-signal-safe.
*/
void process_prepare_child(void);

/**
    @brief Sends SIGTERM to a process (or its process group), polls until reaped or timeout_ms
    elapses, and escalates to SIGKILL + reap if still alive.

    @param pid Child process ID to terminate and reap.
    @param is_group If true, signals the process group (-pid); otherwise signals pid.
    @param timeout_ms Graceful shutdown wait budget in milliseconds before SIGKILL.
    @param poll_ms Polling interval in milliseconds during graceful wait.
    @return true if the process terminated and was reaped, false otherwise.
*/
bool process_terminate_pid(pid_t pid, bool is_group, int timeout_ms, int poll_ms);

#endif // PROCESS_H