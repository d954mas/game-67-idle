#include "features/coop_net/coop_lobby.h"

#include "features/coop_net/coop_session.h"

#include <string.h>

static const char hex_digits[] = "0123456789abcdef";

size_t coop_lobby_card_write(char *out, size_t size, uint64_t build_key) {
    if (out == NULL || size < COOP_LOBBY_CARD_MAX) {
        return 0;
    }
    char digits[10];
    size_t n = 0;
    uint32_t protocol = COOP_SESSION_PROTOCOL;
    do {
        digits[n++] = (char)('0' + protocol % 10u);
        protocol /= 10u;
    } while (protocol != 0);
    size_t at = 0;
    out[at++] = 'p';
    while (n > 0) {
        out[at++] = digits[--n];
    }
    out[at++] = '.';
    out[at++] = 'b';
    for (int shift = 60; shift >= 0; shift -= 4) {
        out[at++] = hex_digits[(build_key >> shift) & 0xFu];
    }
    out[at] = '\0';
    return at;
}

uint32_t coop_lobby_card_check(const char *text, uint64_t build_key) {
    if (text == NULL) {
        return COOP_CLOSE_FORMAT;
    }
    size_t length = 0;
    while (length < COOP_LOBBY_CARD_READ_MAX && text[length] != '\0') {
        length++;
    }
    if (length == 0 || text[0] != 'p') {
        return COOP_CLOSE_FORMAT;
    }
    size_t at = 1;
    uint64_t protocol = 0;
    size_t digits = 0;
    while (at < length && text[at] >= '0' && text[at] <= '9') {
        if (digits == 0 && text[at] == '0' && at + 1 < length && text[at + 1] >= '0' && text[at + 1] <= '9') {
            return COOP_CLOSE_FORMAT; /* one spelling per number */
        }
        protocol = protocol * 10u + (uint64_t)(text[at] - '0');
        if (++digits > 10 || protocol > UINT32_MAX) {
            return COOP_CLOSE_FORMAT;
        }
        at++;
    }
    if (digits == 0 || at >= length || text[at] != '.') {
        return COOP_CLOSE_FORMAT;
    }
    if (protocol != COOP_SESSION_PROTOCOL) {
        return COOP_CLOSE_VERSION;
    }
    at++;
    if (length >= COOP_LOBBY_CARD_MAX || length - at != 17 || text[at] != 'b') {
        return COOP_CLOSE_FORMAT;
    }
    at++;
    uint64_t key = 0;
    for (; at < length; at++) {
        const char *digit = memchr(hex_digits, text[at], 16);
        if (digit == NULL) {
            return COOP_CLOSE_FORMAT;
        }
        key = (key << 4) | (uint64_t)(digit - hex_digits);
    }
    return key == build_key ? 0u : COOP_CLOSE_BUILD;
}

uint32_t coop_lobby_admit(const coop_session_t *host, uint64_t id, const uint64_t *members, uint32_t member_count) {
    if (id == 0) {
        return COOP_CLOSE_NOT_INVITED;
    }
    for (uint32_t i = 0; members != NULL && i < member_count; i++) {
        if (members[i] == id) {
            return 0;
        }
    }
    return coop_session_holds(host, id) ? 0u : COOP_CLOSE_NOT_INVITED;
}

const char *coop_lobby_end_name(uint32_t reason) {
    switch (reason) {
    case COOP_LOBBY_END_CREATE_FAILED: return "lobby not created";
    case COOP_LOBBY_END_FULL: return "lobby full";
    case COOP_LOBBY_END_GONE: return "lobby gone";
    case COOP_LOBBY_END_DENIED: return "lobby denied";
    case COOP_LOBBY_END_ENTER_FAILED: return "lobby enter failed";
    case COOP_LOBBY_END_NO_CARD: return "no lobby card";
    case COOP_LOBBY_END_TIMEOUT: return "lobby timeout";
    case COOP_LOBBY_END_KICKED: return "lobby kicked";
    default: return coop_close_name(reason);
    }
}

