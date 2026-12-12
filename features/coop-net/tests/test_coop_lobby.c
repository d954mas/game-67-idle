#include "features/coop_net/coop_lobby.h"
#include "features/coop_net/coop_session.h"
#include "coop_test_world.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

#define KEY 0x0123456789ABCDEFull
#define LOBBY 0x0186000000000001ull
#define HOST 0x0110000100000001ull
#define OTHER 0x0110000100000002ull

static void card_of(char *out, uint64_t key) { TEST_ASSERT_TRUE(coop_lobby_card_write(out, COOP_LOBBY_CARD_MAX, key) > 0); }

static void test_a_card_reads_back_as_its_own_build(void) {
    const uint64_t keys[] = {0, 1, KEY, UINT64_MAX, 0x8000000000000000ull};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        char card[COOP_LOBBY_CARD_MAX];
        size_t length = coop_lobby_card_write(card, sizeof(card), keys[i]);
        TEST_ASSERT_TRUE(length > 0 && length < COOP_LOBBY_CARD_MAX);
        TEST_ASSERT_EQUAL_UINT32((uint32_t)(strlen(card)), (uint32_t)(length));
        TEST_ASSERT_EQUAL_UINT32(0, coop_lobby_card_check(card, keys[i]));
        TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_BUILD, coop_lobby_card_check(card, keys[i] ^ 1u));
    }
    char small[COOP_LOBBY_CARD_MAX - 1];
    TEST_ASSERT_EQUAL_UINT32((uint32_t)(0), (uint32_t)(coop_lobby_card_write(small, sizeof(small), KEY)));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)(0), (uint32_t)(coop_lobby_card_write(NULL, COOP_LOBBY_CARD_MAX, KEY)));
}

static void test_another_protocol_reads_version_whatever_follows(void) {
    char card[64];
    snprintf(card, sizeof(card), "p%u.b0123456789abcdef", (unsigned)COOP_SESSION_PROTOCOL + 1u);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_VERSION, coop_lobby_card_check(card, KEY));
    snprintf(card, sizeof(card), "p%u.anything later builds write", (unsigned)COOP_SESSION_PROTOCOL + 1u);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_VERSION, coop_lobby_card_check(card, KEY));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_VERSION, coop_lobby_card_check("p0.b0123456789abcdef", KEY));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_VERSION, coop_lobby_card_check("p4294967295.x", KEY));
}

static void test_a_card_that_does_not_parse_reads_format(void) {
    char good[COOP_LOBBY_CARD_MAX];
    card_of(good, KEY);
    char p[16];
    snprintf(p, sizeof(p), "p%u.", (unsigned)COOP_SESSION_PROTOCOL);
    char cases[][96] = {"", "x", "p", "p.", "pp4.b0123456789abcdef", "p4", "p4294967296.b", "p00000000001.b", "p 4.b0123456789abcdef", "p-4.b0123456789abcdef"};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(COOP_CLOSE_FORMAT, coop_lobby_card_check(cases[i], KEY), cases[i]);
    }
    const char *tails[] = {"", "b", "b0123456789abcde", "b0123456789abcdef0", "B0123456789abcdef", "b0123456789ABCDEF", "c0123456789abcdef", "b0123456789abcdeg", "b0123456789abcdef ", " b0123456789abcdef", "b0x23456789abcdef"};
    for (size_t i = 0; i < sizeof(tails) / sizeof(tails[0]); i++) {
        char card[96];
        snprintf(card, sizeof(card), "%s%s", p, tails[i]);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(COOP_CLOSE_FORMAT, coop_lobby_card_check(card, KEY), card);
    }
    char leading_zero[96];
    snprintf(leading_zero, sizeof(leading_zero), "p0%s", good + 1);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_FORMAT, coop_lobby_card_check(leading_zero, KEY));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_FORMAT, coop_lobby_card_check(NULL, KEY));
}

static void test_an_overlong_text_is_not_read_past_the_cap(void) {
    char text[COOP_LOBBY_CARD_MAX + 8];
    card_of(text, KEY);
    size_t length = strlen(text);
    memset(text + length, '0', sizeof(text) - length - 1);
    text[sizeof(text) - 1] = '\0';
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_FORMAT, coop_lobby_card_check(text, KEY));
    /* No terminator inside what the check reads: it stops there and refuses. */
    char unterminated[COOP_LOBBY_CARD_READ_MAX];
    memset(unterminated, 'p', sizeof(unterminated));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_FORMAT, coop_lobby_card_check(unterminated, KEY));
}

