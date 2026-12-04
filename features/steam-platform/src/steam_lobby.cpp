/* The lobby's Steam calls. Every decision on what Steam hands back is in steam_lobby_logic.c;
   this file only asks Steam and turns its answers into events. */

#include "features/steam_platform/steam_lobby.h"

#include "steam_platform_internal.h"

#include <steam/isteamapps.h>
#include <steam/isteamfriends.h>
#include <steam/isteammatchmaking.h>
#include <steam/isteamuser.h>

#include <cstdio>
#include <cstring>

namespace {

constexpr int EVENTS_MAX = 16;
constexpr int PENDING_MAX = 4;
constexpr const char *CONNECT_KEY = "connect";

/* A create or an enter Steam has not answered. A leave abandons it: the lobby it brings is left
   on arrival and no event comes, while new calls go ahead. A forget abandons it too, but leaves
   nothing: the account's membership is another process's. */
struct pending {
    bool used;
    bool create;
    bool abandoned;
    uint64_t lobby;       /* an enter's lobby */
    uint32_t asked;       /* a create's size as Steam was asked */
    uint32_t max_members; /* and as wanted now */
    bool forgotten;
};

struct module_state {
    bool started;
    uint64_t lobby;
    uint64_t owner;
    pending calls[PENDING_MAX];
    bool presence;
    steam_lobby_event_t events[EVENTS_MAX];
    int head;
    int count;
};

module_state s;

uint64_t self() { return SteamUser()->GetSteamID().ConvertToUint64(); }

void push(const steam_lobby_event_t &event) {
    if (s.count == EVENTS_MAX) {
        s.head = (s.head + 1) % EVENTS_MAX;
        s.count--;
    }
    s.events[(s.head + s.count) % EVENTS_MAX] = event;
    s.count++;
}

steam_lobby_event_t event_of(steam_lobby_event_type_t type) {
    steam_lobby_event_t event{};
    event.type = type;
    event.lobby = s.lobby;
    return event;
}

uint64_t owner_of(uint64_t lobby) {
    const uint64_t owner = SteamMatchmaking()->GetLobbyOwner(CSteamID(static_cast<uint64>(lobby))).ConvertToUint64();
    return steam_lobby_member_valid(owner) ? owner : 0;
}

void clear_presence() {
    if (s.presence) {
        SteamFriends()->SetRichPresence(CONNECT_KEY, nullptr);
        s.presence = false;
    }
}

void forget_lobby() {
    clear_presence();
    s.lobby = 0;
    s.owner = 0;
}

void owner_check() {
    if (s.lobby == 0) {
        return;
    }
    const uint64_t owner = owner_of(s.lobby);
    if (owner != s.owner) {
        s.owner = owner;
        steam_lobby_event_t event = event_of(STEAM_LOBBY_EVENT_OWNER);
        event.member = owner;
        push(event);
    }
}

bool in_flight() {
    for (const pending &p : s.calls) {
        if (p.used && !p.abandoned) {
            return true;
        }
    }
    return false;
}

bool entering(uint64_t lobby) {
    for (const pending &p : s.calls) {
        if (p.used && !p.abandoned && !p.create && p.lobby == lobby) {
            return true;
        }
    }
    return false;
}

/* Steam makes one lobby at a time: a create asked while an abandoned one is still in Steam's
   hands takes that one over, as does an enter of the lobby an abandoned enter asked for. */
pending *abandoned(bool create, uint64_t lobby) {
    for (pending &p : s.calls) {
        if (p.used && p.abandoned && p.create == create && (create || p.lobby == lobby)) {
            return &p;
        }
    }
    return nullptr;
}

pending *free_pending() {
    for (pending &p : s.calls) {
        if (!p.used) {
            return &p;
        }
    }
    return nullptr;
}

/* Frees the slot and returns what it held. */
pending take(void *user) {
    auto *slot = static_cast<pending *>(user);
    const pending held = *slot;
    *slot = pending{};
    return held;
}

void on_created(void *user, int, const void *data, size_t size, bool io_failed) {
    const pending call = take(user);
    const auto *created = static_cast<const LobbyCreated_t *>(data);
    const bool answered = !io_failed && created != nullptr && size >= sizeof(LobbyCreated_t);
    const uint64_t lobby = answered ? created->m_ulSteamIDLobby : 0;
    if (call.abandoned) {
        if (lobby != 0 && !call.forgotten) {
            SteamMatchmaking()->LeaveLobby(CSteamID(static_cast<uint64>(lobby)));
        }
        return;
    }
    const bool ok = answered && created->m_eResult == k_EResultOK && steam_lobby_id_valid(lobby);
    if (ok) {
        s.lobby = lobby;
        s.owner = owner_of(lobby);
        if (call.max_members != call.asked) {
            SteamMatchmaking()->SetLobbyMemberLimit(CSteamID(static_cast<uint64>(lobby)), static_cast<int>(call.max_members));
        }
    } else if (lobby != 0) {
        SteamMatchmaking()->LeaveLobby(CSteamID(static_cast<uint64>(lobby)));
    }
    steam_lobby_event_t event = event_of(STEAM_LOBBY_EVENT_CREATED);
    event.ok = ok;
    event.result = answered ? static_cast<int>(created->m_eResult) : 0;
    push(event);
}

void on_entered(void *user, int, const void *data, size_t size, bool io_failed) {
    const pending call = take(user);
    const uint64_t lobby = call.lobby;
    const auto *entered = static_cast<const LobbyEnter_t *>(data);
    const bool answered = !io_failed && entered != nullptr && size >= sizeof(LobbyEnter_t) && entered->m_ulSteamIDLobby == lobby;
    if (call.abandoned) {
        /* Unless the player is in it, or asked for it again since. */
        if (!call.forgotten && lobby != s.lobby && !entering(lobby)) {
            SteamMatchmaking()->LeaveLobby(CSteamID(static_cast<uint64>(lobby)));
        }
        return;
    }
    const uint32_t response = answered ? entered->m_EChatRoomEnterResponse : 0;
    const uint64_t owner = owner_of(lobby);
    const steam_lobby_enter_t enter = answered ? steam_lobby_enter_outcome(response) : STEAM_LOBBY_ENTER_ERROR;
    if (enter == STEAM_LOBBY_ENTER_OK) {
        s.lobby = lobby;
        s.owner = owner;
    } else if (s.lobby != lobby) {
        /* Steam may hold a half-entered lobby after a refusal; nothing of it is ours. */
        SteamMatchmaking()->LeaveLobby(CSteamID(static_cast<uint64>(lobby)));
    }
    steam_lobby_event_t event = event_of(STEAM_LOBBY_EVENT_ENTERED);
    event.lobby = lobby;
    event.member = enter == STEAM_LOBBY_ENTER_OK ? owner : 0;
    event.enter = enter;
    event.result = static_cast<int>(response);
    push(event);
}

void on_chat_update(void *, int, const void *data, size_t size) {
    const auto *update = static_cast<const LobbyChatUpdate_t *>(data);
    if (size < sizeof(LobbyChatUpdate_t) || s.lobby == 0 || update->m_ulSteamIDLobby != s.lobby || !steam_lobby_member_valid(update->m_ulSteamIDUserChanged)) {
        return;
    }
    const steam_lobby_change_t change = steam_lobby_member_change(update->m_rgfChatMemberStateChange);
    if (change == STEAM_LOBBY_CHANGE_NONE) {
        return;
    }
    if (update->m_ulSteamIDUserChanged == self() && change != STEAM_LOBBY_CHANGE_JOINED) {
        push(event_of(STEAM_LOBBY_EVENT_KICKED));
        forget_lobby();
        return;
    }
    steam_lobby_event_t event = event_of(change == STEAM_LOBBY_CHANGE_JOINED ? STEAM_LOBBY_EVENT_MEMBER_JOINED : STEAM_LOBBY_EVENT_MEMBER_LEFT);
    event.member = update->m_ulSteamIDUserChanged;
    event.change = change;
    push(event);
    owner_check();
}

void on_data_update(void *, int, const void *data, size_t size) {
    const auto *update = static_cast<const LobbyDataUpdate_t *>(data);
    if (size < sizeof(LobbyDataUpdate_t) || s.lobby == 0 || update->m_ulSteamIDLobby != s.lobby) {
        return;
    }
    if (update->m_ulSteamIDMember == s.lobby) {
        push(event_of(STEAM_LOBBY_EVENT_DATA));
    }
    owner_check();
}

void on_kicked(void *, int, const void *data, size_t size) {
    const auto *kicked = static_cast<const LobbyKicked_t *>(data);
    if (size < sizeof(LobbyKicked_t) || s.lobby == 0 || kicked->m_ulSteamIDLobby != s.lobby) {
        return;
    }
    push(event_of(STEAM_LOBBY_EVENT_KICKED));
    forget_lobby();
}

void join_requested(uint64_t lobby) {
    if (lobby == 0) {
        return;
    }
    steam_lobby_event_t event = event_of(STEAM_LOBBY_EVENT_JOIN_REQUESTED);
    event.lobby = lobby;
    push(event);
}

void on_lobby_join_requested(void *, int, const void *data, size_t size) {
    if (size < sizeof(GameLobbyJoinRequested_t)) {
        return;
    }
    const uint64_t lobby = static_cast<const GameLobbyJoinRequested_t *>(data)->m_steamIDLobby.ConvertToUint64();
    join_requested(steam_lobby_id_valid(lobby) ? lobby : 0);
}

void on_presence_join_requested(void *, int, const void *data, size_t size) {
    if (size < sizeof(GameRichPresenceJoinRequested_t)) {
        return;
    }
    /* Not terminated here: a string that fills the buffer is refused whole, never cut to a
       shorter id. */
    char connect[STEAM_LOBBY_CONNECT_MAX];
    std::memcpy(connect, static_cast<const GameRichPresenceJoinRequested_t *>(data)->m_rgchConnect, sizeof(connect));
    join_requested(steam_lobby_parse_connect(connect));
}

uint64_t launch_line_lobby() {
    char line[STEAM_LOBBY_CONNECT_MAX + 1] = {};
    const int length = SteamApps()->GetLaunchCommandLine(line, static_cast<int>(sizeof(line)));
    /* A line Steam had to cut would end in a fragment: read only one that fit whole. */
    if (length <= 0 || length >= static_cast<int>(sizeof(line))) {
        return 0;
    }
    line[sizeof(line) - 1] = '\0';
    return steam_lobby_parse_connect(line);
}

void on_url_launch(void *, int, const void *, size_t) { join_requested(launch_line_lobby()); }

struct listener {
    int id;
    steam_platform_callback_fn fn;
};

const listener LISTENERS[] = {
    {LobbyChatUpdate_t::k_iCallback, on_chat_update},
    {LobbyDataUpdate_t::k_iCallback, on_data_update},
    {LobbyKicked_t::k_iCallback, on_kicked},
    {GameLobbyJoinRequested_t::k_iCallback, on_lobby_join_requested},
    {GameRichPresenceJoinRequested_t::k_iCallback, on_presence_join_requested},
    {NewUrlLaunchParameters_t::k_iCallback, on_url_launch},
};

void on_moment(void *, steam_platform_moment_t moment) {
    if (moment != STEAM_PLATFORM_MOMENT_STOPPING) {
        return;
    }
    if (s.lobby != 0) {
        SteamMatchmaking()->LeaveLobby(CSteamID(static_cast<uint64>(s.lobby)));
    }
    clear_presence();
    s = module_state{};
}

/* The events of the lobby just left, and the answers to calls made for it, are not the next
   lobby's: only join requests outlive a leave. */
void drop_lobby_events() {
    steam_lobby_event_t kept[EVENTS_MAX];
    int count = 0;
    for (int i = 0; i < s.count; i++) {
        const steam_lobby_event_t &event = s.events[(s.head + i) % EVENTS_MAX];
        if (event.type == STEAM_LOBBY_EVENT_JOIN_REQUESTED) {
            kept[count++] = event;
        }
    }
    for (int i = 0; i < count; i++) {
        s.events[i] = kept[i];
    }
    s.head = 0;
    s.count = count;
}

/* Room for one more awaited call: checked before Steam is asked, so an issued call is always
   heard. */
pending *call_room() { return steam_platform_internal_call_room() > 0 ? free_pending() : nullptr; }

} // namespace

