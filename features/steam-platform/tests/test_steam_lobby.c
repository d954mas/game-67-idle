#include "features/steam_platform/steam_lobby.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

/* Public universe, chat type, the lobby instance flag. */
#define LOBBY_BASE ((1ull << 56) | (8ull << 52) | (0x40000ull << 32))
#define LOBBY (LOBBY_BASE | 0x1234ull)

static void test_a_lobby_id_is_a_chat_with_the_lobby_flag(void) {
    TEST_ASSERT_TRUE(steam_lobby_id_valid(LOBBY));
    TEST_ASSERT_TRUE(steam_lobby_id_valid((4ull << 56) | (8ull << 52) | (0xFFFFFull << 32) | 0xFFFFFFFFull));
    const uint64_t refused[] = {
        0,
        LOBBY_BASE,                                     /* account 0 */
        (LOBBY & ~(0xFFull << 56)),                     /* universe 0 */
        (LOBBY & ~(0xFFull << 56)) | (5ull << 56),      /* universe past the last */
        (LOBBY & ~(0xFull << 52)) | (1ull << 52),       /* an individual */
        (LOBBY & ~(0xFull << 52)) | (7ull << 52),       /* a clan */
        LOBBY & ~(0x40000ull << 32),                    /* a chat that is not a lobby */
        (LOBBY & ~(0xFFFFFull << 32)) | (0x80000ull << 32), /* a clan chat */
    };
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
        TEST_ASSERT_FALSE(steam_lobby_id_valid(refused[i]));
    }
}

static void test_a_member_is_an_individual_on_the_desktop_instance(void) {
    const uint64_t member = (1ull << 56) | (1ull << 52) | (1ull << 32) | 7u;
    TEST_ASSERT_TRUE(steam_lobby_member_valid(member));
    TEST_ASSERT_FALSE(steam_lobby_member_valid(member & ~0xFFFFFFFFull));
    TEST_ASSERT_FALSE(steam_lobby_member_valid(member & ~(0xFFFFFull << 32)));
    TEST_ASSERT_FALSE(steam_lobby_member_valid(LOBBY));
    TEST_ASSERT_FALSE(steam_lobby_member_valid(0));
}

static void test_a_join_string_names_one_lobby(void) {
    char text[128];
    snprintf(text, sizeof(text), "+connect_lobby %llu", (unsigned long long)LOBBY);
    TEST_ASSERT_TRUE(steam_lobby_parse_connect(text) == LOBBY);
    snprintf(text, sizeof(text), "  -windowed +connect_lobby   %llu  +other 3 ", (unsigned long long)LOBBY);
    TEST_ASSERT_TRUE(steam_lobby_parse_connect(text) == LOBBY);
    const char *refused[] = {"", "+connect_lobby", "+connect_lobby ", "connect_lobby 1", "+connect_lobby x", "+connect_lobby -1", "+connect_lobby 18446744073709551616",
                             "+connect_lobby 0", "+connect_lobby 1", "+connect_lobby\t1", "+connect_lobby +connect_lobby"};
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
        TEST_ASSERT_TRUE_MESSAGE(steam_lobby_parse_connect(refused[i]) == 0, refused[i]);
    }
    char id[32];
    snprintf(id, sizeof(id), "%llu", (unsigned long long)LOBBY);
    const char *shapes[][2] = {{"+connect_lobby ", " +connect_lobby 1"}, {"+connect_lobby 0", ""}, {"+connect_lobby ", "x"}, {"+connect_lobby ", "9"}, {"+CONNECT_LOBBY ", ""}, {"++connect_lobby ", ""}};
    for (size_t i = 0; i < sizeof(shapes) / sizeof(shapes[0]); i++) {
        snprintf(text, sizeof(text), "%s%s%s", shapes[i][0], id, shapes[i][1]);
        TEST_ASSERT_TRUE_MESSAGE(steam_lobby_parse_connect(text) == 0, text);
    }
    snprintf(text, sizeof(text), "+connect_lobby %s +connect_lobby %s", id, id);
    TEST_ASSERT_TRUE(steam_lobby_parse_connect(text) == 0);
    TEST_ASSERT_TRUE(steam_lobby_parse_connect(NULL) == 0);
}