static void test_a_long_card_of_another_protocol_reads_version(void) {
    char card[COOP_LOBBY_CARD_READ_MAX];
    int n = snprintf(card, sizeof(card), "p%u.", (unsigned)COOP_SESSION_PROTOCOL + 1u);
    memset(card + n, 'x', sizeof(card) - (size_t)n - 1);
    card[sizeof(card) - 1] = '\0';
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_VERSION, coop_lobby_card_check(card, KEY));
    /* Unterminated within what is read: the protocol still decides. */
    char unterminated[COOP_LOBBY_CARD_READ_MAX];
    memcpy(unterminated, card, sizeof(unterminated));
    unterminated[sizeof(unterminated) - 1] = 'x';
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_VERSION, coop_lobby_card_check(unterminated, KEY));
    /* This protocol at that length is not a card. */
    n = snprintf(card, sizeof(card), "p%u.", (unsigned)COOP_SESSION_PROTOCOL);
    memset(card + n, 'b', 40);
    card[n + 40] = '\0';
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_FORMAT, coop_lobby_card_check(card, KEY));
}

static void test_every_single_byte_change_of_a_card_is_refused(void) {
    char good[COOP_LOBBY_CARD_MAX];
    card_of(good, KEY);
    size_t length = strlen(good);
    for (size_t at = 0; at < length; at++) {
        for (int byte = 1; byte < 256; byte++) {
            if ((char)byte == good[at]) {
                continue;
            }
            char changed[COOP_LOBBY_CARD_MAX];
            memcpy(changed, good, sizeof(changed));
            changed[at] = (char)byte;
            TEST_ASSERT_NOT_EQUAL_UINT32(0, coop_lobby_card_check(changed, KEY));
        }
        char cut[COOP_LOBBY_CARD_MAX];
        memcpy(cut, good, sizeof(cut));
        cut[at] = '\0';
        TEST_ASSERT_NOT_EQUAL_UINT32(0, coop_lobby_card_check(cut, KEY));
    }
}

// #region admission

static coop_world_t world;
static const uint64_t BUILD_KEY = 0x5EEDull;

static coop_side_config_t host_of(uint32_t seats, bool keep) { return (coop_side_config_t){.seats = seats, .build_key = BUILD_KEY, .keep_seats = keep}; }
static coop_side_config_t guest_of(uint64_t identity, uint64_t player_key) { return (coop_side_config_t){.identity = identity, .player_key = player_key, .build_key = BUILD_KEY}; }

static void test_members_are_admitted_and_admission_alone_holds_nothing(void) {
    const uint64_t members[] = {HOST, OTHER};
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, coop_lobby_admit(NULL, 0, members, 2));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, coop_lobby_admit(NULL, OTHER + 1, members, 2));
    TEST_ASSERT_EQUAL_UINT32(0, coop_lobby_admit(NULL, OTHER, members, 2));
    TEST_ASSERT_EQUAL_UINT32(0, coop_lobby_admit(NULL, OTHER, members, 2));
    /* Admitted twice, never seated: once it is not a member, it is a stranger. */
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, coop_lobby_admit(NULL, OTHER, members, 1));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, coop_lobby_admit(NULL, OTHER, NULL, 0));
}

/* A seat is held from the moment its player is seated, through a drop with keep_seats, until the
   game frees it; a member the session refused for want of room holds nothing. */
