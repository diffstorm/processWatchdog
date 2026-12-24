#include "gtest/gtest.h"

extern "C" {
#include "cmd.h"
#include "hook.h"
#include "process.h"
#include "status.h"
#include "utils.h"
}

// Unit / contract tests: pure functions and wire formats only. Anything that needs the
// live app array, config files or the daemon loop is an integration test (-t), not here.

// --- Heartbeat wire protocol (cmd_parse_network) ---

TEST(CmdTest, HeartbeatLivenessVsProgress)
{
    net_command_t live = cmd_parse_network("p12345", 6);
    EXPECT_EQ(live.type, NET_CMD_HEARTBEAT);
    EXPECT_EQ(live.pid, 12345);
    EXPECT_FALSE(live.has_progress_flag);

    net_command_t prog = cmd_parse_network("p12345+", 7);
    EXPECT_EQ(prog.type, NET_CMD_HEARTBEAT);
    EXPECT_EQ(prog.pid, 12345);
    EXPECT_TRUE(prog.has_progress_flag);
}

TEST(CmdTest, HeartbeatPidBounds)
{
    // Valid pid range is 0 < pid < INT32_MAX (strict). Everything else is rejected.
    EXPECT_EQ(cmd_parse_network("p0", 2).type, NET_CMD_UNKNOWN);
    EXPECT_EQ(cmd_parse_network("p-1", 3).type, NET_CMD_UNKNOWN);
    EXPECT_EQ(cmd_parse_network("p2147483647", 11).type, NET_CMD_UNKNOWN); // INT32_MAX excluded
    EXPECT_EQ(cmd_parse_network("p1", 2).type, NET_CMD_HEARTBEAT);
}

TEST(CmdTest, MalformedRejected)
{
    // Untrusted UDP: a 'p' with no digit / high-bit bytes must reject, never over-read.
    char nodigit[8] = { 'p', 'x', 'y', 'z', 'q', 'r', 's', 't' }; // not NUL-terminated
    EXPECT_EQ(cmd_parse_network(nodigit, (int)sizeof(nodigit)).type, NET_CMD_UNKNOWN);

    char high[4] = { 'p', (char)0x80, (char)0xFF, 'z' };
    EXPECT_EQ(cmd_parse_network(high, (int)sizeof(high)).type, NET_CMD_UNKNOWN);
}

TEST(CmdTest, ControlCommands)
{
    // a/o/r/s/k map to their command types and carry the app name after the command char.
    EXPECT_EQ(cmd_parse_network("aBot", 4).type, NET_CMD_START);
    EXPECT_EQ(cmd_parse_network("oBot", 4).type, NET_CMD_STOP);
    EXPECT_EQ(cmd_parse_network("rBot", 4).type, NET_CMD_RESTART);
    EXPECT_EQ(cmd_parse_network("kBot", 4).type, NET_CMD_RESUME);

    net_command_t s = cmd_parse_network("sBot", 4);
    EXPECT_EQ(s.type, NET_CMD_STATUS);
    EXPECT_STREQ(s.app_name, "Bot");
}

// --- Number parsing (untrusted input) ---

TEST(UtilsTest, ParseNumber)
{
    int cnt = 0;
    EXPECT_EQ(parse_number("12345", 5, &cnt), 12345);
    EXPECT_EQ(cnt, 5);

    EXPECT_EQ(parse_number("42+", 3, &cnt), 42); // stops at '+'
    EXPECT_EQ(cnt, 2);

    EXPECT_EQ(parse_number("xyz", 3, &cnt), 0);  // no digit
    EXPECT_EQ(parse_number("999", 1, &cnt), 9);  // length-bounded, no over-read

    // A long digit run must clamp at INT32_MAX, not overflow (signed overflow is UB).
    EXPECT_EQ(parse_number("99999999999999999", 17, &cnt), INT32_MAX);
}

TEST(UtilsTest, ParseInt)
{
    int r = 0;
    EXPECT_TRUE(parse_int("30", 0, 100, &r));
    EXPECT_EQ(r, 30);
    EXPECT_FALSE(parse_int("999", 0, 100, &r));  // out of range
    EXPECT_FALSE(parse_int("abc", 0, 100, &r));  // not a number
}

TEST(UtilsTest, ParseIntInclusiveBoundsAndOverflow)
{
    int r = -1;
    EXPECT_TRUE(parse_int("0", 0, 100, &r));
    EXPECT_EQ(r, 0);
    EXPECT_TRUE(parse_int("100", 0, 100, &r));
    EXPECT_EQ(r, 100);

    EXPECT_FALSE(parse_int("101", 0, 100, &r));
    EXPECT_FALSE(parse_int("999999999999999999999999", 0, 100, &r));
    EXPECT_FALSE(parse_int("42tail", 0, 100, &r));
}

// --- Restart backoff (math + overflow safety) ---

