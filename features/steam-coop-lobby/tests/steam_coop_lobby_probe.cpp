/* Two processes of one account in one Steam lobby, on the developer's Steam client as Spacewar
   (480): can the second enter the first's lobby, and what does each see when the other leaves,
   stops or is killed. Built where the SDK is, never run by CTest; its answers decide what the
   one-PC `--dial-local` run may lean on (README, "One PC"). SteamIDs and lobby ids are never
   printed. Exit 77 without a Steam client. */

#include "features/steam_platform/steam_lobby.h"
#include "features/steam_platform/steam_platform.h"
#include "steam_live.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

const char *s_role = "first";

const char *event_name(steam_lobby_event_type_t type) {
    switch (type) {
    case STEAM_LOBBY_EVENT_CREATED: return "CREATED";
    case STEAM_LOBBY_EVENT_ENTERED: return "ENTERED";
    case STEAM_LOBBY_EVENT_DATA: return "DATA";
    case STEAM_LOBBY_EVENT_MEMBER_JOINED: return "MEMBER_JOINED";
    case STEAM_LOBBY_EVENT_MEMBER_LEFT: return "MEMBER_LEFT";
    case STEAM_LOBBY_EVENT_OWNER: return "OWNER";
    case STEAM_LOBBY_EVENT_KICKED: return "KICKED";
    case STEAM_LOBBY_EVENT_JOIN_REQUESTED: return "JOIN_REQUESTED";
    }
    return "?";
}

const char *change_name(steam_lobby_change_t change) {
    switch (change) {
    case STEAM_LOBBY_CHANGE_LEFT: return "left";
    case STEAM_LOBBY_CHANGE_DROPPED: return "dropped";
    case STEAM_LOBBY_CHANGE_KICKED: return "kicked";
    case STEAM_LOBBY_CHANGE_JOINED: return "joined";
    default: return "none";
    }
}

uint64_t s_lobby;

void report(const char *when) {
    uint64_t members[STEAM_LOBBY_MEMBERS_MAX] = {};
    const uint32_t count = steam_lobby_members(members, STEAM_LOBBY_MEMBERS_MAX);
    const uint64_t self = steam_platform_user();
    printf("[%s] %s: in the lobby %s, members %u (self among them %s), owner is self %s\n", s_role, when, steam_lobby_current() == s_lobby && s_lobby != 0 ? "yes" : "no", count,
           count > 0 && members[0] == self ? "yes" : "no", steam_lobby_owner() == self ? "yes" : (steam_lobby_owner() == 0 ? "none" : "another"));
}

/* Pumps Steam for `seconds`, printing each lobby event as it comes. */
const steam_lobby_event_t *watch(double seconds, steam_lobby_event_type_t until = static_cast<steam_lobby_event_type_t>(0)) {
    static steam_lobby_event_t last;
    const steam_lobby_event_t *found = nullptr;
    steam_live::pass_until(seconds, [&] {
        steam_lobby_event_t e;
        while (steam_lobby_next_event(&e)) {
            const bool same = e.lobby == s_lobby;
            const bool member_self = e.member != 0 && e.member == steam_platform_user();
            printf("[%s]   event %s (this lobby %s, member is self %s, change %s, enter %d, ok %d)\n", s_role, event_name(e.type), same ? "yes" : "no", member_self ? "yes" : "no",
                   change_name(e.change), static_cast<int>(e.enter), e.ok ? 1 : 0);
            if (e.type == until) {
                last = e;
                found = &last;
            }
        }
        return found != nullptr;
    });
    return found;
}

bool enter(const char *what) {
    if (!steam_lobby_join(s_lobby)) {
        printf("[%s] %s: steam_lobby_join refused at once\n", s_role, what);
        return false;
    }
    const steam_lobby_event_t *entered = watch(20.0, STEAM_LOBBY_EVENT_ENTERED);
    if (entered == nullptr) {
        printf("[%s] %s: no ENTERED within 20 s\n", s_role, what);
        return false;
    }
    printf("[%s] %s: enter answered %s (EChatRoomEnterResponse %d), owner is self %s\n", s_role, what, entered->enter == STEAM_LOBBY_ENTER_OK ? "OK" : "not OK", entered->result,
           entered->member == steam_platform_user() ? "yes" : "no");
    return entered->enter == STEAM_LOBBY_ENTER_OK;
}

/* The second process. `how`: leave (an explicit leave, then a stop), stop (a stop alone, which
   leaves), forget (a stop that never calls LeaveLobby), hang (killed by the first), watch (stays
   while the first leaves). */
int second(const char *how, double stay_s) {
    s_role = "second";
    if (!steam_lobby_start()) {
        printf("[second] steam_lobby_start refused\n");
        return 1;
    }
    if (!enter("enter the first's lobby")) {
        steam_platform_stop();
        return 2;
    }
    report("entered");
    watch(stay_s);
    report("before going");
    if (strcmp(how, "leave") == 0) {
        steam_lobby_leave();
        report("left");
        watch(1.0);
    } else if (strcmp(how, "forget") == 0) {
        steam_lobby_forget();
        report("forgot");
    } else if (strcmp(how, "hang") == 0) {
        for (;;) {
            steam_live::pass(0.05);
        }
    }
    steam_platform_stop();
    printf("[second] stopped\n");
    return 0;
}