static void test_a_seated_player_is_held_and_a_refused_member_is_not(void) {
    coop_world_open(&world, 41, 4, NULL);
    coop_side_config_t host = host_of(2, true);
    coop_world_host(&world, &host);
    const uint64_t seated = 201, refused = 202;
    TEST_ASSERT_FALSE(coop_session_holds(world.host, seated));
    coop_side_config_t a = guest_of(seated, 1);
    coop_world_join(&world, 0, &a);
    coop_world_run(&world, 0.3);
    TEST_ASSERT_TRUE(coop_session_seated(world.host, 1));
    TEST_ASSERT_EQUAL_UINT32(0, coop_lobby_admit(world.host, seated, NULL, 0));

    /* A lobby member knocks while the run has no room: admitted by the lobby, refused FULL by the
       session, and nothing of it stays. */
    const uint64_t members[] = {refused};
    TEST_ASSERT_EQUAL_UINT32(0, coop_lobby_admit(world.host, refused, members, 1));
    coop_side_config_t b = guest_of(refused, 2);
    coop_world_join(&world, 1, &b);
    coop_world_run(&world, 0.3);
    TEST_ASSERT_NOT_NULL(coop_log_find(&world.guest_log[1], COOP_EVENT_CLOSED, COOP_SEAT_NONE));
    TEST_ASSERT_FALSE(coop_session_holds(world.host, refused));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, coop_lobby_admit(world.host, refused, NULL, 0));

    /* The seated player drops and has left the lobby: its seat is kept, so it is still admitted. */
    coop_world_drop(&world, 0);
    coop_world_run(&world, 0.3);
    TEST_ASSERT_FALSE(coop_session_seated(world.host, 1));
    TEST_ASSERT_TRUE(coop_session_holds(world.host, seated));
    TEST_ASSERT_EQUAL_UINT32(0, coop_lobby_admit(world.host, seated, NULL, 0));
    /* Freed by the game at the run's end: a stranger again. */
    TEST_ASSERT_TRUE(coop_session_free_seat(world.host, 1));
    TEST_ASSERT_FALSE(coop_session_holds(world.host, seated));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, coop_lobby_admit(world.host, seated, NULL, 0));
    TEST_ASSERT_FALSE(coop_session_holds(world.host, 0));
    TEST_ASSERT_FALSE(coop_session_holds(NULL, seated));
    coop_world_close(&world);
}

static void test_without_keep_seats_a_departed_player_is_not_held(void) {
    coop_world_open(&world, 42, 4, NULL);
    coop_side_config_t host = host_of(3, false);
    coop_world_host(&world, &host);
    coop_side_config_t a = guest_of(301, 1);
    coop_world_join(&world, 0, &a);
    coop_world_run(&world, 0.3);
    TEST_ASSERT_EQUAL_UINT32(0, coop_lobby_admit(world.host, 301, NULL, 0));
    TEST_ASSERT_FALSE(coop_session_holds(world.guest[0], 301)); /* a guest holds nobody */
    coop_world_drop(&world, 0);
    coop_world_run(&world, 0.3);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, coop_lobby_admit(world.host, 301, NULL, 0));
    coop_world_close(&world);
}

// #endregion

// #region flow

#define SELF 0x0110000100000009ull

/* Every flow test names its timeouts: none leans on the defaults, which may move. */
static const coop_lobby_flow_config_t CONFIG = {.service_timeout_s = 8.0f, .card_timeout_s = 3.0f, .admit_grace_s = 4.0f};
#define SERVICE_S ((double)CONFIG.service_timeout_s)
#define GRACE_S ((double)CONFIG.admit_grace_s)

static void enter(coop_lobby_flow_t *flow, double now) {
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_entered(flow, LOBBY, COOP_LOBBY_ENTERED_OK, HOST, SELF, now));
}

static coop_lobby_flow_t guest_dialing(void) {
    coop_lobby_flow_t flow;
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &CONFIG));
    char card[COOP_LOBBY_CARD_MAX];
    card_of(card, KEY);
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_ENTER, coop_lobby_flow_join(&flow, LOBBY, 0.0));
    enter(&flow, 1.0);
    TEST_ASSERT_EQUAL(COOP_LOBBY_CHECKING, coop_lobby_flow_state(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_DIAL, coop_lobby_flow_card(&flow, LOBBY, card, KEY));
    TEST_ASSERT_EQUAL_UINT64(HOST, coop_lobby_flow_host_id(&flow));
    return flow;
}