TEST(ProcessTest, BackoffDelay)
{
    EXPECT_EQ(calculate_backoff_delay(1, 1), 1);   // 2^0
    EXPECT_EQ(calculate_backoff_delay(3, 2), 8);   // 2 * 2^2
    EXPECT_EQ(calculate_backoff_delay(5, 1), 16);  // 2^4
    // Extreme inputs must clamp to the 1-hour cap, never overflow / go negative.
    EXPECT_EQ(calculate_backoff_delay(50, 1), 3600);
    EXPECT_EQ(calculate_backoff_delay(1, 100000), 3600);
}

// --- Status JSON contract (client reads what the server emits) ---

TEST(StatusTest, ExtractField)
{
    const char *json =
        "{\"app\":\"Bot\",\"status\":\"running\",\"circuit\":\"closed\",\"pid\":4321,"
        "\"cpu\":0.50,\"mem_kb\":11908,\"cooldown\":0,\"failures\":0,\"ack_required\":false}";
    char v[32];

    EXPECT_EQ(status_extract_field(json, "status", v, sizeof(v)), 0);
    EXPECT_STREQ(v, "running");
    EXPECT_EQ(status_extract_field(json, "pid", v, sizeof(v)), 0);
    EXPECT_STREQ(v, "4321");
    EXPECT_EQ(status_extract_field(json, "ack_required", v, sizeof(v)), 0);
    EXPECT_STREQ(v, "false");
    EXPECT_EQ(status_extract_field(json, "missing", v, sizeof(v)), -1);
}

// --- Hook event mapping ---

TEST(HookTest, EventKeyAndNameMapping)
{
    EXPECT_STREQ(hook_event_key(HOOK_EVENT_APP_START), "on_start");
    EXPECT_STREQ(hook_event_key(HOOK_EVENT_APP_RESTART), "on_restart");
    EXPECT_STREQ(hook_event_key(HOOK_EVENT_APP_CRASH), "on_crash");
    EXPECT_STREQ(hook_event_key(HOOK_EVENT_APP_STOP), "on_stop");
    EXPECT_STREQ(hook_event_key(HOOK_EVENT_HEARTBEAT), "on_heartbeat");
    EXPECT_STREQ(hook_event_key(HOOK_EVENT_FIRST_HEARTBEAT), "on_first_heartbeat");
    EXPECT_STREQ(hook_event_key(HOOK_EVENT_HEARTBEAT_TIMEOUT), "on_heartbeat_timeout");
    EXPECT_STREQ(hook_event_key(HOOK_EVENT_PROGRESS_TIMEOUT), "on_progress_timeout");
    EXPECT_STREQ(hook_event_key(HOOK_EVENT_CIRCUIT_OPEN), "on_circuit_open");
    EXPECT_STREQ(hook_event_key(HOOK_EVENT_COOLDOWN_START), "on_cooldown_start");

    EXPECT_STREQ(hook_event_name(HOOK_EVENT_APP_CRASH), "crash");
    EXPECT_STREQ(hook_event_name(HOOK_EVENT_HEARTBEAT), "heartbeat");
    EXPECT_EQ(hook_event_key(HOOK_EVENT_COUNT), nullptr);
    EXPECT_EQ(hook_event_key((hook_event_t)-1), nullptr);
    EXPECT_STREQ(hook_event_name(HOOK_EVENT_COUNT), "unknown");
    EXPECT_STREQ(hook_event_name((hook_event_t)-1), "unknown");

    for(int i = 0; i < HOOK_EVENT_COUNT; i++)
    {
        hook_event_t ev = (hook_event_t)i;
        EXPECT_EQ(hook_event_from_key(hook_event_key(ev)), ev);
    }

    EXPECT_EQ(hook_event_from_key("nonexistent"), HOOK_EVENT_COUNT);
    EXPECT_EQ(hook_event_from_key(nullptr), HOOK_EVENT_COUNT);
}

// --- Additional unit tests (Faz 0 safety net before refactoring) ---

TEST(CmdTest, ControlCommandNameTruncation)
{
    // A name longer than MAX_APP_NAME_LENGTH must be truncated and NUL-terminated.
    char long_cmd[MAX_APP_NAME_LENGTH + 16];
    long_cmd[0] = 'a';
    memset(&long_cmd[1], 'X', sizeof(long_cmd) - 2);
    long_cmd[sizeof(long_cmd) - 1] = '\0';

    net_command_t c = cmd_parse_network(long_cmd, (int)strlen(long_cmd));
    EXPECT_EQ(c.type, NET_CMD_START);
    EXPECT_EQ(strlen(c.app_name), (size_t)(MAX_APP_NAME_LENGTH - 1));
}

TEST(UtilsTest, ToLower)
{
    char mixed[] = "StartBot_123-XYZ";
    toLower(mixed);
    EXPECT_STREQ(mixed, "startbot_123-xyz");

    char empty[] = "";
    toLower(empty);
    EXPECT_STREQ(empty, "");

    // High-bit bytes must not trigger UB in tolower() when char is signed.
    char high[] = { 'A', (char)0x80, (char)0xFF, 'Z', '\0' };
    toLower(high);
    EXPECT_EQ(high[0], 'a');
    EXPECT_EQ(high[3], 'z');

    // NULL guard must be a harmless no-op.
    toLower(nullptr);
}

