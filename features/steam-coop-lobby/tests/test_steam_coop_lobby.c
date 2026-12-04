/* The binding fed Steam's lobby events by a double of the service, no Steam: what it asks of the
   lobby, what it hands the game, and two real coop sessions on net-link's simulator showing that
   no lobby event closes a seated run on either side. */

#include "features/net_link/net_link_sim.h"
#include "steam_coop_lobby_internal.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

#define KEY 0x0123456789ABCDEFull
#define LOBBY_BASE ((1ull << 56) | (8ull << 52) | (0x40000ull << 32))
#define LOBBY (LOBBY_BASE | 0x1234ull)
#define OTHER_LOBBY (LOBBY_BASE | 0x5678ull)
#define MEMBER_BASE ((1ull << 56) | (1ull << 52) | (1ull << 32))
#define HOST (MEMBER_BASE | 11u)
#define GUEST (MEMBER_BASE | 22u)
#define OTHER (MEMBER_BASE | 33u)

static const coop_lobby_flow_config_t FLOW = {.service_timeout_s = 8.0f, .card_timeout_s = 3.0f, .admit_grace_s = 4.0f};

/* ---- a lobby service with no Steam behind it ---- */

/* It keeps steam_lobby's one-lobby state: a create or an enter waits for its answer, and while
   the process holds a lobby or a call is out, a create, or an enter of another lobby, is
   refused. Leave and forget both free it; only leave counts as taking the account out. */
typedef struct fake {
    bool refuse_create, refuse_join, refuse_set_data;
    int creates, joins, leaves, forgets, set_datas, presence_on;
    uint64_t current, entering;
    bool creating;
    uint32_t created_size;
    char card[COOP_LOBBY_CARD_READ_MAX];
    steam_lobby_read_t card_read; /* NONE until the lobby is entered or made */
    char keys_read[8][32];
    int key_reads;
    uint64_t members[STEAM_LOBBY_MEMBERS_MAX];
    uint32_t member_count;
    uint64_t self;
    steam_lobby_event_t events[64];
    int event_head, event_count;
} fake_t;

static bool f_create(void *user, uint32_t max_members) {
    fake_t *f = user;
    f->creates++;
    f->created_size = max_members;
    if (f->refuse_create || f->current != 0 || f->entering != 0 || f->creating) {
        return false;
    }
    f->creating = true;
    return true;
}
static bool f_join(void *user, uint64_t lobby) {
    fake_t *f = user;
    f->joins++;
    if (f->refuse_join || f->entering != 0 || f->creating || (f->current != 0 && f->current != lobby)) {
        return false;
    }
    f->entering = lobby;
    return true;
}
static void f_free(fake_t *f) {
    f->current = 0;
    f->entering = 0;
    f->creating = false;
}
static void f_leave(void *user) {
    ((fake_t *)user)->leaves++;
    f_free(user);
}
static void f_forget(void *user) {
    ((fake_t *)user)->forgets++;
    f_free(user);
}
static bool f_set_data(void *user, const char *key, const char *value) {
    fake_t *f = user;
    f->set_datas++;
    if (f->refuse_set_data || strcmp(key, COOP_LOBBY_CARD_KEY) != 0) {
        return false;
    }
    snprintf(f->card, sizeof(f->card), "%s", value);
    f->card_read = STEAM_LOBBY_READ_OK;
    return true;
}
static steam_lobby_read_t f_data(void *user, const char *key, char *out, size_t size) {
    fake_t *f = user;
    if (f->key_reads < 8) {
        snprintf(f->keys_read[f->key_reads], sizeof(f->keys_read[0]), "%s", key);
    }
    f->key_reads++;
    out[0] = '\0';
    if (f->card_read == STEAM_LOBBY_READ_OK) {
        snprintf(out, size, "%s", f->card);
    }
    return f->card_read;
}
static uint32_t f_members(void *user, uint64_t *out, uint32_t capacity) {
    fake_t *f = user;
    uint32_t n = f->member_count < capacity ? f->member_count : capacity;
    memcpy(out, f->members, n * sizeof(uint64_t));
    return n;
}
static bool f_presence(void *user, bool on) {
    ((fake_t *)user)->presence_on += on ? 1 : 0;
    return true;
}
static bool f_next(void *user, steam_lobby_event_t *out) {
    fake_t *f = user;
    if (f->event_count == 0) {
        return false;
    }
    *out = f->events[f->event_head];
    f->event_head = (f->event_head + 1) % 64;
    f->event_count--;
    if (out->type == STEAM_LOBBY_EVENT_CREATED && f->creating) {
        f->creating = false;
        f->current = out->ok ? out->lobby : 0;
    } else if (out->type == STEAM_LOBBY_EVENT_ENTERED && out->lobby == f->entering) {
        f->entering = 0;
        f->current = out->enter == STEAM_LOBBY_ENTER_OK ? out->lobby : f->current;
    }
    return true;
}
static uint64_t f_self(void *user) { return ((fake_t *)user)->self; }