static coop_lobby_flow_t guest_in_room(void) {
    coop_lobby_flow_t flow = guest_dialing();
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_connected(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_SEATING, coop_lobby_flow_state(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_seated(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_IN_ROOM, coop_lobby_flow_state(&flow));
    TEST_ASSERT_EQUAL_UINT32(0, coop_lobby_flow_reason(&flow));
    return flow;
}

static void test_a_welcome_seats_a_guest_straight_from_dialing(void) {
    coop_lobby_flow_t flow = guest_dialing();
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_seated(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_IN_ROOM, coop_lobby_flow_state(&flow));
}

static void test_a_host_creates_writes_its_card_and_ends_with_host_left(void) {
    coop_lobby_flow_t flow;
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &CONFIG));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_CREATE, coop_lobby_flow_host(&flow, 0.0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_entered(&flow, LOBBY, COOP_LOBBY_ENTERED_OK, HOST, SELF, 0.0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_kicked(&flow, 0)); /* no lobby yet */
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_WRITE_CARD, coop_lobby_flow_created(&flow, true, LOBBY));
    TEST_ASSERT_EQUAL(COOP_LOBBY_HOSTING, coop_lobby_flow_state(&flow));
    TEST_ASSERT_TRUE(coop_lobby_flow_is_host(&flow));
    TEST_ASSERT_EQUAL_UINT64(LOBBY, coop_lobby_flow_lobby(&flow));
    /* Members coming and going, the owner read again, and timers never end a host's run. */
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_member_left(&flow, LOBBY, OTHER));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_owner(&flow, LOBBY, OTHER));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_closed(&flow, COOP_CLOSE_LEFT, 1.0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_update(&flow, 1e9));
    TEST_ASSERT_EQUAL(COOP_LOBBY_HOSTING, coop_lobby_flow_state(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_join(&flow, LOBBY, 2.0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_leave(&flow));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_HOST_LEFT, coop_lobby_flow_reason(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_leave(&flow));

    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_CREATE, coop_lobby_flow_host(&flow, 0.0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_created(&flow, false, LOBBY));
    TEST_ASSERT_EQUAL_UINT32(COOP_LOBBY_END_CREATE_FAILED, coop_lobby_flow_reason(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_CREATE, coop_lobby_flow_host(&flow, 0.0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_created(&flow, true, 0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_CREATE, coop_lobby_flow_host(&flow, 0.0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_update(&flow, SERVICE_S - 0.1));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_update(&flow, SERVICE_S));
    TEST_ASSERT_EQUAL_UINT32(COOP_LOBBY_END_TIMEOUT, coop_lobby_flow_reason(&flow));
}

/* Steam drops a host's lobby when it loses its connection: the host's flow ends (its run is not
   the flow's) and can start again instead of hosting a lobby nobody can find. */
static void test_a_host_whose_lobby_the_service_dropped_ends_and_starts_again(void) {
    coop_lobby_flow_t flow;
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &CONFIG));
    coop_lobby_flow_host(&flow, 0.0);
    coop_lobby_flow_created(&flow, true, LOBBY);
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_kicked(&flow, LOBBY + 1));
    TEST_ASSERT_EQUAL(COOP_LOBBY_HOSTING, coop_lobby_flow_state(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_kicked(&flow, LOBBY));
    TEST_ASSERT_EQUAL_UINT32(COOP_LOBBY_END_KICKED, coop_lobby_flow_reason(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_CREATE, coop_lobby_flow_host(&flow, 1.0));
}

static void test_a_guest_reaches_the_room_and_a_join_request_mid_run_is_refused(void) {
    coop_lobby_flow_t flow = guest_in_room();
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_join(&flow, LOBBY + 1, 5.0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_host(&flow, 5.0));
    TEST_ASSERT_EQUAL_UINT64(LOBBY, coop_lobby_flow_lobby(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_member_left(&flow, LOBBY, OTHER));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_member_left(&flow, LOBBY, 0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_owner(&flow, LOBBY, HOST));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_card(&flow, LOBBY, "garbage", KEY));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_update(&flow, 1e9));
    TEST_ASSERT_EQUAL(COOP_LOBBY_IN_ROOM, coop_lobby_flow_state(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_leave(&flow));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_LEFT, coop_lobby_flow_reason(&flow));
    /* A zero lobby is refused from IDLE and from ENDED alike. */
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_join(&flow, 0, 6.0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ENDED, coop_lobby_flow_state(&flow));
    coop_lobby_flow_t fresh;
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&fresh, &CONFIG));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_join(&fresh, 0, 0.0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_IDLE, coop_lobby_flow_state(&fresh));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_ENTER, coop_lobby_flow_join(&flow, LOBBY + 1, 6.0));
    TEST_ASSERT_EQUAL_UINT32(0, coop_lobby_flow_reason(&flow));
}

/* Answers and events of a lobby this player left (queued before the leave, read after the next
   flow started) never touch the next flow. */
static void test_events_of_another_lobby_never_reach_the_flow(void) {
    const uint64_t old = LOBBY + 7;
    coop_lobby_flow_t flow;
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &CONFIG));
    coop_lobby_flow_join(&flow, LOBBY, 0.0);
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_kicked(&flow, old));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_entered(&flow, old, COOP_LOBBY_ENTERED_GONE, 0, SELF, 0.0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ENTERING, coop_lobby_flow_state(&flow));
    enter(&flow, 0.0);
    char card[COOP_LOBBY_CARD_MAX];
    card_of(card, KEY ^ 1u);
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_card(&flow, old, card, KEY));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_owner(&flow, old, OTHER));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_member_left(&flow, old, HOST));
    TEST_ASSERT_EQUAL(COOP_LOBBY_CHECKING, coop_lobby_flow_state(&flow));
    card_of(card, KEY);
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_DIAL, coop_lobby_flow_card(&flow, LOBBY, card, KEY));
}

