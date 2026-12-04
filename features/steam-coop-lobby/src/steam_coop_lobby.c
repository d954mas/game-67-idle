#include "features/steam_coop_lobby/steam_coop_lobby.h"

#include "features/steam_platform/steam_platform.h"

#include <stdlib.h>
#include <string.h>

enum { QUEUE_MAX = 32 };

struct steam_coop_lobby {
    steam_coop_lobby_config_t config;
    steam_coop_lobby_service_t service;
    coop_lobby_flow_t flow;
    const coop_session_t *session;
    bool dial_waiting; /* a DIAL was handed out and its link not yet opened */
    steam_coop_lobby_event_t queue[QUEUE_MAX];
    uint32_t head;
    uint32_t count;
};

static bool steam_create(void *user, uint32_t max_members) {
    (void)user;
    return steam_lobby_create(max_members);
}
static bool steam_join(void *user, uint64_t lobby) {
    (void)user;
    return steam_lobby_join(lobby);
}
static void steam_leave(void *user) {
    (void)user;
    steam_lobby_leave();
}
static bool steam_set_data(void *user, const char *key, const char *value) {
    (void)user;
    return steam_lobby_set_data(key, value);
}
static steam_lobby_read_t steam_data(void *user, const char *key, char *out, size_t size) {
    (void)user;
    return steam_lobby_data(key, out, size);
}
static uint32_t steam_members(void *user, uint64_t *out, uint32_t capacity) {
    (void)user;
    return steam_lobby_members(out, capacity);
}
static bool steam_presence(void *user, bool on) {
    (void)user;
    return steam_lobby_set_join_presence(on);
}
static bool steam_next(void *user, steam_lobby_event_t *out) {
    (void)user;
    return steam_lobby_next_event(out);
}
static uint64_t steam_self(void *user) {
    (void)user;
    return steam_platform_user();
}

static const steam_coop_lobby_service_t STEAM_SERVICE = {NULL, steam_create, steam_join, steam_leave, steam_set_data, steam_data, steam_members, steam_presence, steam_next, steam_self};

static bool service_complete(const steam_coop_lobby_service_t *s) {
    return s->create != NULL && s->join != NULL && s->leave != NULL && s->set_data != NULL && s->data != NULL && s->members != NULL && s->set_join_presence != NULL &&
           s->next_event != NULL && s->self != NULL;
}

steam_coop_lobby_t *steam_coop_lobby_create(const steam_coop_lobby_config_t *config) {
    if (config == NULL || config->max_members > STEAM_LOBBY_MEMBERS_MAX || config->virtual_port < 0 || config->virtual_port > STEAM_NET_LINK_VIRTUAL_PORT_MAX) {
        return NULL;
    }
    const steam_coop_lobby_service_t *service = config->service != NULL ? config->service : &STEAM_SERVICE;
    if (!service_complete(service)) {
        return NULL;
    }
    coop_lobby_flow_config_t flow = config->flow;
    flow.dial_own_lobby = flow.dial_own_lobby || config->dial_local_port != 0;
    steam_coop_lobby_t *b = calloc(1, sizeof(*b));
    if (b == NULL) {
        return NULL;
    }
    if (!coop_lobby_flow_init(&b->flow, &flow)) {
        free(b);
        return NULL;
    }
    b->config = *config;
    b->config.max_members = config->max_members != 0 ? config->max_members : 4u;
    b->config.service = NULL;
    b->service = *service;
    return b;
}

/* Steam counts an account once in a lobby, however many of its processes entered, and any one
   leaving takes the account out for all of them without telling the others; the empty lobby is
   then gone (README, "One PC"). So a dial-local guest, the second window of the
   host's account, never leaves: its leave would close the host's lobby. */
static void leave_lobby(steam_coop_lobby_t *b) {
    if (b->config.dial_local_port == 0 || coop_lobby_flow_is_host(&b->flow)) {
        b->service.leave(b->service.user);
    }
}

void steam_coop_lobby_destroy(steam_coop_lobby_t *b) {
    if (b == NULL) {
        return;
    }
    const coop_lobby_state_t state = coop_lobby_flow_state(&b->flow);
    if (state != COOP_LOBBY_IDLE && state != COOP_LOBBY_ENDED) {
        leave_lobby(b);
    }
    free(b);
}