static steam_lobby_event_t *feed(fake_t *f, steam_lobby_event_type_t type, uint64_t lobby, uint64_t member) {
    steam_lobby_event_t *e = &f->events[(f->event_head + f->event_count) % 64];
    memset(e, 0, sizeof(*e));
    e->type = type;
    e->lobby = lobby;
    e->member = member;
    e->ok = true;
    e->enter = STEAM_LOBBY_ENTER_OK;
    f->event_count++;
    return e;
}

typedef struct side {
    fake_t fake;
    steam_coop_lobby_service_t service;
    steam_coop_lobby_t *binding;
} side_t;

static void open_side(side_t *s, uint64_t self, uint16_t dial_local_port) {
    memset(s, 0, sizeof(*s));
    s->fake.self = self;
    s->service = (steam_coop_lobby_service_t){&s->fake, f_create, f_join, f_leave, f_forget, f_set_data, f_data, f_members, f_presence, f_next, f_self};
    steam_coop_lobby_config_t config = {.build_key = KEY, .max_members = 2, .virtual_port = 7, .flow = FLOW, .dial_local_port = dial_local_port};
    s->binding = steam_coop_lobby_create_with_service(&config, &s->service);
    TEST_ASSERT_NOT_NULL(s->binding);
}

static steam_coop_lobby_event_t next(side_t *s) {
    steam_coop_lobby_event_t e;
    steam_coop_lobby_next_event(s->binding, &e);
    return e;
}

static void expect_none(side_t *s) {
    steam_coop_lobby_event_t e;
    TEST_ASSERT_FALSE_MESSAGE(steam_coop_lobby_next_event(s->binding, &e), "an event came that should not");
    TEST_ASSERT_EQUAL(0, e.type);
}

static void expect(side_t *s, steam_coop_lobby_event_type_t type, uint32_t reason) {
    steam_coop_lobby_event_t e = next(s);
    TEST_ASSERT_EQUAL(type, e.type);
    TEST_ASSERT_EQUAL_UINT32(reason, e.reason);
}

static void host_to_hosting(side_t *s, double now) {
    TEST_ASSERT_TRUE(steam_coop_lobby_host(s->binding, now));
    feed(&s->fake, STEAM_LOBBY_EVENT_CREATED, LOBBY, 0);
    steam_coop_lobby_update(s->binding, now);
    expect(s, STEAM_COOP_LOBBY_EVENT_HOSTING, 0);
}

static void guest_into(side_t *s, uint64_t lobby, uint64_t owner, const char *card, double now) {
    TEST_ASSERT_TRUE(steam_coop_lobby_join(s->binding, lobby, now));
    if (card != NULL) {
        snprintf(s->fake.card, sizeof(s->fake.card), "%s", card);
        s->fake.card_read = STEAM_LOBBY_READ_OK;
    }
    feed(&s->fake, STEAM_LOBBY_EVENT_ENTERED, lobby, owner);
    steam_coop_lobby_update(s->binding, now);
}

static void guest_to_dial(side_t *s, const char *card, double now) { guest_into(s, LOBBY, HOST, card, now); }

static const char *own_card(void) {
    static char card[COOP_LOBBY_CARD_MAX];
    coop_lobby_card_write(card, sizeof(card), KEY);
    return card;
}

/* ---- tests ---- */

static void test_a_host_makes_the_lobby_writes_its_card_and_closes_it(void) {
    side_t h;
    open_side(&h, HOST, 0);
    host_to_hosting(&h, 0.0);
    TEST_ASSERT_EQUAL_INT(1, h.fake.creates);
    TEST_ASSERT_EQUAL_UINT32(2, h.fake.created_size);
    TEST_ASSERT_EQUAL_STRING(own_card(), h.fake.card);
    TEST_ASSERT_EQUAL_INT(1, h.fake.presence_on);
    TEST_ASSERT_FALSE(steam_coop_lobby_host(h.binding, 1.0));
    TEST_ASSERT_FALSE(steam_coop_lobby_join(h.binding, OTHER_LOBBY, 1.0));
    expect_none(&h);
    steam_coop_lobby_leave(h.binding);
    expect(&h, STEAM_COOP_LOBBY_EVENT_LOBBY_LOST, COOP_CLOSE_HOST_LEFT);
    TEST_ASSERT_EQUAL_INT(1, h.fake.leaves);
    steam_coop_lobby_destroy(h.binding);
    TEST_ASSERT_EQUAL_INT(1, h.fake.leaves); /* nothing ran, nothing left again */
}