/* The host left just as this player entered and the service handed it the lobby: it must not
   dial itself. One-account tests opt in. */
static void test_an_owner_that_is_this_player_reads_host_left(void) {
    coop_lobby_flow_t flow;
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &CONFIG));
    coop_lobby_flow_join(&flow, LOBBY, 0.0);
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_entered(&flow, LOBBY, COOP_LOBBY_ENTERED_OK, SELF, SELF, 0.0));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_HOST_LEFT, coop_lobby_flow_reason(&flow));
    coop_lobby_flow_config_t own = {.dial_own_lobby = true};
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &own));
    coop_lobby_flow_join(&flow, LOBBY, 0.0);
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_entered(&flow, LOBBY, COOP_LOBBY_ENTERED_OK, SELF, SELF, 0.0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_CHECKING, coop_lobby_flow_state(&flow));
    TEST_ASSERT_EQUAL_UINT64(SELF, coop_lobby_flow_host_id(&flow));
}

static void test_each_enter_answer_ends_with_its_own_reason(void) {
    const struct {
        coop_lobby_entered_t answer;
        uint64_t owner;
        uint32_t reason;
    } cases[] = {
        {COOP_LOBBY_ENTERED_FULL, HOST, COOP_LOBBY_END_FULL},
        {COOP_LOBBY_ENTERED_GONE, HOST, COOP_LOBBY_END_GONE},
        {COOP_LOBBY_ENTERED_DENIED, HOST, COOP_LOBBY_END_DENIED},
        {COOP_LOBBY_ENTERED_ERROR, HOST, COOP_LOBBY_END_ENTER_FAILED},
        {(coop_lobby_entered_t)99, HOST, COOP_LOBBY_END_ENTER_FAILED},
        {COOP_LOBBY_ENTERED_OK, 0, COOP_LOBBY_END_GONE},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        coop_lobby_flow_t flow;
        TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &CONFIG));
        coop_lobby_flow_join(&flow, LOBBY, 0.0);
        TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_entered(&flow, LOBBY, cases[i].answer, cases[i].owner, SELF, 0.0));
        TEST_ASSERT_EQUAL(COOP_LOBBY_ENDED, coop_lobby_flow_state(&flow));
        TEST_ASSERT_EQUAL_UINT32(cases[i].reason, coop_lobby_flow_reason(&flow));
    }
    coop_lobby_flow_t flow;
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &CONFIG));
    coop_lobby_flow_join(&flow, LOBBY, 0.0);
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_created(&flow, true, LOBBY));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_card(&flow, LOBBY, "p4.b0", KEY));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_connected(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_closed(&flow, COOP_CLOSE_FULL, 0.0));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ENTERING, coop_lobby_flow_state(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_update(&flow, SERVICE_S));
    TEST_ASSERT_EQUAL_UINT32(COOP_LOBBY_END_TIMEOUT, coop_lobby_flow_reason(&flow));
}

static void test_a_card_is_checked_before_any_dial(void) {
    char other[COOP_LOBBY_CARD_MAX];
    card_of(other, KEY ^ 1u);
    char later[64];
    snprintf(later, sizeof(later), "p%u.b0123456789abcdef", (unsigned)COOP_SESSION_PROTOCOL + 1u);
    const struct {
        const char *card;
        uint32_t reason;
    } cases[] = {{other, COOP_CLOSE_BUILD}, {later, COOP_CLOSE_VERSION}, {"junk", COOP_CLOSE_FORMAT}, {NULL, COOP_CLOSE_FORMAT}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        coop_lobby_flow_t flow;
        TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &CONFIG));
        coop_lobby_flow_join(&flow, LOBBY, 0.0);
        enter(&flow, 0.0);
        TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_card(&flow, LOBBY, cases[i].card, KEY));
        TEST_ASSERT_EQUAL_UINT32(cases[i].reason, coop_lobby_flow_reason(&flow));
        TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_connected(&flow));
        TEST_ASSERT_EQUAL(COOP_LOBBY_ENDED, coop_lobby_flow_state(&flow));
    }
}