#ifdef _WIN32
struct child {
    PROCESS_INFORMATION process{};
};
bool spawn(child *c, const char *how, double stay_s) {
    wchar_t exe[1024];
    if (GetModuleFileNameW(nullptr, exe, 1024) == 0) {
        return false;
    }
    wchar_t command[1400];
    swprintf(command, 1400, L"\"%ls\" --second %hs %.1f %llu", exe, how, stay_s, static_cast<unsigned long long>(s_lobby));
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    return CreateProcessW(exe, command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &c->process) != 0;
}
bool running(child *c) { return WaitForSingleObject(c->process.hProcess, 0) == WAIT_TIMEOUT; }
void kill_child(child *c) { TerminateProcess(c->process.hProcess, 9); }
int code_of(child *c) {
    DWORD code = 0;
    GetExitCodeProcess(c->process.hProcess, &code);
    CloseHandle(c->process.hProcess);
    CloseHandle(c->process.hThread);
    return static_cast<int>(code);
}
#else
struct child {
    pid_t pid = -1;
    int status = 0;
    bool done = false;
};
char s_self[4096];
bool spawn(child *c, const char *how, double stay_s) {
    char stay[32], lobby[32];
    snprintf(stay, sizeof stay, "%.1f", stay_s);
    snprintf(lobby, sizeof lobby, "%llu", static_cast<unsigned long long>(s_lobby));
    c->pid = fork();
    if (c->pid == 0) {
        execl(s_self, s_self, "--second", how, stay, lobby, static_cast<char *>(nullptr));
        _exit(127);
    }
    return c->pid > 0;
}
bool running(child *c) {
    if (!c->done && waitpid(c->pid, &c->status, WNOHANG) == c->pid) {
        c->done = true;
    }
    return !c->done;
}
void kill_child(child *c) { kill(c->pid, SIGKILL); }
int code_of(child *c) {
    while (running(c)) {
        steam_live::pass(0.05);
    }
    return WIFEXITED(c->status) ? WEXITSTATUS(c->status) : 128;
}
#endif

/* Runs the second process to its end while this one keeps pumping Steam; `at` runs once
   `at_s` seconds in. */
template <typename At> int alongside(const char *how, double stay_s, double at_s, At at) {
    child c;
    if (!spawn(&c, how, stay_s)) {
        printf("[first] the second process did not start\n");
        return -1;
    }
    const double began = steam_live::now_s();
    bool done_at = false;
    while (running(&c) && steam_live::now_s() - began < 60.0) {
        watch(0.2);
        if (!done_at && steam_live::now_s() - began >= at_s) {
            done_at = true;
            at(&c);
        }
    }
    if (running(&c)) {
        kill_child(&c);
    }
    return code_of(&c);
}

bool create() {
    if (!steam_lobby_create(4)) {
        printf("[first] steam_lobby_create refused\n");
        return false;
    }
    const steam_lobby_event_t *created = watch(20.0, STEAM_LOBBY_EVENT_CREATED);
    if (created == nullptr || !created->ok) {
        printf("[first] no lobby\n");
        return false;
    }
    s_lobby = created->lobby;
    steam_lobby_set_data("probe", "1");
    report("created");
    return true;
}

/* A fresh lobby per case: once the account is out, Steam drops the empty lobby. */
bool fresh(const char *title) {
    printf("\n== %s ==\n", title);
    steam_lobby_leave();
    watch(1.0);
    return create();
}

/* After a case: is the first still in, and can another process still enter? */
void after(const char *when) {
    watch(3.0);
    report(when);
    printf("[first] a third process tries to enter: exited %d (0 entered, 2 refused)\n", alongside("stop", 0.5, 1e9, [](child *) {}));
}

int first() {
    if (!steam_lobby_start()) {
        return 1;
    }
    if (!fresh("1. the second enters, stays 4 s, leaves explicitly")) {
        return 1;
    }
    printf("[first] second exited %d\n", alongside("leave", 4.0, 1e9, [](child *) {}));
    after("after the second left");

    if (!fresh("2. the second enters and stops (steam_platform_stop, no explicit leave)")) {
        return 1;
    }
    printf("[first] second exited %d\n", alongside("stop", 4.0, 1e9, [](child *) {}));
    after("after the second stopped");

    if (!fresh("2b. the second enters, forgets and shuts down without LeaveLobby")) {
        return 1;
    }
    printf("[first] second exited %d\n", alongside("forget", 4.0, 1e9, [](child *) {}));
    after("after the second shut down without leaving");

    if (!fresh("3. the second enters and is killed")) {
        return 1;
    }
    printf("[first] second exited %d\n", alongside("hang", 0.0, 6.0, [](child *c) {
               printf("[first] killing the second\n");
               kill_child(c);
           }));
    watch(5.0);
    after("5 s after the kill");

    if (!fresh("4. the second stays while the first leaves")) {
        return 1;
    }
    printf("[first] second exited %d\n", alongside("watch", 10.0, 5.0, [](child *) {
               printf("[first] leaving\n");
               steam_lobby_leave();
               report("left");
           }));
    report("end");
    steam_lobby_leave();
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
#ifndef _WIN32
    if (realpath(argv[0], s_self) == nullptr) {
        return 1;
    }
#endif
    const int started = steam_live::start(steam_live::simulate_no_client(argc, argv));
    if (started != 0) {
        return started;
    }
    int code;
    if (argc == 5 && strcmp(argv[1], "--second") == 0) {
        s_lobby = strtoull(argv[4], nullptr, 10);
        code = second(argv[2], atof(argv[3]));
    } else {
        code = first();
        steam_platform_stop();
    }
    return code;
}