TEST(UtilsTest, TimestampFormat)
{
    char buf[22];
    memset(buf, 'A', sizeof(buf));
    char *ret = timestamp(buf, (int)sizeof(buf));
    EXPECT_EQ(ret, buf);
    ASSERT_EQ(strlen(buf), 19u); // "YYYY-MM-DD HH:MM:SS"
    EXPECT_EQ(buf[4], '-');
    EXPECT_EQ(buf[7], '-');
    EXPECT_EQ(buf[10], ' ');
    EXPECT_EQ(buf[13], ':');
    EXPECT_EQ(buf[16], ':');

    // format_timestamp fallback and boundary cases
    EXPECT_STREQ(format_timestamp(0, buf, sizeof(buf), "Never"), "Never");
    EXPECT_STREQ(format_timestamp(0, buf, sizeof(buf), nullptr), "");
    EXPECT_STREQ(format_timestamp((time_t)-1, buf, sizeof(buf), "Never"), "Never");
    ASSERT_EQ(strlen(format_timestamp((time_t)1700000000, buf, sizeof(buf), "Never")), 19u);
    EXPECT_EQ(format_timestamp(0, buf, 0, "Never"), buf);

    // Undersized buffer: strftime returns 0; format_timestamp must NUL-terminate buf.
    char tiny[5] = { 'X', 'X', 'X', 'X', 'X' };
    EXPECT_STREQ(format_timestamp((time_t)1700000000, tiny, sizeof(tiny), "Never"), "");
}

TEST(UtilsTest, ParseProcStatLine)
{
    proc_stat_t st;

    // Normal line: fields 14-17 = 11,22,33,44 and field 22 = 987654.
    const char *normal =
        "1234 (python3) S 1 1234 1234 0 -1 4194304 100 0 0 0 11 22 33 44 20 0 1 0 987654 1000 50\n";
    ASSERT_TRUE(parse_proc_stat_line(normal, &st));
    EXPECT_EQ(st.utime, 11ULL);
    EXPECT_EQ(st.stime, 22ULL);
    EXPECT_EQ(st.cutime, 33ULL);
    EXPECT_EQ(st.cstime, 44ULL);
    EXPECT_EQ(st.start_time, 987654UL);

    // comm containing spaces AND nested parentheses must be parsed via last ')'.
    const char *tricky_comm =
        "42 (my app (v2) ) R 1 2 3 4 5 6 7 8 9 10 100 200 300 400 20 0 1 0 555555";
    ASSERT_TRUE(parse_proc_stat_line(tricky_comm, &st));
    EXPECT_EQ(st.utime, 100ULL);
    EXPECT_EQ(st.stime, 200ULL);
    EXPECT_EQ(st.cutime, 300ULL);
    EXPECT_EQ(st.cstime, 400ULL);
    EXPECT_EQ(st.start_time, 555555UL);

    // Malformed / truncated / missing ')' / negative counter inputs must fail cleanly.
    EXPECT_FALSE(parse_proc_stat_line(nullptr, &st));
    EXPECT_FALSE(parse_proc_stat_line(normal, nullptr));
    EXPECT_FALSE(parse_proc_stat_line("1234 no_parens S 1 2 3", &st));
    EXPECT_FALSE(parse_proc_stat_line("1234 (short) S 1 2 3 4 5", &st));
    EXPECT_FALSE(parse_proc_stat_line(
        "1234 (bad) S 1 2 3 4 5 6 7 8 9 10 -1 22 33 44 20 0 1 0 987654", &st));
    EXPECT_FALSE(parse_proc_stat_line(
        "1234 (bad) S 1 2 3 4 5 6 7 8 9 10 11 22 33 44 20 0 1 0 abc", &st));
}

TEST(UtilsTest, MonotonicAndProcessStartTime)
{
    long t1 = get_monotonic_time();
    long t2 = get_monotonic_time();
    EXPECT_GT(t1, 0);
    EXPECT_GE(t2, t1);

    unsigned long st1 = get_process_start_time(getpid());
    unsigned long st2 = get_process_start_time(getpid());
    EXPECT_GT(st1, 0UL);
    EXPECT_EQ(st1, st2);
    EXPECT_EQ(get_process_start_time(-1), 0UL);
}

TEST(UtilsTest, FileReadWriteExactSizeNoOverflow)
{
    const char *path = "test_gtest_fread_exact.bin";
    char src[8] = { 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H' };
    struct
    {
        char data[8];
        unsigned char guard[4];
    } dst;

    memset(dst.data, 0, sizeof(dst.data));
    memset(dst.guard, 0x5A, sizeof(dst.guard));

    EXPECT_EQ(f_write(path, src, sizeof(src)), (int)sizeof(src));
    EXPECT_EQ(f_read(path, dst.data, sizeof(dst.data)), (int)sizeof(dst.data));
    remove(path);

    EXPECT_EQ(memcmp(dst.data, src, sizeof(src)), 0);
    for(size_t i = 0; i < sizeof(dst.guard); i++)
    {
        EXPECT_EQ(dst.guard[i], 0x5Au);
    }
}
