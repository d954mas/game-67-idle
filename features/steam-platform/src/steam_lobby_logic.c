#include "features/steam_platform/steam_lobby.h"

#include <string.h>

enum {
    UNIVERSE_FIRST = 1, /* k_EUniversePublic */
    UNIVERSE_LAST = 4,  /* k_EUniverseDev */
    ACCOUNT_TYPE_INDIVIDUAL = 1,
    ACCOUNT_TYPE_CHAT = 8,
    INSTANCE_DESKTOP = 1, /* k_unSteamUserDefaultInstance */
    INSTANCE_FLAG_LOBBY = 0x40000, /* k_EChatInstanceFlagLobby */
    /* EChatRoomEnterResponse */
    ENTER_SUCCESS = 1,
    ENTER_DOESNT_EXIST = 2,
    ENTER_NOT_ALLOWED = 3,
    ENTER_FULL = 4,
    ENTER_BANNED = 6,
    ENTER_LIMITED = 7,
    ENTER_CLAN_DISABLED = 8,
    ENTER_COMMUNITY_BAN = 9,
    ENTER_MEMBER_BLOCKED_YOU = 10,
    ENTER_YOU_BLOCKED_MEMBER = 11,
    /* EChatMemberStateChange */
    CHANGE_ENTERED = 0x01,
    CHANGE_LEFT = 0x02,
    CHANGE_DISCONNECTED = 0x04,
    CHANGE_KICKED = 0x08,
    CHANGE_BANNED = 0x10,
};

static const char CONNECT_TOKEN[] = "+connect_lobby";

bool steam_lobby_id_valid(uint64_t lobby) {
    const uint32_t universe = (uint32_t)(lobby >> 56);
    const uint32_t type = (uint32_t)(lobby >> 52) & 0xFu;
    const uint32_t instance = (uint32_t)(lobby >> 32) & 0xFFFFFu;
    const uint32_t account = (uint32_t)lobby;
    return universe >= UNIVERSE_FIRST && universe <= UNIVERSE_LAST && type == ACCOUNT_TYPE_CHAT && (instance & INSTANCE_FLAG_LOBBY) != 0 && account != 0;
}

bool steam_lobby_member_valid(uint64_t member) {
    const uint32_t universe = (uint32_t)(member >> 56);
    const uint32_t type = (uint32_t)(member >> 52) & 0xFu;
    const uint32_t instance = (uint32_t)(member >> 32) & 0xFFFFFu;
    return universe >= UNIVERSE_FIRST && universe <= UNIVERSE_LAST && type == ACCOUNT_TYPE_INDIVIDUAL && instance == INSTANCE_DESKTOP && (uint32_t)member != 0;
}

/* A decimal number spelled one way: 1..20 digits, no leading zero, no wrap. */
static uint64_t parse_id(const char *text, size_t length) {
    if (length == 0 || length > 20 || (text[0] == '0')) {
        return 0;
    }
    uint64_t value = 0;
    for (size_t i = 0; i < length; i++) {
        if (text[i] < '0' || text[i] > '9') {
            return 0;
        }
        const uint64_t digit = (uint64_t)(text[i] - '0');
        if (value > (UINT64_MAX - digit) / 10u) {
            return 0;
        }
        value = value * 10u + digit;
    }
    return steam_lobby_id_valid(value) ? value : 0;
}

uint64_t steam_lobby_parse_connect(const char *text) {
    if (text == NULL) {
        return 0;
    }
    size_t length = 0;
    while (length < STEAM_LOBBY_CONNECT_MAX && text[length] != '\0') {
        length++;
    }
    if (length >= STEAM_LOBBY_CONNECT_MAX) {
        return 0;
    }
    uint64_t found = 0;
    int named = 0;
    bool want_id = false;
    size_t at = 0;
    while (at < length) {
        while (at < length && text[at] == ' ') {
            at++;
        }
        const size_t start = at;
        while (at < length && text[at] != ' ') {
            at++;
        }
        const size_t token = at - start;
        if (token == 0) {
            break;
        }
        if (want_id) {
            found = parse_id(text + start, token);
            want_id = false;
            if (found == 0) {
                return 0;
            }
        } else if (token == sizeof(CONNECT_TOKEN) - 1 && memcmp(text + start, CONNECT_TOKEN, token) == 0) {
            named++;
            want_id = true;
        }
    }
    return named == 1 && !want_id ? found : 0;
}

uint64_t steam_lobby_parse_argv(int argc, const char *const *argv) {
    if (argv == NULL || argc < 2) {
        return 0;
    }
    uint64_t found = 0;
    int named = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i] == NULL || strcmp(argv[i], CONNECT_TOKEN) != 0) {
            continue;
        }
        named++;
        const char *id = i + 1 < argc ? argv[i + 1] : NULL;
        size_t length = 0;
        while (id != NULL && length <= 20 && id[length] != '\0') {
            length++;
        }
        found = id != NULL ? parse_id(id, length) : 0;
        if (found == 0) {
            return 0;
        }
        i++;
    }
    return named == 1 ? found : 0;
}

static bool text_valid(const char *text, size_t least, size_t most, char lowest) {
    if (text == NULL) {
        return false;
    }
    size_t length = 0;
    for (; length <= most && text[length] != '\0'; length++) {
        if (text[length] < lowest || text[length] > '~') {
            return false;
        }
    }
    return length >= least && length <= most;
}

bool steam_lobby_key_valid(const char *key) { return text_valid(key, 1, STEAM_LOBBY_KEY_MAX, '!'); }

bool steam_lobby_value_valid(const char *value) { return text_valid(value, 0, STEAM_LOBBY_VALUE_MAX, ' '); }

steam_lobby_enter_t steam_lobby_enter_outcome(uint32_t response, bool self_is_owner) {
    if (response == ENTER_SUCCESS || self_is_owner) {
        return STEAM_LOBBY_ENTER_OK;
    }
    switch (response) {
    case ENTER_DOESNT_EXIST: return STEAM_LOBBY_ENTER_GONE;
    case ENTER_FULL: return STEAM_LOBBY_ENTER_FULL;
    case ENTER_NOT_ALLOWED:
    case ENTER_BANNED:
    case ENTER_LIMITED:
    case ENTER_CLAN_DISABLED:
    case ENTER_COMMUNITY_BAN:
    case ENTER_MEMBER_BLOCKED_YOU:
    case ENTER_YOU_BLOCKED_MEMBER: return STEAM_LOBBY_ENTER_DENIED;
    default: return STEAM_LOBBY_ENTER_ERROR;
    }
}

steam_lobby_change_t steam_lobby_member_change(uint32_t flags) {
    if ((flags & (CHANGE_KICKED | CHANGE_BANNED)) != 0) {
        return STEAM_LOBBY_CHANGE_KICKED;
    }
    if ((flags & CHANGE_DISCONNECTED) != 0) {
        return STEAM_LOBBY_CHANGE_DROPPED;
    }
    if ((flags & CHANGE_LEFT) != 0) {
        return STEAM_LOBBY_CHANGE_LEFT;
    }
    return (flags & CHANGE_ENTERED) != 0 ? STEAM_LOBBY_CHANGE_JOINED : STEAM_LOBBY_CHANGE_NONE;
}