const char *coop_lobby_state_name(coop_lobby_state_t state) {
    switch (state) {
    case COOP_LOBBY_IDLE: return "idle";
    case COOP_LOBBY_CREATING: return "creating";
    case COOP_LOBBY_HOSTING: return "hosting";
    case COOP_LOBBY_ENTERING: return "entering";
    case COOP_LOBBY_CHECKING: return "checking";
    case COOP_LOBBY_DIALING: return "dialing";
    case COOP_LOBBY_SEATING: return "seating";
    case COOP_LOBBY_IN_ROOM: return "in room";
    case COOP_LOBBY_ENDED: return "ended";
    }
    return "unknown";
}

static bool timeout_valid(float value, float low, float high) { return value == 0.0f || (value >= low && value <= high); }

bool coop_lobby_flow_init(coop_lobby_flow_t *flow, const coop_lobby_flow_config_t *config) {
    if (flow == NULL) {
        return false;
    }
    coop_lobby_flow_config_t c = {0};
    if (config != NULL) {
        c = *config;
    }
    if (!timeout_valid(c.service_timeout_s, 1.0f, 120.0f) || !timeout_valid(c.card_timeout_s, 0.5f, 60.0f) || !timeout_valid(c.admit_grace_s, 0.5f, 30.0f)) {
        return false;
    }
    memset(flow, 0, sizeof(*flow));
    flow->config = c;
    flow->config.service_timeout_s = c.service_timeout_s > 0.0f ? c.service_timeout_s : 20.0f;
    flow->config.card_timeout_s = c.card_timeout_s > 0.0f ? c.card_timeout_s : 5.0f;
    flow->config.admit_grace_s = c.admit_grace_s > 0.0f ? c.admit_grace_s : 5.0f;
    return true;
}

static bool can_start(const coop_lobby_flow_t *flow) { return flow->state == COOP_LOBBY_IDLE || flow->state == COOP_LOBBY_ENDED; }

/* Every end after the lobby was asked for leaves it: an enter or a create still in flight may
   complete after the end, and the caller's leave covers that too. */
static coop_lobby_action_t end(coop_lobby_flow_t *flow, uint32_t reason) {
    flow->state = COOP_LOBBY_ENDED;
    flow->reason = reason;
    flow->redial = false;
    return COOP_LOBBY_ACT_LEAVE;
}

static bool running(const coop_lobby_flow_t *flow) { return flow->state != COOP_LOBBY_IDLE && flow->state != COOP_LOBBY_ENDED; }

/* A guest between entering the lobby and its seat: the only one a lobby event can still end.
   A seated guest's run ends by its session, and a host's run is never the flow's. */
static bool guest_unseated(const coop_lobby_flow_t *flow) {
    return !flow->host && flow->state >= COOP_LOBBY_CHECKING && flow->state <= COOP_LOBBY_SEATING;
}

/* An answer about another lobby than the flow's, or one before the flow has a lobby. */
static bool foreign(const coop_lobby_flow_t *flow, uint64_t lobby) { return flow->lobby == 0 || lobby != flow->lobby; }

static void start(coop_lobby_flow_t *flow, coop_lobby_state_t state, bool host, uint64_t lobby, double now) {
    flow->state = state;
    flow->host = host;
    flow->reason = 0;
    flow->lobby = lobby;
    flow->host_id = 0;
    flow->redial = false;
    flow->grace_until = 0.0;
    flow->deadline = now + (double)flow->config.service_timeout_s;
}

coop_lobby_action_t coop_lobby_flow_host(coop_lobby_flow_t *flow, double now) {
    if (flow == NULL || !can_start(flow)) {
        return COOP_LOBBY_ACT_NONE;
    }
    start(flow, COOP_LOBBY_CREATING, true, 0, now);
    return COOP_LOBBY_ACT_CREATE;
}

coop_lobby_action_t coop_lobby_flow_join(coop_lobby_flow_t *flow, uint64_t lobby, double now) {
    if (flow == NULL || lobby == 0 || !can_start(flow)) {
        return COOP_LOBBY_ACT_NONE;
    }
    start(flow, COOP_LOBBY_ENTERING, false, lobby, now);
    return COOP_LOBBY_ACT_ENTER;
}