static void test_a_join_string_past_its_cap_is_not_read(void) {
    char text[STEAM_LOBBY_CONNECT_MAX + 16];
    int n = snprintf(text, sizeof(text), "+connect_lobby %llu", (unsigned long long)LOBBY);
    memset(text + n, ' ', sizeof(text) - (size_t)n - 1);
    text[STEAM_LOBBY_CONNECT_MAX - 1] = '\0';
    TEST_ASSERT_TRUE(steam_lobby_parse_connect(text) == LOBBY);
    text[STEAM_LOBBY_CONNECT_MAX - 1] = ' ';
    text[sizeof(text) - 1] = '\0';
    TEST_ASSERT_TRUE(steam_lobby_parse_connect(text) == 0);
    char unterminated[STEAM_LOBBY_CONNECT_MAX];
    memset(unterminated, ' ', sizeof(unterminated));
    TEST_ASSERT_TRUE(steam_lobby_parse_connect(unterminated) == 0);
}

static void test_arguments_name_one_lobby(void) {
    char id[32];
    snprintf(id, sizeof(id), "%llu", (unsigned long long)LOBBY);
    const char *good[] = {"game", "-x", "+connect_lobby", id, "-y"};
    TEST_ASSERT_TRUE(steam_lobby_parse_argv(5, good) == LOBBY);
    const char *twice[] = {"game", "+connect_lobby", id, "+connect_lobby", id};
    TEST_ASSERT_TRUE(steam_lobby_parse_argv(5, twice) == 0);
    const char *last[] = {"game", "+connect_lobby"};
    TEST_ASSERT_TRUE(steam_lobby_parse_argv(2, last) == 0);
    const char *bad[] = {"game", "+connect_lobby", "12x"};
    TEST_ASSERT_TRUE(steam_lobby_parse_argv(3, bad) == 0);
    const char *long_id[] = {"game", "+connect_lobby", "123456789012345678901234567890"};
    TEST_ASSERT_TRUE(steam_lobby_parse_argv(3, long_id) == 0);
    const char *with_null[] = {"game", NULL, "+connect_lobby", id};
    TEST_ASSERT_TRUE(steam_lobby_parse_argv(4, with_null) == LOBBY);
    /* argv[0] is the program, never an option. */
    const char *program[] = {"+connect_lobby", id};
    TEST_ASSERT_TRUE(steam_lobby_parse_argv(2, program) == 0);
    TEST_ASSERT_TRUE(steam_lobby_parse_argv(5, NULL) == 0);
    TEST_ASSERT_TRUE(steam_lobby_parse_argv(1, good) == 0);
}

static void test_keys_and_values_are_printable_and_capped(void) {
    char text[STEAM_LOBBY_KEY_MAX + 2];
    memset(text, 'k', sizeof(text));
    text[STEAM_LOBBY_KEY_MAX] = '\0';
    TEST_ASSERT_TRUE(steam_lobby_key_valid(text));
    TEST_ASSERT_TRUE(steam_lobby_value_valid(text));
    text[STEAM_LOBBY_KEY_MAX] = 'k';
    text[STEAM_LOBBY_KEY_MAX + 1] = '\0';
    TEST_ASSERT_FALSE(steam_lobby_key_valid(text));
    TEST_ASSERT_FALSE(steam_lobby_value_valid(text));
    TEST_ASSERT_TRUE(steam_lobby_key_valid("coop"));
    TEST_ASSERT_TRUE(steam_lobby_value_valid(""));
    TEST_ASSERT_TRUE(steam_lobby_value_valid("a b ~"));
    const char *bad_keys[] = {"", "a b", "a\tb", "\x7f", "\xc3\xa9", NULL};
    for (size_t i = 0; i < sizeof(bad_keys) / sizeof(bad_keys[0]); i++) {
        TEST_ASSERT_FALSE(steam_lobby_key_valid(bad_keys[i]));
    }
    const char *bad_values[] = {"a\nb", "\x01", "\x7f", "\xc3\xa9", NULL};
    for (size_t i = 0; i < sizeof(bad_values) / sizeof(bad_values[0]); i++) {
        TEST_ASSERT_FALSE(steam_lobby_value_valid(bad_values[i]));
    }
}