static void push(steam_coop_lobby_t *b, steam_coop_lobby_event_type_t type, uint64_t lobby, uint32_t reason) {
    if (b->count == QUEUE_MAX) {
        b->head = (b->head + 1u) % QUEUE_MAX;
        b->count--;
    }
    steam_coop_lobby_event_t *e = &b->queue[(b->head + b->count) % QUEUE_MAX];
    e->type = type;
    e->lobby = lobby;
    e->reason = reason;
    b->count++;
}

/* Does what the flow asked for. A call Steam refuses at once goes back in as refused, whose
   LEAVE comes back here: one level deep, as refused never asks for a call. */
static void act(steam_coop_lobby_t *b, coop_lobby_action_t action) {
    coop_lobby_flow_t *flow = &b->flow;
    void *user = b->service.user;
    switch (action) {
    case COOP_LOBBY_ACT_NONE: return;
    case COOP_LOBBY_ACT_CREATE:
        if (!b->service.create(user, b->config.max_members)) {
            act(b, coop_lobby_flow_refused(flow));
        }
        return;
    case COOP_LOBBY_ACT_WRITE_CARD: {
        char card[COOP_LOBBY_CARD_MAX];
        if (coop_lobby_card_write(card, sizeof(card), b->config.build_key) == 0 || !b->service.set_data(user, COOP_LOBBY_CARD_KEY, card)) {
            act(b, coop_lobby_flow_refused(flow));
            return;
        }
        /* Presence only spares a friend the invite; a lobby without it still works. */
        (void)b->service.set_join_presence(user, true);
        push(b, STEAM_COOP_LOBBY_EVENT_HOSTING, coop_lobby_flow_lobby(flow), 0);
        return;
    }
    case COOP_LOBBY_ACT_ENTER:
        if (!b->service.join(user, coop_lobby_flow_lobby(flow))) {
            act(b, coop_lobby_flow_refused(flow));
        }
        return;
    case COOP_LOBBY_ACT_DIAL:
        b->dial_waiting = true;
        push(b, STEAM_COOP_LOBBY_EVENT_DIAL, coop_lobby_flow_lobby(flow), 0);
        return;
    case COOP_LOBBY_ACT_LEAVE:
        b->dial_waiting = false;
        leave_lobby(b);
        push(b, STEAM_COOP_LOBBY_EVENT_ENDED, coop_lobby_flow_lobby(flow), coop_lobby_flow_reason(flow));
        return;
    }
}

/* The card as the lobby holds it now. Nothing read (not in the lobby yet) waits for DATA or the
   card's deadline; a value Steam's rules refuse reads as no card (FORMAT). */
static void read_card(steam_coop_lobby_t *b) {
    char text[COOP_LOBBY_CARD_READ_MAX];
    const steam_lobby_read_t read = b->service.data(b->service.user, COOP_LOBBY_CARD_KEY, text, sizeof(text));
    if (read == STEAM_LOBBY_READ_NONE) {
        return;
    }
    act(b, coop_lobby_flow_card(&b->flow, coop_lobby_flow_lobby(&b->flow), read == STEAM_LOBBY_READ_OK ? text : NULL, b->config.build_key));
}

static coop_lobby_entered_t entered_of(steam_lobby_enter_t enter) {
    switch (enter) {
    case STEAM_LOBBY_ENTER_OK: return COOP_LOBBY_ENTERED_OK;
    case STEAM_LOBBY_ENTER_FULL: return COOP_LOBBY_ENTERED_FULL;
    case STEAM_LOBBY_ENTER_GONE: return COOP_LOBBY_ENTERED_GONE;
    case STEAM_LOBBY_ENTER_DENIED: return COOP_LOBBY_ENTERED_DENIED;
    default: return COOP_LOBBY_ENTERED_ERROR;
    }
}