static void test_a_missing_card_is_waited_for_then_ends_the_flow(void) {
    coop_lobby_flow_config_t config = {.card_timeout_s = 2.0f};
    coop_lobby_flow_t flow;
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &config));
    coop_lobby_flow_join(&flow, LOBBY, 0.0);
    enter(&flow, 10.0);
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_card(&flow, LOBBY, "", KEY));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_update(&flow, 11.9));
    TEST_ASSERT_EQUAL(COOP_LOBBY_CHECKING, coop_lobby_flow_state(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_update(&flow, 12.0));
    TEST_ASSERT_EQUAL_UINT32(COOP_LOBBY_END_NO_CARD, coop_lobby_flow_reason(&flow));
}

/* The host's service may not know a new member yet when its dial arrives: inside the grace a
   NOT_INVITED is dialed again; after it, it ends the flow. */
static void test_a_not_invited_inside_the_grace_is_dialed_again(void) {
    coop_lobby_flow_t flow = guest_dialing(); /* entered at 1.0 */
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_closed(&flow, COOP_CLOSE_NOT_INVITED, 1.2));
    TEST_ASSERT_EQUAL(COOP_LOBBY_DIALING, coop_lobby_flow_state(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_connected(&flow)); /* nothing is dialing now */
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_seated(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_DIALING, coop_lobby_flow_state(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_update(&flow, 1.2 + COOP_LOBBY_REDIAL_S - 0.01));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_DIAL, coop_lobby_flow_update(&flow, 1.2 + COOP_LOBBY_REDIAL_S));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_update(&flow, 1.2 + COOP_LOBBY_REDIAL_S));
    /* Any other end inside the grace still ends it. */
    coop_lobby_flow_t other = guest_dialing();
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_closed(&other, NET_LINK_REASON_UNREACHABLE, 1.2));
    /* Past the grace, NOT_INVITED is final. */
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_closed(&flow, COOP_CLOSE_NOT_INVITED, 1.0 + GRACE_S - 0.01));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_DIAL, coop_lobby_flow_update(&flow, 1.0 + GRACE_S + COOP_LOBBY_REDIAL_S));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_closed(&flow, COOP_CLOSE_NOT_INVITED, 1.0 + GRACE_S));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, coop_lobby_flow_reason(&flow));
    /* Seated guests are never redialed. */
    coop_lobby_flow_t seated = guest_in_room();
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_closed(&seated, COOP_CLOSE_NOT_INVITED, 1.2));
}

/* Before its seat a guest has nothing to lose, and its host leaving the lobby ends it; a seated
   guest leaves the lobby and plays on, and ends only when its session says the host left. */
static void test_the_host_leaving_ends_an_unseated_guest_and_a_seated_one_by_its_session(void) {
    for (int way = 0; way < 4; way++) {
        for (int stage = 0; stage < 4; stage++) {
            coop_lobby_flow_t flow;
            TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &CONFIG));
            char card[COOP_LOBBY_CARD_MAX];
            card_of(card, KEY);
            coop_lobby_flow_join(&flow, LOBBY, 0.0);
            enter(&flow, 0.0);
            if (stage >= 1) {
                coop_lobby_flow_card(&flow, LOBBY, card, KEY);
            }
            if (stage >= 2) {
                coop_lobby_flow_connected(&flow);
            }
            if (stage >= 3) {
                coop_lobby_flow_seated(&flow);
            }
            coop_lobby_action_t action = way == 0   ? coop_lobby_flow_owner(&flow, LOBBY, OTHER)
                                         : way == 1 ? coop_lobby_flow_owner(&flow, LOBBY, 0)
                                         : way == 2 ? coop_lobby_flow_member_left(&flow, LOBBY, HOST)
                                                    : coop_lobby_flow_closed(&flow, COOP_CLOSE_HOST_LEFT, 0.0);
            if (way == 3 && stage == 0) {
                TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, action); /* no link yet */
                continue;
            }
            if (way < 3 && stage == 3) {
                TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE_LOBBY, action);
                TEST_ASSERT_EQUAL(COOP_LOBBY_IN_ROOM, coop_lobby_flow_state(&flow));
                continue;
            }
            TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, action);
            TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_HOST_LEFT, coop_lobby_flow_reason(&flow));
        }
    }
}

static void test_link_and_session_ends_pass_through(void) {
    const uint32_t reasons[] = {COOP_CLOSE_NOT_INVITED, NET_LINK_REASON_UNREACHABLE, NET_LINK_REASON_TIMEOUT, COOP_CLOSE_FULL, COOP_CLOSE_BUILD, COOP_CLOSE_GAME_FIRST};
    for (size_t i = 0; i < sizeof(reasons) / sizeof(reasons[0]); i++) {
        coop_lobby_flow_t flow = guest_in_room();
        TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_closed(&flow, reasons[i], 2.0));
        TEST_ASSERT_EQUAL_UINT32(reasons[i], coop_lobby_flow_reason(&flow));
    }
    coop_lobby_flow_t flow = guest_in_room();
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_closed(&flow, 0, 2.0));
    TEST_ASSERT_EQUAL_UINT32(NET_LINK_REASON_REMOTE_CLOSE, coop_lobby_flow_reason(&flow));
}