static void test_enter_answers_read_by_kind_and_an_owner_is_always_in(void) {
    TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_OK, steam_lobby_enter_outcome(1, false));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_GONE, steam_lobby_enter_outcome(2, false));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_FULL, steam_lobby_enter_outcome(4, false));
    const uint32_t denied[] = {3, 6, 7, 8, 9, 10, 11};
    for (size_t i = 0; i < sizeof(denied) / sizeof(denied[0]); i++) {
        TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_DENIED, steam_lobby_enter_outcome(denied[i], false));
    }
    const uint32_t errors[] = {0, 5, 12, 13, 99, UINT32_MAX};
    for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
        TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_ERROR, steam_lobby_enter_outcome(errors[i], false));
    }
    for (uint32_t response = 0; response < 16; response++) {
        TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_OK, steam_lobby_enter_outcome(response, true));
    }
}

static void test_a_member_change_reads_its_strongest_removal(void) {
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_NONE, steam_lobby_member_change(0));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_NONE, steam_lobby_member_change(0x20));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_JOINED, steam_lobby_member_change(0x01));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_LEFT, steam_lobby_member_change(0x02));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_LEFT, steam_lobby_member_change(0x03));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_DROPPED, steam_lobby_member_change(0x04 | 0x02));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_KICKED, steam_lobby_member_change(0x08));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_KICKED, steam_lobby_member_change(0x10 | 0x04));
}

/* Without a started platform (and in a build without the SDK, always) every call refuses. */
static void test_calls_refuse_while_steam_is_not_started(void) {
    TEST_ASSERT_FALSE(steam_lobby_start());
    TEST_ASSERT_FALSE(steam_lobby_create(4));
    TEST_ASSERT_FALSE(steam_lobby_join(LOBBY));
    steam_lobby_leave();
    TEST_ASSERT_TRUE(steam_lobby_current() == 0);
    TEST_ASSERT_TRUE(steam_lobby_owner() == 0);
    uint64_t members[2] = {1, 1};
    TEST_ASSERT_EQUAL_UINT32(0, steam_lobby_members(members, 2));
    TEST_ASSERT_FALSE(steam_lobby_set_data("coop", "x"));
    char out[8] = "junk";
    TEST_ASSERT_FALSE(steam_lobby_data("coop", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_FALSE(steam_lobby_invite_dialog());
    TEST_ASSERT_FALSE(steam_lobby_set_join_presence(true));
    steam_lobby_event_t event;
    TEST_ASSERT_FALSE(steam_lobby_next_event(&event));
    TEST_ASSERT_FALSE(steam_lobby_next_event(NULL));
    char id[32];
    snprintf(id, sizeof(id), "%llu", (unsigned long long)LOBBY);
    const char *argv[] = {"game", "+connect_lobby", id};
    TEST_ASSERT_TRUE(steam_lobby_launch_lobby(3, argv) == LOBBY);
    TEST_ASSERT_TRUE(steam_lobby_launch_lobby(1, argv) == 0);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_a_lobby_id_is_a_chat_with_the_lobby_flag);
    RUN_TEST(test_a_member_is_an_individual_on_the_desktop_instance);
    RUN_TEST(test_a_join_string_names_one_lobby);
    RUN_TEST(test_a_join_string_past_its_cap_is_not_read);
    RUN_TEST(test_arguments_name_one_lobby);
    RUN_TEST(test_keys_and_values_are_printable_and_capped);
    RUN_TEST(test_enter_answers_read_by_kind_and_an_owner_is_always_in);
    RUN_TEST(test_a_member_change_reads_its_strongest_removal);
    RUN_TEST(test_calls_refuse_while_steam_is_not_started);
    return UNITY_END();
}