static void take(steam_coop_lobby_t *b, const steam_lobby_event_t *e, double now) {
    coop_lobby_flow_t *flow = &b->flow;
    switch (e->type) {
    case STEAM_LOBBY_EVENT_CREATED: act(b, coop_lobby_flow_created(flow, e->ok, e->lobby)); return;
    case STEAM_LOBBY_EVENT_ENTERED:
        act(b, coop_lobby_flow_entered(flow, e->lobby, entered_of(e->enter), e->member, b->service.self(b->service.user), now));
        if (coop_lobby_flow_state(flow) == COOP_LOBBY_CHECKING) {
            read_card(b);
        }
        return;
    case STEAM_LOBBY_EVENT_DATA:
        if (coop_lobby_flow_state(flow) == COOP_LOBBY_CHECKING && e->lobby == coop_lobby_flow_lobby(flow)) {
            read_card(b);
        }
        return;
    case STEAM_LOBBY_EVENT_MEMBER_LEFT: act(b, coop_lobby_flow_member_left(flow, e->lobby, e->member)); return;
    case STEAM_LOBBY_EVENT_OWNER: act(b, coop_lobby_flow_owner(flow, e->lobby, e->member)); return;
    case STEAM_LOBBY_EVENT_KICKED: act(b, coop_lobby_flow_kicked(flow, e->lobby)); return;
    case STEAM_LOBBY_EVENT_JOIN_REQUESTED: push(b, STEAM_COOP_LOBBY_EVENT_JOIN_REQUESTED, e->lobby, 0); return;
    case STEAM_LOBBY_EVENT_MEMBER_JOINED: return;
    }
}

bool steam_coop_lobby_host(steam_coop_lobby_t *b, double now) {
    if (b == NULL) {
        return false;
    }
    const coop_lobby_action_t action = coop_lobby_flow_host(&b->flow, now);
    act(b, action);
    return action != COOP_LOBBY_ACT_NONE;
}

bool steam_coop_lobby_join(steam_coop_lobby_t *b, uint64_t lobby, double now) {
    if (b == NULL || !steam_lobby_id_valid(lobby)) {
        return false;
    }
    const coop_lobby_action_t action = coop_lobby_flow_join(&b->flow, lobby, now);
    act(b, action);
    return action != COOP_LOBBY_ACT_NONE;
}

void steam_coop_lobby_leave(steam_coop_lobby_t *b) {
    if (b != NULL) {
        act(b, coop_lobby_flow_leave(&b->flow));
    }
}

void steam_coop_lobby_update(steam_coop_lobby_t *b, double now) {
    if (b == NULL) {
        return;
    }
    steam_lobby_event_t event;
    while (b->service.next_event(b->service.user, &event)) {
        take(b, &event, now);
    }
    /* One account in two processes: the other one's leave took this host out of its lobby with
       no event, and the empty lobby is gone. It reads as the kick it is. */
    if (b->flow.config.dial_own_lobby && coop_lobby_flow_state(&b->flow) == COOP_LOBBY_HOSTING) {
        uint64_t members[STEAM_LOBBY_MEMBERS_MAX];
        if (b->service.members(b->service.user, members, STEAM_LOBBY_MEMBERS_MAX) == 0) {
            act(b, coop_lobby_flow_kicked(&b->flow, coop_lobby_flow_lobby(&b->flow)));
        }
    }
    const coop_lobby_action_t action = coop_lobby_flow_update(&b->flow, now);
    act(b, action);
}

bool steam_coop_lobby_next_event(steam_coop_lobby_t *b, steam_coop_lobby_event_t *out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (b == NULL || out == NULL || b->count == 0) {
        return false;
    }
    *out = b->queue[b->head];
    b->head = (b->head + 1u) % QUEUE_MAX;
    b->count--;
    return true;
}

static const char LOCAL[] = "127.0.0.1";

net_link_t *steam_coop_lobby_open_host_link(steam_coop_lobby_t *b, const steam_net_link_config_t *config) {
    if (b == NULL || config == NULL) {
        return NULL;
    }
    steam_net_link_config_t c = *config;
    c.admit = steam_coop_lobby_admit;
    c.admit_user = b;
    return b->config.dial_local_port != 0 ? steam_net_link_host_ip(&c, LOCAL, b->config.dial_local_port) : steam_net_link_host_p2p(&c, b->config.virtual_port);
}