/* KICKED, an owner change and a member's leave, each alone and all together: a seated guest
   stays seated and a host keeps hosting (or, kicked, ends only its lobby); an unseated guest
   ends. The run itself ends by its session or this player's leave. */
static void test_a_lobby_event_never_ends_a_seated_run(void) {
    for (int event = 0; event < 4; event++) {
        coop_lobby_flow_t flow = guest_in_room();
        if (event == 0 || event == 3) {
            TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_kicked(&flow, LOBBY));
        }
        /* The host gone from the lobby: the seated guest leaves it too, and only it. */
        TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_owner(&flow, LOBBY, HOST));
        TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_member_left(&flow, LOBBY, OTHER));
        if (event == 1 || event == 3) {
            TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE_LOBBY, coop_lobby_flow_owner(&flow, LOBBY, OTHER));
            TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE_LOBBY, coop_lobby_flow_owner(&flow, LOBBY, 0));
        }
        if (event == 2 || event == 3) {
            TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE_LOBBY, coop_lobby_flow_member_left(&flow, LOBBY, HOST));
        }
        TEST_ASSERT_EQUAL(COOP_LOBBY_IN_ROOM, coop_lobby_flow_state(&flow));
        TEST_ASSERT_EQUAL_UINT32(0, coop_lobby_flow_reason(&flow));
        TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_closed(&flow, COOP_CLOSE_HOST_LEFT, 9.0));
        TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_HOST_LEFT, coop_lobby_flow_reason(&flow));

        coop_lobby_flow_t host;
        TEST_ASSERT_TRUE(coop_lobby_flow_init(&host, &CONFIG));
        coop_lobby_flow_host(&host, 0.0);
        coop_lobby_flow_created(&host, true, LOBBY);
        TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_owner(&host, LOBBY, OTHER));
        TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_member_left(&host, LOBBY, OTHER));
        TEST_ASSERT_EQUAL(COOP_LOBBY_HOSTING, coop_lobby_flow_state(&host));
        if (event == 0 || event == 3) {
            TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_kicked(&host, LOBBY));
            TEST_ASSERT_EQUAL_UINT32(COOP_LOBBY_END_KICKED, coop_lobby_flow_reason(&host));
        }
    }
    coop_lobby_flow_t seating = guest_dialing();
    coop_lobby_flow_connected(&seating);
    TEST_ASSERT_EQUAL(COOP_LOBBY_SEATING, coop_lobby_flow_state(&seating));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_kicked(&seating, LOBBY));
    TEST_ASSERT_EQUAL_UINT32(COOP_LOBBY_END_KICKED, coop_lobby_flow_reason(&seating));
}

/* A lobby call the service refuses at once ends the flow with the end its answer would have. */
static void test_a_refused_service_call_ends_the_flow(void) {
    coop_lobby_flow_t flow;
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &CONFIG));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_refused(&flow));
    coop_lobby_flow_host(&flow, 0.0);
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_refused(&flow));
    TEST_ASSERT_EQUAL_UINT32(COOP_LOBBY_END_CREATE_FAILED, coop_lobby_flow_reason(&flow));
    coop_lobby_flow_host(&flow, 0.0);
    coop_lobby_flow_created(&flow, true, LOBBY);
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_refused(&flow)); /* the card's write */
    TEST_ASSERT_EQUAL_UINT32(COOP_LOBBY_END_CREATE_FAILED, coop_lobby_flow_reason(&flow));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_refused(&flow));
    coop_lobby_flow_join(&flow, LOBBY, 0.0);
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_refused(&flow));
    TEST_ASSERT_EQUAL_UINT32(COOP_LOBBY_END_ENTER_FAILED, coop_lobby_flow_reason(&flow));
    coop_lobby_flow_t room = guest_in_room();
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_refused(&room));
    TEST_ASSERT_EQUAL(COOP_LOBBY_IN_ROOM, coop_lobby_flow_state(&room));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_NONE, coop_lobby_flow_refused(NULL));
}

// #endregion