/* Steam refusing a call at once ends the flow with that call's end, and the lobby is left. */
static void test_steam_refusing_a_call_at_once_ends_the_flow(void) {
    side_t s;
    open_side(&s, HOST, 0);
    s.fake.refuse_create = true;
    TEST_ASSERT_TRUE(steam_coop_lobby_host(s.binding, 0.0));
    expect(&s, STEAM_COOP_LOBBY_EVENT_LOBBY_LOST, COOP_LOBBY_END_CREATE_FAILED);
    s.fake.refuse_create = false;
    s.fake.refuse_set_data = true;
    TEST_ASSERT_TRUE(steam_coop_lobby_host(s.binding, 0.0));
    feed(&s.fake, STEAM_LOBBY_EVENT_CREATED, LOBBY, 0);
    steam_coop_lobby_update(s.binding, 0.0);
    expect(&s, STEAM_COOP_LOBBY_EVENT_LOBBY_LOST, COOP_LOBBY_END_CREATE_FAILED);
    expect_none(&s);
    TEST_ASSERT_EQUAL_INT(0, s.fake.presence_on);
    TEST_ASSERT_EQUAL_INT(2, s.fake.leaves);
    steam_coop_lobby_destroy(s.binding);

    side_t g;
    open_side(&g, GUEST, 0);
    g.fake.refuse_join = true;
    TEST_ASSERT_TRUE(steam_coop_lobby_join(g.binding, LOBBY, 0.0));
    expect(&g, STEAM_COOP_LOBBY_EVENT_ENDED, COOP_LOBBY_END_ENTER_FAILED);
    TEST_ASSERT_FALSE(steam_coop_lobby_join(g.binding, 0, 0.0));
    TEST_ASSERT_FALSE(steam_coop_lobby_join(g.binding, HOST, 0.0)); /* not a lobby id */
    expect_none(&g);
    /* A guest link Steam will not open ends the flow (no SDK here, or Steam not started). */
    g.fake.refuse_join = false;
    guest_to_dial(&g, own_card(), 1.0);
    expect(&g, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
    steam_net_link_config_t link = {0};
    TEST_ASSERT_NULL(steam_coop_lobby_open_guest_link(g.binding, &link));
    expect(&g, STEAM_COOP_LOBBY_EVENT_ENDED, NET_LINK_REASON_TRANSPORT);
    steam_coop_lobby_destroy(g.binding);
}

/* Steam's answers to an enter end a guest with their own reason, and leave it free to enter
   again: nothing of the refused lobby is held. */
static void test_steam_refusing_an_enter_ends_the_guest_with_its_answer(void) {
    const steam_lobby_enter_t answers[] = {STEAM_LOBBY_ENTER_FULL, STEAM_LOBBY_ENTER_GONE, STEAM_LOBBY_ENTER_DENIED};
    const uint32_t reasons[] = {COOP_LOBBY_END_FULL, COOP_LOBBY_END_GONE, COOP_LOBBY_END_DENIED};
    for (int i = 0; i < 3; i++) {
        side_t g;
        open_side(&g, GUEST, 0);
        TEST_ASSERT_TRUE(steam_coop_lobby_join(g.binding, LOBBY, 0.0));
        feed(&g.fake, STEAM_LOBBY_EVENT_ENTERED, LOBBY, 0)->enter = answers[i];
        steam_coop_lobby_update(g.binding, 0.0);
        expect(&g, STEAM_COOP_LOBBY_EVENT_ENDED, reasons[i]);
        expect_none(&g);
        TEST_ASSERT_EQUAL_INT(0, g.fake.key_reads);
        guest_to_dial(&g, own_card(), 1.0);
        expect(&g, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
        steam_coop_lobby_destroy(g.binding);
    }
}

/* The card is read only under its key, before any dial, and gives no address: the guest dials
   the owner over P2P, or 127.0.0.1 only when the game set the port from an explicit flag. */
static void test_lobby_data_never_names_the_address(void) {
    side_t g;
    open_side(&g, GUEST, 0);
    char addressed[64];
    snprintf(addressed, sizeof(addressed), "%s.t ip:127.0.0.1:9", own_card());
    guest_to_dial(&g, addressed, 0.0);
    expect(&g, STEAM_COOP_LOBBY_EVENT_ENDED, COOP_CLOSE_FORMAT);
    guest_to_dial(&g, own_card(), 0.0);
    expect(&g, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
    for (int i = 0; i < g.fake.key_reads && i < 8; i++) {
        TEST_ASSERT_EQUAL_STRING(COOP_LOBBY_CARD_KEY, g.fake.keys_read[i]);
    }
    steam_coop_lobby_target_t target;
    TEST_ASSERT_TRUE(steam_coop_lobby_dial_target(g.binding, &target));
    TEST_ASSERT_TRUE(target.steam_id == HOST);
    TEST_ASSERT_EQUAL_INT(7, target.virtual_port);
    TEST_ASSERT_EQUAL_UINT16(0, target.local_port);
    steam_coop_lobby_destroy(g.binding);

    /* With the flag: the lobby's owner is this account (two windows of one), the card is still
       checked, and the dial goes to 127.0.0.1. */
    side_t local;
    open_side(&local, HOST, 27015);
    TEST_ASSERT_TRUE(steam_coop_lobby_join(local.binding, LOBBY, 0.0));
    char other[COOP_LOBBY_CARD_MAX];
    coop_lobby_card_write(other, sizeof(other), KEY ^ 1u);
    snprintf(local.fake.card, sizeof(local.fake.card), "%s", other);
    local.fake.card_read = STEAM_LOBBY_READ_OK;
    feed(&local.fake, STEAM_LOBBY_EVENT_ENTERED, LOBBY, HOST);
    steam_coop_lobby_update(local.binding, 0.0);
    expect(&local, STEAM_COOP_LOBBY_EVENT_ENDED, COOP_CLOSE_BUILD);
    TEST_ASSERT_FALSE(steam_coop_lobby_dial_target(local.binding, &target));
    guest_to_dial(&local, own_card(), 1.0);
    expect(&local, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
    TEST_ASSERT_TRUE(steam_coop_lobby_dial_target(local.binding, &target));
    TEST_ASSERT_TRUE(target.steam_id == 0);
    TEST_ASSERT_EQUAL_UINT16(27015, target.local_port);
    steam_coop_lobby_destroy(local.binding);

    /* Without the flag, an owner that is this account is a host that left. */
    side_t plain;
    open_side(&plain, HOST, 0);
    guest_to_dial(&plain, own_card(), 0.0);
    expect(&plain, STEAM_COOP_LOBBY_EVENT_ENDED, COOP_CLOSE_HOST_LEFT);
    steam_coop_lobby_destroy(plain.binding);
}

/* Two windows of one account share one membership, and Steam takes the account out for both
   when either leaves. The flagged second window therefore forgets every lobby its account owns
   and never leaves it: it is free for the host's next lobby and for a retry after a timed-out
   enter. A friend's lobby it leaves as anyone does, and dials over P2P. */
static void test_one_account_windows_keep_the_shared_lobby(void) {
    side_t g;
    open_side(&g, HOST, 27015);
    guest_to_dial(&g, "junk", 0.0);
    expect(&g, STEAM_COOP_LOBBY_EVENT_ENDED, COOP_CLOSE_FORMAT);
    guest_to_dial(&g, own_card(), 1.0);
    expect(&g, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
    steam_coop_lobby_leave(g.binding);
    expect(&g, STEAM_COOP_LOBBY_EVENT_ENDED, COOP_CLOSE_LEFT);
    /* Back at the menu; the host closed that lobby and made another. */
    guest_into(&g, OTHER_LOBBY, HOST, own_card(), 2.0);
    expect(&g, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
    steam_coop_lobby_target_t target;
    TEST_ASSERT_TRUE(steam_coop_lobby_dial_target(g.binding, &target));
    TEST_ASSERT_EQUAL_UINT16(27015, target.local_port);
    steam_coop_lobby_destroy(g.binding);
    TEST_ASSERT_EQUAL_INT(0, g.fake.leaves);
    TEST_ASSERT_TRUE(g.fake.forgets >= 3);

    /* An enter Steam never answers times out, and the retry goes ahead. */
    side_t w;
    open_side(&w, HOST, 27015);
    TEST_ASSERT_TRUE(steam_coop_lobby_join(w.binding, LOBBY, 0.0));
    steam_coop_lobby_update(w.binding, (double)FLOW.service_timeout_s + 1.0);
    expect(&w, STEAM_COOP_LOBBY_EVENT_ENDED, COOP_LOBBY_END_TIMEOUT);
    guest_to_dial(&w, own_card(), (double)FLOW.service_timeout_s + 2.0);
    expect(&w, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
    steam_coop_lobby_destroy(w.binding);
    TEST_ASSERT_EQUAL_INT(0, w.fake.leaves);

    /* The flag on, a friend's lobby: dialed over P2P and left as usual. */
    side_t f;
    open_side(&f, GUEST, 27015);
    guest_to_dial(&f, own_card(), 0.0);
    expect(&f, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
    TEST_ASSERT_TRUE(steam_coop_lobby_dial_target(f.binding, &target));
    TEST_ASSERT_TRUE(target.steam_id == HOST);
    TEST_ASSERT_EQUAL_INT(7, target.virtual_port);
    TEST_ASSERT_EQUAL_UINT16(0, target.local_port);
    steam_coop_lobby_leave(f.binding);
    expect(&f, STEAM_COOP_LOBBY_EVENT_ENDED, COOP_CLOSE_LEFT);
    TEST_ASSERT_EQUAL_INT(1, f.fake.leaves);
    TEST_ASSERT_EQUAL_INT(0, f.fake.forgets);
    steam_coop_lobby_destroy(f.binding);

    /* A flagged host whose member list reads empty keeps its lobby: only Steam's events end it. */
    side_t h;
    open_side(&h, HOST, 27015);
    host_to_hosting(&h, 0.0);
    steam_coop_lobby_update(h.binding, 1.0);
    expect_none(&h);
    steam_coop_lobby_leave(h.binding);
    expect(&h, STEAM_COOP_LOBBY_EVENT_LOBBY_LOST, COOP_CLOSE_HOST_LEFT);
    TEST_ASSERT_EQUAL_INT(1, h.fake.leaves);
    steam_coop_lobby_destroy(h.binding);
}

static void test_the_flag_parses_one_loopback_port_and_refuses_the_rest(void) {
    const char *ok[] = {"game", "--dial-local", "127.0.0.1:27015"};
    TEST_ASSERT_EQUAL_UINT16(27015, steam_coop_lobby_parse_dial_local(3, ok));
    const char *edge[] = {"game", "+connect_lobby", "1", "--dial-local", "127.0.0.1:65535"};
    TEST_ASSERT_EQUAL_UINT16(65535, steam_coop_lobby_parse_dial_local(5, edge));
    const char *refused[][3] = {
        {"game", "--dial-local", "127.0.0.1:0"},     {"game", "--dial-local", "127.0.0.1:65536"}, {"game", "--dial-local", "127.0.0.1:027015"},
        {"game", "--dial-local", "127.0.0.1:+5"},    {"game", "--dial-local", "127.0.0.1:"},      {"game", "--dial-local", "127.0.0.1"},
        {"game", "--dial-local", "192.168.0.2:5"},   {"game", "--dial-local", "localhost:5"},     {"game", "--dial-local", "127.0.0.10:5"},
        {"game", "--dial-local", "127.0.0.1:5 "},    {"game", "--dial-local", "127.0.0.1:123456"}, {"game", "--dial-local=127.0.0.1:5", "x"},
    };
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
        TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, steam_coop_lobby_parse_dial_local(3, refused[i]), refused[i][2]);
    }
    const char *twice[] = {"game", "--dial-local", "127.0.0.1:5", "--dial-local", "127.0.0.1:5"};
    TEST_ASSERT_EQUAL_UINT16(0, steam_coop_lobby_parse_dial_local(5, twice));
    const char *dangling[] = {"game", "--dial-local"};
    TEST_ASSERT_EQUAL_UINT16(0, steam_coop_lobby_parse_dial_local(2, dangling));
    const char *holes[] = {"game", NULL, "--dial-local", NULL};
    TEST_ASSERT_EQUAL_UINT16(0, steam_coop_lobby_parse_dial_local(4, holes));
    TEST_ASSERT_EQUAL_UINT16(0, steam_coop_lobby_parse_dial_local(1, ok));
    TEST_ASSERT_EQUAL_UINT16(0, steam_coop_lobby_parse_dial_local(3, NULL));
}

/* A NOT_INVITED inside the admission grace: the game destroyed the refused link and session when
   it reported the close; the next DIAL comes after the redial wait and is the only open allowed. */
static void test_a_redial_hands_out_one_dial_after_the_wait(void) {
    side_t g;
    open_side(&g, GUEST, 0);
    guest_to_dial(&g, own_card(), 1.0);
    expect(&g, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
    steam_coop_lobby_target_t target;
    TEST_ASSERT_TRUE(steam_coop_lobby_dial_target(g.binding, &target));
    steam_coop_lobby_closed(g.binding, COOP_CLOSE_NOT_INVITED, 1.5);
    TEST_ASSERT_FALSE(steam_coop_lobby_dial_target(g.binding, &target));
    steam_net_link_config_t link = {0};
    TEST_ASSERT_NULL(steam_coop_lobby_open_guest_link(g.binding, &link));
    steam_coop_lobby_update(g.binding, 1.5 + COOP_LOBBY_REDIAL_S - 0.01);
    expect_none(&g);
    steam_coop_lobby_update(g.binding, 1.5 + COOP_LOBBY_REDIAL_S);
    expect(&g, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
    TEST_ASSERT_TRUE(steam_coop_lobby_dial_target(g.binding, &target));
    expect_none(&g);
    /* Past the grace the same refusal is final. */
    steam_coop_lobby_closed(g.binding, COOP_CLOSE_NOT_INVITED, 1.0 + (double)FLOW.admit_grace_s);
    expect(&g, STEAM_COOP_LOBBY_EVENT_ENDED, COOP_CLOSE_NOT_INVITED);
    steam_coop_lobby_destroy(g.binding);
}

/* Join requests are handed to the game, never followed: in a run the flow refuses a new one
   until the player leaves. */
static void test_an_invite_during_a_run_is_the_games_to_show(void) {
    side_t g;
    open_side(&g, GUEST, 0);
    guest_to_dial(&g, own_card(), 0.0);
    expect(&g, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
    steam_coop_lobby_seated(g.binding);
    expect(&g, STEAM_COOP_LOBBY_EVENT_IN_ROOM, 0);
    steam_coop_lobby_seated(g.binding);
    expect_none(&g);
    feed(&g.fake, STEAM_LOBBY_EVENT_JOIN_REQUESTED, OTHER_LOBBY, 0);
    steam_coop_lobby_update(g.binding, 1.0);
    steam_coop_lobby_event_t e = next(&g);
    TEST_ASSERT_EQUAL(STEAM_COOP_LOBBY_EVENT_JOIN_REQUESTED, e.type);
    TEST_ASSERT_TRUE(e.lobby == OTHER_LOBBY);
    TEST_ASSERT_EQUAL(COOP_LOBBY_IN_ROOM, coop_lobby_flow_state(steam_coop_lobby_flow(g.binding)));
    TEST_ASSERT_FALSE(steam_coop_lobby_join(g.binding, OTHER_LOBBY, 1.0));
    steam_coop_lobby_leave(g.binding);
    expect(&g, STEAM_COOP_LOBBY_EVENT_ENDED, COOP_CLOSE_LEFT);
    TEST_ASSERT_TRUE(steam_coop_lobby_join(g.binding, OTHER_LOBBY, 1.0));
    TEST_ASSERT_TRUE(coop_lobby_flow_lobby(steam_coop_lobby_flow(g.binding)) == OTHER_LOBBY);
    steam_coop_lobby_destroy(g.binding);
}

/* ---- two sessions on the simulator ---- */

typedef struct run {
    net_link_sim_t *sim;
    net_link_t *host_link, *guest_link;
    coop_session_t *host, *guest;
    double t;
    bool welcomed;
    uint32_t guest_closed;
} run_t;

static void step(run_t *r, double seconds) {
    for (double end = r->t + seconds; r->t < end; r->t += 1.0 / 60.0) {
        net_link_sim_advance(r->sim, 1.0 / 60.0);
        coop_event_t event;
        coop_session_set_time(r->host, r->t);
        while (coop_session_poll(r->host, &event)) {
        }
        coop_session_end_tick(r->host);
        if (r->guest != NULL) {
            coop_session_set_time(r->guest, r->t);
            while (coop_session_poll(r->guest, &event)) {
                r->welcomed = r->welcomed || event.type == COOP_EVENT_WELCOME;
                r->guest_closed = event.type == COOP_EVENT_CLOSED ? event.reason : r->guest_closed;
            }
            coop_session_end_tick(r->guest);
        }
    }
}

static void open_run(run_t *r) {
    memset(r, 0, sizeof(*r));
    net_link_sim_config_t sim = {.seed = 7, .max_guests = 2, .lanes = coop_session_lanes()};
    r->sim = net_link_sim_create(&sim);
    TEST_ASSERT_NOT_NULL(r->sim);
    r->host_link = net_link_sim_host(r->sim, HOST, 2);
    coop_session_config_t host = {.link = r->host_link, .seats = 2, .build_key = KEY, .tick_hz = 60, .keep_seats = true};
    r->host = coop_session_host(&host);
    TEST_ASSERT_NOT_NULL(r->host);
}

static void close_run(run_t *r) {
    coop_session_destroy(r->guest);
    coop_session_destroy(r->host);
    net_link_sim_destroy(r->sim);
}

/* Done when, first item: KICKED, an owner change and a member's leave reach both bindings while
   the guest is seated, and neither session closes. The host loses its lobby, not its run, and
   may open a new lobby. When the host leaves its lobby mid-run, the seated guest leaves it too
   and plays on; its run ends only when its session closes. */
static void test_no_lobby_event_closes_a_seated_run(void) {
    run_t r;
    open_run(&r);
    side_t h, g;
    open_side(&h, HOST, 0);
    open_side(&g, GUEST, 0);
    host_to_hosting(&h, r.t);
    steam_coop_lobby_set_session(h.binding, r.host);
    h.fake.members[0] = HOST;
    h.fake.members[1] = GUEST;
    h.fake.member_count = 2;

    guest_to_dial(&g, own_card(), r.t);
    expect(&g, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
    TEST_ASSERT_EQUAL_UINT32(0, steam_coop_lobby_admit(h.binding, GUEST)); /* what the host's link asks */
    r.guest_link = net_link_sim_guest(r.sim, GUEST);
    coop_session_config_t join = {.link = r.guest_link, .build_key = KEY, .player_key = 2, .tick_hz = 60};
    r.guest = coop_session_join(&join);
    TEST_ASSERT_NOT_NULL(r.guest);
    step(&r, 1.0);
    TEST_ASSERT_TRUE(r.welcomed);
    steam_coop_lobby_seated(g.binding);
    expect(&g, STEAM_COOP_LOBBY_EVENT_IN_ROOM, 0);
    TEST_ASSERT_TRUE(coop_session_seated(r.host, 1));

    feed(&g.fake, STEAM_LOBBY_EVENT_OWNER, LOBBY, HOST);
    feed(&g.fake, STEAM_LOBBY_EVENT_MEMBER_LEFT, LOBBY, OTHER);
    feed(&g.fake, STEAM_LOBBY_EVENT_KICKED, LOBBY, 0);
    feed(&h.fake, STEAM_LOBBY_EVENT_OWNER, LOBBY, OTHER);
    feed(&h.fake, STEAM_LOBBY_EVENT_MEMBER_LEFT, LOBBY, GUEST);
    steam_coop_lobby_update(g.binding, r.t);
    steam_coop_lobby_update(h.binding, r.t);
    expect_none(&g);
    expect_none(&h);
    feed(&h.fake, STEAM_LOBBY_EVENT_KICKED, LOBBY, 0);
    h.fake.member_count = 0;
    steam_coop_lobby_update(h.binding, r.t);
    expect(&h, STEAM_COOP_LOBBY_EVENT_LOBBY_LOST, COOP_LOBBY_END_KICKED);
    expect_none(&h);
    TEST_ASSERT_EQUAL_INT(0, g.fake.leaves);

    step(&r, 3.0);
    TEST_ASSERT_EQUAL_UINT32(0, r.guest_closed);
    TEST_ASSERT_TRUE(coop_session_seated(r.host, 1));
    TEST_ASSERT_EQUAL(COOP_LOBBY_IN_ROOM, coop_lobby_flow_state(steam_coop_lobby_flow(g.binding)));
    /* No members now: the held seat alone still admits the guest, and nobody else. */
    TEST_ASSERT_EQUAL_UINT32(0, steam_coop_lobby_admit(h.binding, GUEST));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, steam_coop_lobby_admit(h.binding, OTHER));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, steam_coop_lobby_admit(h.binding, 0));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, steam_coop_lobby_admit(NULL, GUEST));

    /* The host opens a new lobby while the run goes on. */
    host_to_hosting(&h, r.t);
    step(&r, 0.5);
    TEST_ASSERT_TRUE(coop_session_seated(r.host, 1));

    /* The host closes its lobby mid-run; Steam tells the guest its host left and another member
       owns the lobby now. The guest leaves the lobby too, quietly, and both play on. */
    steam_coop_lobby_leave(h.binding);
    expect(&h, STEAM_COOP_LOBBY_EVENT_LOBBY_LOST, COOP_CLOSE_HOST_LEFT);
    feed(&g.fake, STEAM_LOBBY_EVENT_MEMBER_LEFT, LOBBY, HOST);
    feed(&g.fake, STEAM_LOBBY_EVENT_OWNER, LOBBY, GUEST);
    steam_coop_lobby_update(g.binding, r.t);
    expect_none(&g);
    TEST_ASSERT_TRUE(g.fake.leaves >= 1);
    TEST_ASSERT_TRUE(g.fake.current == 0);
    step(&r, 1.0);
    TEST_ASSERT_EQUAL_UINT32(0, r.guest_closed);
    TEST_ASSERT_TRUE(coop_session_seated(r.host, 1));
    TEST_ASSERT_EQUAL(COOP_LOBBY_IN_ROOM, coop_lobby_flow_state(steam_coop_lobby_flow(g.binding)));

    /* The run ends by the session: the host ends it, the guest reads HOST_LEFT. */
    steam_coop_lobby_set_session(h.binding, NULL);
    coop_session_destroy(r.host);
    r.host = NULL;
    for (int i = 0; i < 120 && r.guest_closed == 0; i++) {
        net_link_sim_advance(r.sim, 1.0 / 60.0);
        r.t += 1.0 / 60.0;
        coop_event_t event;
        coop_session_set_time(r.guest, r.t);
        while (coop_session_poll(r.guest, &event)) {
            r.guest_closed = event.type == COOP_EVENT_CLOSED ? event.reason : r.guest_closed;
        }
        coop_session_end_tick(r.guest);
    }
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_HOST_LEFT, r.guest_closed);
    steam_coop_lobby_closed(g.binding, r.guest_closed, r.t);
    expect(&g, STEAM_COOP_LOBBY_EVENT_ENDED, COOP_CLOSE_HOST_LEFT);
    expect_none(&g);
    steam_coop_lobby_destroy(h.binding);
    steam_coop_lobby_destroy(g.binding);
    close_run(&r);
}

/* Unseated, the same lobby events still end a guest: it has no seat to keep. */
static void test_an_unseated_guest_ends_on_lobby_events(void) {
    const steam_lobby_event_type_t types[] = {STEAM_LOBBY_EVENT_KICKED, STEAM_LOBBY_EVENT_OWNER, STEAM_LOBBY_EVENT_MEMBER_LEFT};
    const uint64_t members[] = {0, OTHER, HOST};
    const uint32_t reasons[] = {COOP_LOBBY_END_KICKED, COOP_CLOSE_HOST_LEFT, COOP_CLOSE_HOST_LEFT};
    for (int i = 0; i < 3; i++) {
        side_t g;
        open_side(&g, GUEST, 0);
        guest_to_dial(&g, own_card(), 0.0);
        expect(&g, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
        feed(&g.fake, types[i], LOBBY, members[i]);
        feed(&g.fake, types[i], OTHER_LOBBY, members[i]);
        steam_coop_lobby_update(g.binding, 0.1);
        expect(&g, STEAM_COOP_LOBBY_EVENT_ENDED, reasons[i]);
        expect_none(&g);
        steam_coop_lobby_destroy(g.binding);
    }
}

/* The card that comes after entering (DATA) is read then; none in time is NO_CARD. */
static void test_a_late_card_is_read_on_data_and_a_missing_one_times_out(void) {
    side_t g;
    open_side(&g, GUEST, 0);
    guest_to_dial(&g, NULL, 0.0);
    expect_none(&g);
    feed(&g.fake, STEAM_LOBBY_EVENT_DATA, LOBBY, 0);
    steam_coop_lobby_update(g.binding, 0.5);
    expect_none(&g);
    snprintf(g.fake.card, sizeof(g.fake.card), "%s", own_card());
    g.fake.card_read = STEAM_LOBBY_READ_OK;
    feed(&g.fake, STEAM_LOBBY_EVENT_DATA, OTHER_LOBBY, 0);
    steam_coop_lobby_update(g.binding, 0.6);
    expect_none(&g);
    feed(&g.fake, STEAM_LOBBY_EVENT_DATA, LOBBY, 0);
    steam_coop_lobby_update(g.binding, 0.7);
    expect(&g, STEAM_COOP_LOBBY_EVENT_DIAL, 0);
    steam_coop_lobby_destroy(g.binding);

    side_t late;
    open_side(&late, GUEST, 0);
    guest_to_dial(&late, NULL, 0.0);
    late.fake.card_read = STEAM_LOBBY_READ_REFUSED;
    steam_coop_lobby_update(late.binding, (double)FLOW.card_timeout_s - 0.01);
    expect_none(&late);
    steam_coop_lobby_update(late.binding, (double)FLOW.card_timeout_s);
    expect(&late, STEAM_COOP_LOBBY_EVENT_ENDED, COOP_LOBBY_END_NO_CARD);
    /* A value Steam's rules refuse reads as a card that does not parse. */
    guest_to_dial(&late, NULL, 10.0);
    feed(&late.fake, STEAM_LOBBY_EVENT_DATA, LOBBY, 0);
    steam_coop_lobby_update(late.binding, 10.1);
    expect(&late, STEAM_COOP_LOBBY_EVENT_ENDED, COOP_CLOSE_FORMAT);
    steam_coop_lobby_destroy(late.binding);
}

static void test_configs_out_of_range_are_refused_and_the_queue_keeps_the_newest(void) {
    side_t s;
    open_side(&s, GUEST, 0);
    steam_coop_lobby_config_t bad[] = {
        {.max_members = STEAM_LOBBY_MEMBERS_MAX + 1},
        {.virtual_port = -1},
        {.virtual_port = STEAM_NET_LINK_VIRTUAL_PORT_MAX + 1},
        {.flow = {.card_timeout_s = 0.1f}},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        TEST_ASSERT_NULL(steam_coop_lobby_create_with_service(&bad[i], &s.service));
    }
    steam_coop_lobby_service_t partial = s.service;
    partial.forget = NULL;
    TEST_ASSERT_NULL(steam_coop_lobby_create_with_service(&(steam_coop_lobby_config_t){0}, &partial));
    TEST_ASSERT_NULL(steam_coop_lobby_create_with_service(&(steam_coop_lobby_config_t){0}, NULL));
    TEST_ASSERT_NULL(steam_coop_lobby_create(NULL));
    TEST_ASSERT_NULL(steam_coop_lobby_flow(NULL));
    steam_coop_lobby_event_t none;
    TEST_ASSERT_FALSE(steam_coop_lobby_next_event(NULL, &none));

    for (uint32_t i = 1; i <= 40; i++) {
        feed(&s.fake, STEAM_LOBBY_EVENT_JOIN_REQUESTED, LOBBY_BASE | i, 0);
    }
    steam_coop_lobby_update(s.binding, 0.0);
    uint32_t count = 0;
    uint64_t last = 0, first = 0;
    steam_coop_lobby_event_t e;
    while (steam_coop_lobby_next_event(s.binding, &e)) {
        first = count == 0 ? e.lobby : first;
        last = e.lobby;
        count++;
    }
    TEST_ASSERT_TRUE(count > 0 && count < 40);
    TEST_ASSERT_TRUE(last == (LOBBY_BASE | 40u) && first > (LOBBY_BASE | 1u));
    steam_coop_lobby_destroy(s.binding);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_a_host_makes_the_lobby_writes_its_card_and_closes_it);
    RUN_TEST(test_steam_refusing_a_call_at_once_ends_the_flow);
    RUN_TEST(test_steam_refusing_an_enter_ends_the_guest_with_its_answer);
    RUN_TEST(test_lobby_data_never_names_the_address);
    RUN_TEST(test_one_account_windows_keep_the_shared_lobby);
    RUN_TEST(test_the_flag_parses_one_loopback_port_and_refuses_the_rest);
    RUN_TEST(test_a_redial_hands_out_one_dial_after_the_wait);
    RUN_TEST(test_an_invite_during_a_run_is_the_games_to_show);
    RUN_TEST(test_no_lobby_event_closes_a_seated_run);
    RUN_TEST(test_an_unseated_guest_ends_on_lobby_events);
    RUN_TEST(test_a_late_card_is_read_on_data_and_a_missing_one_times_out);
    RUN_TEST(test_configs_out_of_range_are_refused_and_the_queue_keeps_the_newest);
    return UNITY_END();
}