coop_lobby_action_t coop_lobby_flow_created(coop_lobby_flow_t *flow, bool ok, uint64_t lobby) {
    if (flow == NULL || flow->state != COOP_LOBBY_CREATING) {
        return COOP_LOBBY_ACT_NONE;
    }
    if (!ok || lobby == 0) {
        return end(flow, COOP_LOBBY_END_CREATE_FAILED);
    }
    flow->lobby = lobby;
    flow->state = COOP_LOBBY_HOSTING;
    return COOP_LOBBY_ACT_WRITE_CARD;
}

coop_lobby_action_t coop_lobby_flow_entered(coop_lobby_flow_t *flow, uint64_t lobby, coop_lobby_entered_t answer, uint64_t owner, uint64_t self,
                                            double now) {
    if (flow == NULL || flow->state != COOP_LOBBY_ENTERING || foreign(flow, lobby)) {
        return COOP_LOBBY_ACT_NONE;
    }
    switch (answer) {
    case COOP_LOBBY_ENTERED_OK: break;
    case COOP_LOBBY_ENTERED_FULL: return end(flow, COOP_LOBBY_END_FULL);
    case COOP_LOBBY_ENTERED_GONE: return end(flow, COOP_LOBBY_END_GONE);
    case COOP_LOBBY_ENTERED_DENIED: return end(flow, COOP_LOBBY_END_DENIED);
    default: return end(flow, COOP_LOBBY_END_ENTER_FAILED);
    }
    if (owner == 0) {
        return end(flow, COOP_LOBBY_END_GONE);
    }
    if (owner == self && !flow->config.dial_own_lobby) {
        return end(flow, COOP_CLOSE_HOST_LEFT);
    }
    flow->host_id = owner;
    flow->state = COOP_LOBBY_CHECKING;
    flow->deadline = now + (double)flow->config.card_timeout_s;
    flow->grace_until = now + (double)flow->config.admit_grace_s;
    return COOP_LOBBY_ACT_NONE;
}

coop_lobby_action_t coop_lobby_flow_card(coop_lobby_flow_t *flow, uint64_t lobby, const char *text, uint64_t build_key) {
    if (flow == NULL || flow->state != COOP_LOBBY_CHECKING || foreign(flow, lobby) || (text != NULL && text[0] == '\0')) {
        return COOP_LOBBY_ACT_NONE;
    }
    const uint32_t refused = coop_lobby_card_check(text, build_key);
    if (refused != 0) {
        return end(flow, refused);
    }
    flow->state = COOP_LOBBY_DIALING;
    return COOP_LOBBY_ACT_DIAL;
}

static coop_lobby_action_t host_left(coop_lobby_flow_t *flow) {
    if (!flow->host && flow->state == COOP_LOBBY_IN_ROOM) {
        return COOP_LOBBY_ACT_LEAVE_LOBBY;
    }
    return guest_unseated(flow) ? end(flow, COOP_CLOSE_HOST_LEFT) : COOP_LOBBY_ACT_NONE;
}

coop_lobby_action_t coop_lobby_flow_owner(coop_lobby_flow_t *flow, uint64_t lobby, uint64_t owner) {
    if (flow == NULL || foreign(flow, lobby) || owner == flow->host_id) {
        return COOP_LOBBY_ACT_NONE;
    }
    return host_left(flow);
}

coop_lobby_action_t coop_lobby_flow_member_left(coop_lobby_flow_t *flow, uint64_t lobby, uint64_t member) {
    if (flow == NULL || foreign(flow, lobby) || member == 0 || member != flow->host_id) {
        return COOP_LOBBY_ACT_NONE;
    }
    return host_left(flow);
}

coop_lobby_action_t coop_lobby_flow_kicked(coop_lobby_flow_t *flow, uint64_t lobby) {
    if (flow == NULL || !running(flow) || foreign(flow, lobby) || (!flow->host && flow->state == COOP_LOBBY_IN_ROOM)) {
        return COOP_LOBBY_ACT_NONE;
    }
    return end(flow, COOP_LOBBY_END_KICKED);
}