static void test_configs_out_of_range_are_refused(void) {
    coop_lobby_flow_t flow;
    const coop_lobby_flow_config_t bad[] = {{.service_timeout_s = 0.5f}, {.service_timeout_s = 121.0f}, {.card_timeout_s = 0.25f}, {.card_timeout_s = 61.0f}, {.card_timeout_s = -1.0f}, {.admit_grace_s = 0.25f}, {.admit_grace_s = 31.0f}};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        TEST_ASSERT_FALSE(coop_lobby_flow_init(&flow, &bad[i]));
    }
    TEST_ASSERT_FALSE(coop_lobby_flow_init(NULL, NULL));
    /* Zero picks a default inside each range. */
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, NULL));
    TEST_ASSERT_TRUE(flow.config.service_timeout_s >= 1.0f && flow.config.service_timeout_s <= 120.0f);
    TEST_ASSERT_TRUE(flow.config.card_timeout_s >= 0.5f && flow.config.card_timeout_s <= 60.0f);
    TEST_ASSERT_TRUE(flow.config.admit_grace_s >= 0.5f && flow.config.admit_grace_s <= 30.0f);
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &(coop_lobby_flow_config_t){.service_timeout_s = 1.0f, .card_timeout_s = 60.0f}));
}

static void test_every_end_and_state_has_its_own_name(void) {
    const uint32_t ends[] = {COOP_LOBBY_END_CREATE_FAILED, COOP_LOBBY_END_FULL, COOP_LOBBY_END_GONE, COOP_LOBBY_END_DENIED, COOP_LOBBY_END_ENTER_FAILED, COOP_LOBBY_END_NO_CARD, COOP_LOBBY_END_TIMEOUT, COOP_LOBBY_END_KICKED, COOP_CLOSE_NOT_INVITED, COOP_CLOSE_HOST_LEFT, NET_LINK_REASON_UNREACHABLE};
    size_t count = sizeof(ends) / sizeof(ends[0]);
    for (size_t i = 0; i < count; i++) {
        const char *name = coop_lobby_end_name(ends[i]);
        TEST_ASSERT_TRUE(strcmp(name, "unknown") != 0 && name[0] != '\0');
        for (size_t j = 0; j < i; j++) {
            TEST_ASSERT_TRUE(strcmp(name, coop_lobby_end_name(ends[j])) != 0);
        }
    }
    for (int s = COOP_LOBBY_IDLE; s <= COOP_LOBBY_ENDED; s++) {
        TEST_ASSERT_TRUE(strcmp(coop_lobby_state_name((coop_lobby_state_t)s), "unknown") != 0);
    }
}


int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_a_card_reads_back_as_its_own_build);
    RUN_TEST(test_another_protocol_reads_version_whatever_follows);
    RUN_TEST(test_a_card_that_does_not_parse_reads_format);
    RUN_TEST(test_an_overlong_text_is_not_read_past_the_cap);
    RUN_TEST(test_a_long_card_of_another_protocol_reads_version);
    RUN_TEST(test_every_single_byte_change_of_a_card_is_refused);
    RUN_TEST(test_members_are_admitted_and_admission_alone_holds_nothing);
    RUN_TEST(test_a_seated_player_is_held_and_a_refused_member_is_not);
    RUN_TEST(test_without_keep_seats_a_departed_player_is_not_held);
    RUN_TEST(test_a_welcome_seats_a_guest_straight_from_dialing);
    RUN_TEST(test_a_host_creates_writes_its_card_and_ends_with_host_left);
    RUN_TEST(test_a_host_whose_lobby_the_service_dropped_ends_and_starts_again);
    RUN_TEST(test_a_guest_reaches_the_room_and_a_join_request_mid_run_is_refused);
    RUN_TEST(test_events_of_another_lobby_never_reach_the_flow);
    RUN_TEST(test_an_owner_that_is_this_player_reads_host_left);
    RUN_TEST(test_each_enter_answer_ends_with_its_own_reason);
    RUN_TEST(test_a_card_is_checked_before_any_dial);
    RUN_TEST(test_a_missing_card_is_waited_for_then_ends_the_flow);
    RUN_TEST(test_a_not_invited_inside_the_grace_is_dialed_again);
    RUN_TEST(test_the_host_leaving_ends_an_unseated_guest_and_a_seated_one_by_its_session);
    RUN_TEST(test_a_lobby_event_never_ends_a_seated_run);
    RUN_TEST(test_a_refused_service_call_ends_the_flow);
    RUN_TEST(test_link_and_session_ends_pass_through);
    RUN_TEST(test_configs_out_of_range_are_refused);
    RUN_TEST(test_every_end_and_state_has_its_own_name);
    return UNITY_END();
}