bool steam_coop_lobby_dial_target(const steam_coop_lobby_t *b, steam_coop_lobby_target_t *out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (b == NULL || out == NULL || !b->dial_waiting) {
        return false;
    }
    if (b->config.dial_local_port != 0) {
        out->local_port = b->config.dial_local_port;
    } else {
        out->steam_id = coop_lobby_flow_host_id(&b->flow);
        out->virtual_port = b->config.virtual_port;
    }
    return true;
}

net_link_t *steam_coop_lobby_open_guest_link(steam_coop_lobby_t *b, const steam_net_link_config_t *config) {
    steam_coop_lobby_target_t target;
    if (config == NULL || !steam_coop_lobby_dial_target(b, &target)) {
        return NULL;
    }
    b->dial_waiting = false;
    net_link_t *link = target.local_port != 0 ? steam_net_link_join_ip(config, LOCAL, target.local_port) : steam_net_link_join_p2p(config, target.steam_id, target.virtual_port);
    if (link == NULL) {
        act(b, coop_lobby_flow_closed(&b->flow, (uint32_t)NET_LINK_REASON_TRANSPORT, 0.0));
    }
    return link;
}

void steam_coop_lobby_seated(steam_coop_lobby_t *b) {
    if (b == NULL || coop_lobby_flow_state(&b->flow) == COOP_LOBBY_IN_ROOM) {
        return;
    }
    coop_lobby_flow_seated(&b->flow);
    if (coop_lobby_flow_state(&b->flow) == COOP_LOBBY_IN_ROOM) {
        push(b, STEAM_COOP_LOBBY_EVENT_IN_ROOM, coop_lobby_flow_lobby(&b->flow), 0);
    }
}

void steam_coop_lobby_closed(steam_coop_lobby_t *b, uint32_t reason, double now) {
    if (b == NULL) {
        return;
    }
    b->dial_waiting = false;
    act(b, coop_lobby_flow_closed(&b->flow, reason, now));
}

void steam_coop_lobby_set_session(steam_coop_lobby_t *b, const coop_session_t *host) {
    if (b != NULL) {
        b->session = host;
    }
}

uint32_t steam_coop_lobby_admit(void *binding, uint64_t steam_id) {
    const steam_coop_lobby_t *b = binding;
    if (b == NULL) {
        return COOP_CLOSE_NOT_INVITED;
    }
    uint64_t members[STEAM_LOBBY_MEMBERS_MAX];
    const uint32_t count = b->service.members(b->service.user, members, STEAM_LOBBY_MEMBERS_MAX);
    return coop_lobby_admit(b->session, steam_id, members, count < STEAM_LOBBY_MEMBERS_MAX ? count : STEAM_LOBBY_MEMBERS_MAX);
}

const coop_lobby_flow_t *steam_coop_lobby_flow(const steam_coop_lobby_t *b) { return b != NULL ? &b->flow : NULL; }

/* Plain decimal 1..65535: no sign, no leading zero, nothing after. */
static uint16_t port_of(const char *text) {
    uint32_t port = 0;
    size_t digits = 0;
    for (; text[digits] != '\0'; digits++) {
        const char c = text[digits];
        if (c < '0' || c > '9' || digits >= 5 || (digits == 0 && c == '0')) {
            return 0;
        }
        port = port * 10u + (uint32_t)(c - '0');
    }
    return port <= 65535u ? (uint16_t)port : 0;
}

uint16_t steam_coop_lobby_parse_dial_local(int argc, const char *const *argv) {
    uint16_t found = 0;
    int seen = 0;
    for (int i = 1; argv != NULL && i < argc; i++) {
        if (argv[i] == NULL || strcmp(argv[i], "--dial-local") != 0) {
            continue;
        }
        if (++seen > 1 || i + 1 >= argc || argv[i + 1] == NULL) {
            return 0;
        }
        const char *value = argv[++i];
        const size_t prefix = sizeof(LOCAL) - 1u;
        if (strncmp(value, LOCAL, prefix) != 0 || value[prefix] != ':') {
            return 0;
        }
        found = port_of(value + prefix + 1u);
        if (found == 0) {
            return 0;
        }
    }
    return found;
}