coop_lobby_action_t coop_lobby_flow_refused(coop_lobby_flow_t *flow) {
    if (flow == NULL) {
        return COOP_LOBBY_ACT_NONE;
    }
    switch (flow->state) {
    case COOP_LOBBY_CREATING:
    case COOP_LOBBY_HOSTING: return end(flow, COOP_LOBBY_END_CREATE_FAILED);
    case COOP_LOBBY_ENTERING: return end(flow, COOP_LOBBY_END_ENTER_FAILED);
    default: return COOP_LOBBY_ACT_NONE;
    }
}

coop_lobby_action_t coop_lobby_flow_connected(coop_lobby_flow_t *flow) {
    if (flow != NULL && !flow->host && flow->state == COOP_LOBBY_DIALING && !flow->redial) {
        flow->state = COOP_LOBBY_SEATING;
    }
    return COOP_LOBBY_ACT_NONE;
}

coop_lobby_action_t coop_lobby_flow_seated(coop_lobby_flow_t *flow) {
    if (flow != NULL && !flow->host && (flow->state == COOP_LOBBY_SEATING || (flow->state == COOP_LOBBY_DIALING && !flow->redial))) {
        flow->state = COOP_LOBBY_IN_ROOM;
    }
    return COOP_LOBBY_ACT_NONE;
}

coop_lobby_action_t coop_lobby_flow_closed(coop_lobby_flow_t *flow, uint32_t reason, double now) {
    if (flow == NULL || flow->host || flow->state < COOP_LOBBY_DIALING || flow->state > COOP_LOBBY_IN_ROOM) {
        return COOP_LOBBY_ACT_NONE;
    }
    if (flow->state == COOP_LOBBY_DIALING && reason == COOP_CLOSE_NOT_INVITED && now < flow->grace_until) {
        if (!flow->redial) {
            flow->redial = true;
            flow->redial_at = now + COOP_LOBBY_REDIAL_S;
        }
        return COOP_LOBBY_ACT_NONE;
    }
    /* A close without a reason still ends the run; it reads as the peer closing. */
    return end(flow, reason != 0 ? reason : (uint32_t)NET_LINK_REASON_REMOTE_CLOSE);
}

coop_lobby_action_t coop_lobby_flow_leave(coop_lobby_flow_t *flow) {
    if (flow == NULL || !running(flow)) {
        return COOP_LOBBY_ACT_NONE;
    }
    return end(flow, flow->host ? COOP_CLOSE_HOST_LEFT : COOP_CLOSE_LEFT);
}

coop_lobby_action_t coop_lobby_flow_update(coop_lobby_flow_t *flow, double now) {
    if (flow == NULL) {
        return COOP_LOBBY_ACT_NONE;
    }
    if (flow->state == COOP_LOBBY_DIALING && flow->redial) {
        if (now < flow->redial_at) {
            return COOP_LOBBY_ACT_NONE;
        }
        flow->redial = false;
        return COOP_LOBBY_ACT_DIAL;
    }
    if (now < flow->deadline) {
        return COOP_LOBBY_ACT_NONE;
    }
    switch (flow->state) {
    case COOP_LOBBY_CREATING:
    case COOP_LOBBY_ENTERING: return end(flow, COOP_LOBBY_END_TIMEOUT);
    case COOP_LOBBY_CHECKING: return end(flow, COOP_LOBBY_END_NO_CARD);
    default: return COOP_LOBBY_ACT_NONE;
    }
}

coop_lobby_state_t coop_lobby_flow_state(const coop_lobby_flow_t *flow) { return flow != NULL ? flow->state : COOP_LOBBY_IDLE; }
uint32_t coop_lobby_flow_reason(const coop_lobby_flow_t *flow) { return flow != NULL && flow->state == COOP_LOBBY_ENDED ? flow->reason : 0u; }
uint64_t coop_lobby_flow_lobby(const coop_lobby_flow_t *flow) { return flow != NULL ? flow->lobby : 0u; }
uint64_t coop_lobby_flow_host_id(const coop_lobby_flow_t *flow) { return flow != NULL ? flow->host_id : 0u; }
bool coop_lobby_flow_is_host(const coop_lobby_flow_t *flow) { return flow != NULL && flow->host; }