extern "C" {

bool steam_lobby_start(void) {
    if (!steam_platform_ready()) {
        return false;
    }
    if (s.started) {
        return true;
    }
    /* The hook last: it cannot be taken back, and a refused start must be able to try again. */
    bool listening = true;
    for (const listener &l : LISTENERS) {
        listening = listening && steam_platform_internal_listen(l.id, l.fn, nullptr);
    }
    if (!listening || !steam_platform_internal_hook(on_moment, nullptr)) {
        for (const listener &undo : LISTENERS) {
            steam_platform_internal_unlisten(undo.id, undo.fn, nullptr);
        }
        return false;
    }
    s = module_state{};
    s.started = true;
    return true;
}

bool steam_lobby_create(uint32_t max_members) {
    if (!s.started || !steam_platform_ready() || s.lobby != 0 || in_flight() || max_members < 1 || max_members > STEAM_LOBBY_MEMBERS_MAX) {
        return false;
    }
    if (pending *taken_over = abandoned(true, 0)) {
        taken_over->abandoned = false;
        taken_over->forgotten = false;
        taken_over->max_members = max_members;
        return true;
    }
    pending *slot = call_room();
    if (slot == nullptr) {
        return false;
    }
    const SteamAPICall_t call = SteamMatchmaking()->CreateLobby(k_ELobbyTypeFriendsOnly, static_cast<int>(max_members));
    if (call == k_uAPICallInvalid || !steam_platform_internal_await_call(call, LobbyCreated_t::k_iCallback, on_created, slot)) {
        return false;
    }
    *slot = pending{true, true, false, 0, max_members, max_members, false};
    return true;
}

bool steam_lobby_join(uint64_t lobby) {
    if (!s.started || !steam_platform_ready() || !steam_lobby_id_valid(lobby) || in_flight() || (s.lobby != 0 && s.lobby != lobby)) {
        return false;
    }
    if (pending *taken_over = abandoned(false, lobby)) {
        taken_over->abandoned = false;
        taken_over->forgotten = false;
        return true;
    }
    pending *slot = call_room();
    if (slot == nullptr) {
        return false;
    }
    const SteamAPICall_t call = SteamMatchmaking()->JoinLobby(CSteamID(static_cast<uint64>(lobby)));
    if (call == k_uAPICallInvalid || !steam_platform_internal_await_call(call, LobbyEnter_t::k_iCallback, on_entered, slot)) {
        return false;
    }
    *slot = pending{true, false, false, lobby, 0, 0, false};
    return true;
}

void steam_lobby_leave(void) {
    if (!s.started || !steam_platform_ready()) {
        return;
    }
    for (pending &p : s.calls) {
        p.abandoned = p.abandoned || p.used;
    }
    if (s.lobby != 0) {
        SteamMatchmaking()->LeaveLobby(CSteamID(static_cast<uint64>(s.lobby)));
    }
    forget_lobby();
    drop_lobby_events();
}

void steam_lobby_forget(void) {
    if (!s.started) {
        return;
    }
    for (pending &p : s.calls) {
        p.forgotten = p.forgotten || (p.used && !p.abandoned);
        p.abandoned = p.abandoned || p.used;
    }
    forget_lobby();
    drop_lobby_events();
}

uint64_t steam_lobby_current(void) { return s.started ? s.lobby : 0; }

uint64_t steam_lobby_owner(void) { return s.started && s.lobby != 0 && steam_platform_ready() ? owner_of(s.lobby) : 0; }

uint32_t steam_lobby_members(uint64_t *out, uint32_t capacity) {
    if (!s.started || s.lobby == 0 || !steam_platform_ready() || (out == nullptr && capacity != 0)) {
        return 0;
    }
    const CSteamID lobby(static_cast<uint64>(s.lobby));
    const int count = SteamMatchmaking()->GetNumLobbyMembers(lobby);
    uint32_t taken = 0;
    for (int i = 0; i < count && taken < capacity; i++) {
        const uint64_t member = SteamMatchmaking()->GetLobbyMemberByIndex(lobby, i).ConvertToUint64();
        if (steam_lobby_member_valid(member)) {
            out[taken++] = member;
        }
    }
    return taken;
}

bool steam_lobby_set_data(const char *key, const char *value) {
    if (!s.started || s.lobby == 0 || !steam_platform_ready() || !steam_lobby_key_valid(key) || !steam_lobby_value_valid(value)) {
        return false;
    }
    return SteamMatchmaking()->SetLobbyData(CSteamID(static_cast<uint64>(s.lobby)), key, value);
}

steam_lobby_read_t steam_lobby_data(const char *key, char *out, size_t size) {
    if (out != nullptr && size > 0) {
        out[0] = '\0';
    }
    if (!s.started || s.lobby == 0 || !steam_platform_ready() || out == nullptr || size == 0 || !steam_lobby_key_valid(key)) {
        return STEAM_LOBBY_READ_NONE;
    }
    const char *value = SteamMatchmaking()->GetLobbyData(CSteamID(static_cast<uint64>(s.lobby)), key);
    if (value == nullptr) {
        return STEAM_LOBBY_READ_OK; /* Steam's own "unset" is "", this guards a NULL */
    }
    if (!steam_lobby_value_valid(value) || std::strlen(value) >= size) {
        return STEAM_LOBBY_READ_REFUSED;
    }
    std::memcpy(out, value, std::strlen(value) + 1);
    return STEAM_LOBBY_READ_OK;
}

bool steam_lobby_invite_dialog(void) {
    if (!s.started || s.lobby == 0 || !steam_platform_ready()) {
        return false;
    }
    SteamFriends()->ActivateGameOverlayInviteDialog(CSteamID(static_cast<uint64>(s.lobby)));
    return true;
}

bool steam_lobby_set_join_presence(bool on) {
    if (!s.started || !steam_platform_ready()) {
        return false;
    }
    if (!on) {
        clear_presence();
        return true;
    }
    if (s.lobby == 0) {
        return false;
    }
    char connect[64];
    std::snprintf(connect, sizeof(connect), "+connect_lobby %llu", static_cast<unsigned long long>(s.lobby));
    s.presence = SteamFriends()->SetRichPresence(CONNECT_KEY, connect);
    return s.presence;
}

uint64_t steam_lobby_launch_lobby(int argc, const char *const *argv) {
    const uint64_t named = steam_lobby_parse_argv(argc, argv);
    if (named != 0 || !steam_platform_ready()) {
        return named;
    }
    return launch_line_lobby();
}

bool steam_lobby_next_event(steam_lobby_event_t *out) {
    if (out == nullptr) {
        return false;
    }
    if (s.count == 0) {
        *out = steam_lobby_event_t{};
        return false;
    }
    *out = s.events[s.head];
    s.head = (s.head + 1) % EVENTS_MAX;
    s.count--;
    return true;
}

} // extern "C"
