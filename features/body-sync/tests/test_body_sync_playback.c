#include <math.h>
#include <stdio.h>
#include <string.h>

#include "sync_playback.h"
#include "unity.h"

/* The playback receiver alone: the clock under loss, duplicates, reordering and silence, the
   buffer's interpolation and rare groups, the drive limits and the render offset. No Box3D. */

/* Unity's float asserts are compiled out in this build: plain comparisons instead. */
#define NEAR(tolerance, want, got) TEST_ASSERT_TRUE(fabs((double)(want) - (double)(got)) <= (double)(tolerance))
#define SAME(want, got) TEST_ASSERT_TRUE((double)(want) == (double)(got))

void setUp(void) {}
void tearDown(void) {}

static sync_playback_t pb;
static uint64_t rng = 0x2545F4914F6CDD1Dull;
static uint32_t next(void) {
    rng = rng * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(rng >> 33);
}

/* A body moving along x at 3 m/s: 0.05 m a tick, so a sample tick names its position. */
static sync_record_t moving(uint16_t slot, uint32_t sample) {
    sync_record_t r;
    memset(&r, 0, sizeof(r));
    r.slot = slot;
    r.sim = true;
    r.position[0] = 0.05f * (float)sample;
    r.position[1] = 1.0f;
    r.rotation[3] = 1.0f;
    r.velocity[0] = 3.0f;
    return r;
}

/* Playback time in the owner's ticks: the timeline counts it from its base. */
static double abs_playback(const sync_timeline_t *t) { return (double)t->base + t->playback; }

static void deliver(uint8_t timeline, uint32_t sample, uint32_t local, uint16_t slot) {
    sync_playback_arrival(&pb, timeline, sample, local);
    sync_record_t r = moving(slot, sample);
    sync_playback_file(&pb, timeline, sample, &r);
}

typedef struct flight {
    uint32_t at, sample;
} flight_t;

/* Over loss, duplicates and reordering, playback never goes back, never passes the newest
   sample, and moves at most SYNC_PACE_FAST a tick except at a jump it reports; the copy it gives
   sits on the owner's path. */
static void test_playback_time_is_monotone_and_bounded(void) {
    sync_playback_init(&pb, 60, 100.0f);
    static flight_t queue[8192];
    uint32_t queued = 0;
    double last = -1e300;
    uint32_t jumps = 0;
    for (uint32_t local = 0; local < 3000; local++) {
        uint32_t sample = 5000u + local;
        bool silent = local >= 1500 && local < 1530; /* a gap the pace catches up after */
        if (!silent && next() % 100 >= 10) {
            uint32_t delay = 3u + next() % 7u;
            queue[queued++ % 8192] = (flight_t){local + delay, sample};
            if (next() % 100 < 5) {
                queue[queued++ % 8192] = (flight_t){local + delay + 1u + next() % 5u, sample}; /* a duplicate */
            }
        }
        for (uint32_t i = 0; i < queued && i < 8192; i++) {
            if (queue[i].at == local) {
                deliver(0, queue[i].sample, local, 7);
            }
        }
        sync_playback_advance(&pb, local);
        const sync_timeline_t *t = &pb.timelines[0];
        if (!t->started) {
            continue;
        }
        bool jumped = t->jumped_at == local + 1u;
        jumps += jumped ? 1u : 0u;
        TEST_ASSERT_TRUE_MESSAGE(abs_playback(t) >= last, "playback stepped back");
        TEST_ASSERT_TRUE_MESSAGE(abs_playback(t) <= (double)t->newest, "playback passed the newest sample");
        if (last > -1e299 && !jumped) {
            TEST_ASSERT_TRUE_MESSAGE(abs_playback(t) - last <= SYNC_PACE_FAST + 1e-6, "playback outran its pace");
        }
        last = abs_playback(t);
        sync_play_t play;
        sync_playback_sample(&pb, 7, &play);
        if (play.known && !play.frozen && abs_playback(t) >= 5000.0) {
            NEAR(2e-3f, 0.05f * (float)abs_playback(t), play.position[0]);
        }
    }
    TEST_ASSERT_EQUAL_UINT32(0, jumps); /* a 30-tick gap is caught up by pace, not jumped */
}

/* A new timeline starts the delay behind its first sample and plays that far behind the path. A
   seat that rejoins starts a new timeline, from its new ticks. */
static void test_the_clock_starts_a_delay_behind_and_after_a_rejoin(void) {
    sync_playback_init(&pb, 60, 100.0f);
    deliver(0, 1000, 0, 3);
    sync_playback_advance(&pb, 0);
    const sync_timeline_t *t = &pb.timelines[0];
    SAME(1000.0 - (double)pb.delay, abs_playback(t));
    sync_play_t play;
    sync_playback_sample(&pb, 3, &play);
    TEST_ASSERT_TRUE(play.known); /* before its first snapshot a body holds that pose */
    SAME(50.0f, play.position[0]);
    for (uint32_t local = 1; local < 200; local++) {
        deliver(0, 1000u + local, local, 3);
        sync_playback_advance(&pb, local);
    }
    NEAR(0.5, 1199.0 - (double)pb.delay, abs_playback(t));
    /* The seat leaves and joins again: its ticks start over, far below the old ones. */
    sync_playback_forget_seat(&pb, 0, false);
    TEST_ASSERT_FALSE(pb.bodies[3].has);
    for (uint32_t local = 200; local < 400; local++) {
        deliver(0, 10u + (local - 200u), local, 3);
        sync_playback_advance(&pb, local);
    }
    NEAR(0.5, 209.0 - (double)pb.delay, abs_playback(t));
    sync_playback_sample(&pb, 3, &play);
    TEST_ASSERT_TRUE(play.known && !play.frozen);
    NEAR(2e-3f, 0.05f * (float)abs_playback(t), play.position[0]);
}

/* A body its owner stops sending freezes at its newest snapshot while its timeline plays on;
   a silent timeline waits at its newest sample, and when packets come again far ahead it
   jumps once, says so and drops the path it jumped over. */
static void test_freeze_and_jump(void) {
    sync_playback_init(&pb, 60, 100.0f);
    uint32_t local = 0;
    for (; local < 100; local++) {
        deliver(0, local, local, 2);
        deliver(0, local, local, 9);
        sync_playback_advance(&pb, local);
    }
    uint32_t last = local - 1u;
    sync_play_t play;
    for (; local < 130; local++) {
        deliver(0, local, local, 9);
        sync_playback_advance(&pb, local);
        sync_playback_sample(&pb, 2, &play);
        TEST_ASSERT_EQUAL(abs_playback(&pb.timelines[0]) > (double)last + (double)pb.freeze, play.frozen);
    }
    TEST_ASSERT_TRUE(play.frozen);
    SAME(0.05f * (float)last, play.position[0]);
    uint32_t newest = local - 1u;
    for (; local < 200; local++) {
        sync_playback_advance(&pb, local);
        TEST_ASSERT_TRUE(abs_playback(&pb.timelines[0]) <= (double)newest);
    }
    TEST_ASSERT_EQUAL_UINT32(0, pb.timelines[0].jumps); /* waiting is no jump */
    for (; local < 220; local++) {
        deliver(0, local, local, 2);
        sync_playback_advance(&pb, local);
        if (local == 200) {
            sync_playback_sample(&pb, 2, &play);
            TEST_ASSERT_TRUE(play.jumped);
        }
    }
    TEST_ASSERT_EQUAL_UINT32(1, pb.timelines[0].jumps);
    sync_playback_sample(&pb, 2, &play);
    TEST_ASSERT_FALSE(play.frozen || play.jumped);
    TEST_ASSERT_TRUE_MESSAGE(pb.bodies[2].snapshots[0].tick >= 200u, "a snapshot from before the jump stayed");
}

/* One trace of an honest path: one-way ticks before and after tick 600, extra jitter, loss and
   duplicates in percent, a cut (sent, all lost) and a pause (the sender stops ticking, then goes
   on from there, or skips the paused ticks: a hitch it catches up). */
typedef struct trace {
    const char *name;
    uint32_t way, way_after, jitter, loss, dup;
    uint32_t cut_from, cut_to;
    uint32_t pause_from, pause_to;
    bool skip;
} trace_t;

/* Whatever the trace: playback never goes back and never passes the newest sample; it steps at
   most SYNC_PACE_FAST a tick but at a jump, which goes forward only and leaves no body a
   snapshot at or before playback but its newest; the pace stays in its bounds; and at the end
   the copy plays within a jump of the newest sample, on the owner's path. On a path whose
   jitter fits the delay, 1.5 s after the last change (a rise, a cut, a pause) the buffer is
   back, however large the change was: playback never waits at the newest sample, and lies on
   average at least half the delay below it. */
static void test_the_clock_table(void) {
    static const trace_t traces[] = {
        {"steady", 4, 4, 0, 0, 0, 0, 0, 0, 0, false},
        {"jitter, loss, duplicates", 3, 3, 6, 10, 5, 0, 0, 0, 0, false},
        {"latency drop", 18, 3, 2, 2, 0, 0, 0, 0, 0, false},
        {"latency rise", 3, 18, 2, 2, 0, 0, 0, 0, 0, false},
        {"latency rise of 200 ms", 3, 15, 2, 10, 0, 0, 0, 0, 0, false},
        {"short cut", 4, 4, 2, 5, 0, 300, 330, 0, 0, false},
        {"long cut", 9, 9, 3, 10, 2, 300, 480, 0, 0, false},
        {"sender pause", 4, 4, 2, 2, 0, 0, 0, 300, 420, false},
        {"sender pause of 0.3 s", 4, 4, 2, 2, 0, 0, 0, 300, 318, false},
        {"sender pause of 0.9 s", 4, 4, 2, 2, 0, 0, 0, 300, 354, false},
        {"sender hitch", 4, 4, 2, 2, 0, 0, 0, 300, 420, true},
        {"slow rough path", 9, 9, 9, 10, 5, 700, 760, 0, 0, false},
    };
    static flight_t queue[8192];
    for (size_t row = 0; row < sizeof(traces) / sizeof(traces[0]); row++) {
        const trace_t *tr = &traces[row];
        sync_playback_init(&pb, 60, 100.0f);
        rng = 0x2545F4914F6CDD1Dull + row;
        uint32_t queued = 0, sender = 9000u;
        double last = -1e300;
        uint32_t changed = tr->way_after != tr->way ? 600u : 0u;
        changed = tr->cut_to > changed ? tr->cut_to : changed;
        changed = tr->pause_to > changed ? tr->pause_to : changed;
        const uint32_t refilled = changed + tr->way_after + 90u;
        const bool fits = tr->jitter + 2u < pb.delay;
        double least = 1e300, sum = 0.0;
        uint32_t counted = 0;
        for (uint32_t local = 0; local < 1500; local++) {
            const bool paused = local >= tr->pause_from && local < tr->pause_to;
            if (!paused) {
                sender = tr->skip && local == tr->pause_to ? 9000u + local : sender + 1u;
                const bool cut = local >= tr->cut_from && local < tr->cut_to;
                if (!cut && next() % 100 >= tr->loss) {
                    uint32_t way = (local < 600 ? tr->way : tr->way_after) + (tr->jitter ? next() % (tr->jitter + 1u) : 0u);
                    queue[queued++ % 8192] = (flight_t){local + way, sender};
                    if (next() % 100 < tr->dup) {
                        queue[queued++ % 8192] = (flight_t){local + way + 1u + next() % 4u, sender};
                    }
                }
            }
            for (uint32_t i = 0; i < queued && i < 8192; i++) {
                if (queue[i].at == local) {
                    deliver(0, queue[i].sample, local, 7);
                    if (queue[i].sample % 10u == 0) {
                        deliver(0, queue[i].sample, local, 8);
                    }
                }
            }
            sync_playback_advance(&pb, local);
            const sync_timeline_t *t = &pb.timelines[0];
            if (!t->started) {
                continue;
            }
            const bool jumped = t->jumped_at == local + 1u;
            TEST_ASSERT_TRUE_MESSAGE(abs_playback(t) >= last, tr->name);
            TEST_ASSERT_TRUE_MESSAGE(abs_playback(t) <= (double)t->newest, tr->name);
            TEST_ASSERT_TRUE_MESSAGE((double)t->pace >= SYNC_PACE_SLOW - 1e-6 && (double)t->pace <= SYNC_PACE_FAST + 1e-6, tr->name);
            if (last > -1e299 && !jumped) {
                TEST_ASSERT_TRUE_MESSAGE(abs_playback(t) - last <= SYNC_PACE_FAST + 1e-6, tr->name);
            }
            if (jumped) {
                TEST_ASSERT_TRUE_MESSAGE(abs_playback(t) > last, tr->name);
                for (uint16_t slot = 7; slot <= 8; slot++) {
                    const sync_buffered_t *b = &pb.bodies[slot];
                    for (uint8_t k = 0; k + 1u < b->count; k++) {
                        TEST_ASSERT_TRUE_MESSAGE((double)b->snapshots[k].tick - (double)t->base > t->playback, "a jump kept the path it passed");
                    }
                }
            }
            last = abs_playback(t);
            if (fits && local >= refilled) {
                least = fmin(least, (double)t->newest - abs_playback(t));
                sum += (double)t->newest - abs_playback(t);
                counted++;
            }
        }
        if (fits) {
            TEST_ASSERT_TRUE_MESSAGE(least > 0.0 && sum / (double)counted >= 0.5 * (double)pb.delay, tr->name);
        }
        const sync_timeline_t *t = &pb.timelines[0];
        TEST_ASSERT_TRUE_MESSAGE((double)t->newest - abs_playback(t) <= (double)pb.jump, tr->name);
        sync_play_t play;
        sync_playback_sample(&pb, 7, &play);
        TEST_ASSERT_TRUE_MESSAGE(play.known, tr->name);
        if (!play.frozen) {
            NEAR(2e-3f, 0.05f * (float)abs_playback(t), play.position[0]);
        }
    }
}

/* An underrun forgets the offset: once playback reaches the newest sample with the target past
   it, the first new sample sets the offset, even one from a path 20 ticks slower, which a
   rise-only clock would ignore. Until then playback waits where it is. */
static void test_an_underrun_lets_the_next_sample_set_the_offset(void) {
    sync_playback_init(&pb, 60, 100.0f);
    uint32_t local = 0;
    for (; local < 100; local++) {
        deliver(0, 4000u + local, local, 5);
        sync_playback_advance(&pb, local);
    }
    const sync_timeline_t *t = &pb.timelines[0];
    const double before = t->offset;
    TEST_ASSERT_TRUE(t->timed);
    for (; local < 100u + 30u; local++) {
        sync_playback_advance(&pb, local);
    }
    TEST_ASSERT_FALSE_MESSAGE(t->timed, "an underrun kept the offset");
    SAME((double)t->newest, abs_playback(t));
    /* The sender went on; its next sample comes 20 ticks slower than the path did. */
    const uint32_t sample = 4000u + local - 20u;
    deliver(0, sample, local, 5);
    TEST_ASSERT_TRUE(t->timed);
    SAME(before - 20.0, t->offset);
    uint32_t line = 0;
    TEST_ASSERT_TRUE(sync_playback_line_tick(&pb, 0, sample, &line));
    TEST_ASSERT_EQUAL_UINT32(local, line);
}

/* A jump that lands short of a quiet timeline's newest sample still plays it: its rare groups
   and its rest pose apply though nothing more comes. */
static void test_a_jump_then_quiet_plays_the_newest(void) {
    sync_playback_init(&pb, 60, 100.0f);
    uint32_t local = 0;
    for (; local < 100; local++) {
        deliver(0, local, local, 4);
        sync_playback_advance(&pb, local);
    }
    for (; local < 300; local++) { /* a cut; the sender ticks on */
        sync_playback_advance(&pb, local);
    }
    sync_record_t r = moving(4, local);
    r.at_rest = true;
    r.rare.groups = SYNC_RARE_FLAGS;
    r.rare.flags = 0x5u;
    sync_playback_arrival(&pb, 0, local, local);
    sync_playback_file(&pb, 0, local, &r);
    const uint32_t last = local;
    for (; local < last + 20u; local++) {
        sync_playback_advance(&pb, local);
    }
    TEST_ASSERT_EQUAL_UINT32(1, pb.timelines[0].jumps);
    uint8_t known = 0;
    const sync_rare_t *rare = sync_playback_rare(&pb, 4, &known);
    TEST_ASSERT_TRUE(known & SYNC_RARE_FLAGS);
    TEST_ASSERT_EQUAL_UINT32(0x5u, rare->flags);
    sync_play_t play;
    sync_playback_sample(&pb, 4, &play);
    TEST_ASSERT_TRUE(play.at_rest);
    SAME(0.05f * (float)last, play.position[0]);
}

static void set_playback(double t) {
    pb.timelines[0].started = true; /* not active: advance plays bodies without moving the clock */
    pb.timelines[0].playback = t;
}

static void file_at(uint16_t slot, uint32_t tick, const sync_record_t *r) {
    TEST_ASSERT_EQUAL_UINT16(slot, r->slot);
    sync_playback_file(&pb, 0, tick, r);
}

/* Sim snapshots by cubic Hermite (a ballistic arc is a cubic: met exactly), copy snapshots by
   a straight line. */
static void test_hermite_for_sim_linear_for_copy(void) {
    sync_playback_init(&pb, 60, 100.0f);
    const float g = -12.0f, v0 = 6.0f, dt = 1.0f / 60.0f;
    for (uint32_t k = 10; k <= 14; k += 4) {
        float tau = (float)k * dt;
        sync_record_t r = moving(1, 0);
        r.position[0] = 0.0f;
        r.position[1] = v0 * tau + 0.5f * g * tau * tau;
        r.velocity[0] = 0.0f;
        r.velocity[1] = v0 + g * tau;
        file_at(1, k, &r);
        r.slot = 2;
        r.sim = false;
        r.velocity[1] = 0.0f; /* a copy record carries none */
        file_at(2, k, &r);
    }
    set_playback(12.0);
    sync_play_t sim, copy;
    sync_playback_sample(&pb, 1, &sim);
    sync_playback_sample(&pb, 2, &copy);
    float tau = 12.0f * dt, arc = v0 * tau + 0.5f * g * tau * tau;
    NEAR(1e-5f, arc, sim.position[1]);
    float y10 = v0 * 10.0f * dt + 0.5f * g * 100.0f * dt * dt, y14 = v0 * 14.0f * dt + 0.5f * g * 196.0f * dt * dt;
    NEAR(1e-6f, 0.5f * (y10 + y14), copy.position[1]);
    TEST_ASSERT_TRUE(fabsf(copy.position[1] - arc) > 1e-4f);
    /* Copy records carry no velocity: the line between the two gives it. */
    NEAR(1e-3f, (y14 - y10) / (4.0f * dt), copy.velocity[1]);
}

/* A dynamic hold of a still owner leaves a hair of error alone (any velocity set wakes the
   island around it) and corrects past it. */
static void test_a_still_owner_is_not_corrected_for_a_hair(void) {
    sync_play_t play;
    memset(&play, 0, sizeof(play));
    play.known = true;
    play.rotation[3] = 1.0f;
    const float q[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float near_p[3] = {0.5f * SYNC_CORRECT_REST_M, 0.0f, 0.0f}, far_p[3] = {5.0f * SYNC_CORRECT_REST_M, 0.0f, 0.0f}, v[3], w[3];
    sync_drive_dynamic(near_p, q, &play, 1.0f / 60.0f, v, w);
    TEST_ASSERT_TRUE_MESSAGE(v[0] == 0.0f && v[1] == 0.0f && v[2] == 0.0f, "a hair of error was corrected");
    sync_drive_dynamic(far_p, q, &play, 1.0f / 60.0f, v, w);
    TEST_ASSERT_TRUE(v[0] < 0.0f);
    play.velocity[0] = 0.5f; /* a moving owner is always followed */
    sync_drive_dynamic(near_p, q, &play, 1.0f / 60.0f, v, w);
    TEST_ASSERT_TRUE(v[0] > 0.0f);
}

/* Rotation turns the shorter way, even when the owner's quaternion changed sign. */
static void test_rotation_takes_the_shorter_arc(void) {
    sync_playback_init(&pb, 60, 100.0f);
    sync_record_t r = moving(4, 0);
    file_at(4, 10, &r);
    float half = 0.5f * 20.0f * 3.14159265f / 180.0f;
    r.rotation[1] = -sinf(half);
    r.rotation[3] = -cosf(half); /* 20 degrees about y, written negated */
    file_at(4, 12, &r);
    set_playback(11.0);
    sync_play_t play;
    sync_playback_sample(&pb, 4, &play);
    float angle = 2.0f * acosf(fminf(1.0f, fabsf(play.rotation[3]))) * 180.0f / 3.14159265f;
    NEAR(0.5f, 10.0f, angle);
}

/* A rest snapshot gives its pose to the bit and stops the copy; past the newest snapshot the
   copy freezes after its freeze span. */
static void test_a_rest_pose_is_exact(void) {
    sync_playback_init(&pb, 60, 100.0f);
    sync_record_t r = moving(5, 0);
    r.position[0] = 1.2345679f;
    r.position[2] = -0.1f;
    r.at_rest = true;
    r.sim = true;
    memset(r.velocity, 0, sizeof(r.velocity));
    file_at(5, 10, &r);
    sync_record_t later = moving(5, 40);
    file_at(5, 12, &later);
    set_playback(11.5);
    sync_play_t play;
    sync_playback_sample(&pb, 5, &play);
    TEST_ASSERT_TRUE(play.at_rest);
    TEST_ASSERT_EQUAL_MEMORY(r.position, play.position, sizeof(r.position));
    TEST_ASSERT_EQUAL_MEMORY(r.rotation, play.rotation, sizeof(r.rotation));
    set_playback(12.0 + (double)pb.freeze);
    sync_playback_sample(&pb, 5, &play);
    TEST_ASSERT_FALSE(play.frozen);
    set_playback(12.5 + (double)pb.freeze);
    sync_playback_sample(&pb, 5, &play);
    TEST_ASSERT_TRUE(play.frozen);
}

/* Rare groups play at their snapshot's time and stay; a late record keeps only groups newer
   than those played. */
static void test_rare_groups_play_on_time_and_stay(void) {
    sync_playback_init(&pb, 60, 100.0f);
    sync_record_t r = moving(6, 0);
    r.rare.groups = SYNC_RARE_FLAGS | SYNC_RARE_DATA;
    r.rare.flags = 3;
    r.rare.data_size = 2;
    r.rare.data[0] = 'a';
    r.rare.data[1] = 'b';
    file_at(6, 10, &r);
    sync_record_t plain = moving(6, 12);
    file_at(6, 12, &plain);
    uint8_t known = 0;
    set_playback(9.0);
    sync_playback_advance(&pb, 0);
    sync_playback_rare(&pb, 6, &known);
    TEST_ASSERT_EQUAL_UINT8(0, known);
    set_playback(12.0);
    sync_playback_advance(&pb, 1);
    const sync_rare_t *rare = sync_playback_rare(&pb, 6, &known);
    TEST_ASSERT_EQUAL_UINT8(SYNC_RARE_FLAGS | SYNC_RARE_DATA, known);
    TEST_ASSERT_EQUAL_UINT8(3, rare->flags);
    TEST_ASSERT_EQUAL_UINT8(2, rare->data_size);
    TEST_ASSERT_EQUAL_MEMORY("ab", rare->data, 2);
    sync_record_t late = moving(6, 11);
    late.rare.groups = SYNC_RARE_FLAGS;
    late.rare.flags = 5;
    TEST_ASSERT_EQUAL(SYNC_FILE_LATE, sync_playback_file(&pb, 0, 11, &late));
    TEST_ASSERT_EQUAL_UINT8(5, sync_playback_rare(&pb, 6, &known)->flags);
    late.rare.flags = 7;
    TEST_ASSERT_EQUAL(SYNC_FILE_LATE, sync_playback_file(&pb, 0, 8, &late));
    TEST_ASSERT_EQUAL_UINT8(5, sync_playback_rare(&pb, 6, &known)->flags);
    TEST_ASSERT_EQUAL(SYNC_FILE_DUPLICATE, sync_playback_file(&pb, 0, 12, &plain));
}

/* A full buffer keeps its span when everything is still to play, and a dropped snapshot's
   rare groups are not lost. */
static void test_a_full_buffer_thins_and_keeps_its_span(void) {
    sync_playback_init(&pb, 60, 100.0f);
    set_playback(0.5);
    for (uint32_t k = 1; k <= 30; k++) {
        sync_record_t r = moving(8, k);
        if (k == 2) { /* the densest stretch's first inner snapshot: the first one thinned */
            r.rare.groups = SYNC_RARE_FLAGS;
            r.rare.flags = 9;
        }
        file_at(8, k, &r);
    }
    const sync_buffered_t *b = &pb.bodies[8];
    TEST_ASSERT_EQUAL_UINT8(SYNC_PLAYBACK_SNAPSHOTS, b->count);
    TEST_ASSERT_EQUAL_UINT32(1, b->snapshots[0].tick);
    TEST_ASSERT_EQUAL_UINT32(30, b->snapshots[b->count - 1].tick);
    set_playback(30.0);
    sync_playback_advance(&pb, 0);
    uint8_t known = 0;
    TEST_ASSERT_EQUAL_UINT8(9, sync_playback_rare(&pb, 8, &known)->flags);
    TEST_ASSERT_TRUE(known & SYNC_RARE_FLAGS);
    sync_play_t play;
    set_playback(17.5);
    sync_playback_sample(&pb, 8, &play);
    NEAR(1e-4f, 0.875f, play.position[0]); /* straight motion survives thinning */
}

/* A kinematic copy may not be driven past the seam's speeds; a dynamic one's correction is
   bounded on top of its owner's velocity. */
static void test_drive_limits(void) {
    const float dt = 1.0f / 60.0f, at[3] = {0, 0, 0}, still[4] = {0, 0, 0, 1};
    sync_play_t play;
    memset(&play, 0, sizeof(play));
    play.rotation[3] = 1.0f;
    play.position[0] = 10.0f * dt * 0.99f;
    TEST_ASSERT_TRUE(sync_drive_reachable(at, still, &play, dt, 10.0f, 10.0f));
    play.position[0] = 10.0f * dt * 1.01f;
    TEST_ASSERT_FALSE(sync_drive_reachable(at, still, &play, dt, 10.0f, 10.0f));
    play.position[0] = 0.0f;
    float half = 0.5f * 10.0f * dt * 1.05f;
    play.rotation[1] = sinf(half);
    play.rotation[3] = cosf(half);
    TEST_ASSERT_FALSE(sync_drive_reachable(at, still, &play, dt, 10.0f, 10.0f));
    memset(&play, 0, sizeof(play));
    play.rotation[3] = 1.0f;
    play.position[0] = 1.0f;
    play.velocity[0] = 2.0f;
    float v[3], w[3];
    sync_drive_dynamic(at, still, &play, dt, v, w);
    NEAR(1e-4f, 2.0f + SYNC_CORRECT_SPEED, v[0]);
    play.position[0] = 0.01f;
    sync_drive_dynamic(at, still, &play, dt, v, w);
    NEAR(1e-3f, 2.0f + 0.01f / (SYNC_CORRECT_TICKS * dt), v[0]);
}

/* Ticks a render offset of `length` along x takes to close at `hz`, each tick's step checked: at
   most a tenth of it a 60th of a second or 2 cm, and at most 5 cm plus that tenth of what lies past
   1 m; at least 2 cm a 60th of a second or all that is left. */
static uint32_t offset_closes(float length, float hz) {
    const float dt = 1.0f / hz, frame = 60.0f / hz;
    sync_offset_t o;
    sync_offset_clear(&o);
    o.position[0] = length;
    uint32_t ticks = 0;
    while (o.position[0] != 0.0f && ticks < 1000u) {
        float before = o.position[0];
        sync_offset_decay(&o, dt);
        float step = before - o.position[0], share = 1.0f - powf(0.9f, frame);
        float cap = 0.05f * frame + share * fmaxf(before - 1.0f, 0.0f);
        TEST_ASSERT_TRUE(o.position[0] >= 0.0f);
        TEST_ASSERT_TRUE(step <= fminf(fmaxf(share * before, 0.02f * frame), cap) * 1.001f);
        TEST_ASSERT_TRUE(step >= fminf(before, 0.02f * frame) * 0.999f);
        ticks++;
    }
    TEST_ASSERT_TRUE(o.position[0] == 0.0f);
    return ticks;
}

/* One tick's step of an offset of `length` at 60 Hz. */
static float offset_step(float length) {
    sync_offset_t o;
    sync_offset_clear(&o);
    o.position[0] = length;
    sync_offset_decay(&o, 1.0f / 60.0f);
    return length - o.position[0];
}

/* The law's cap: no offset up to 1 m steps past 5 cm a tick, and the step grows with the length
   without a break, never faster than the length (a step of the cap at 1 m would be a jump of its
   own). */
static void test_offset_cap_holds(void) {
    float last = 0.0f;
    bool holds = true;
    for (float d = 0.001f; d <= SYNC_OFFSET_SNAP_M && holds; d += 0.001f) {
        float step = offset_step(d);
        holds = !((d <= 1.0f && step > 0.05f * 1.0001f) || step < last - 1e-6f || step > last + 0.001f + 1e-5f);
        last = step;
    }
    TEST_ASSERT_TRUE_MESSAGE(holds, "the law steps past 5 cm under 1 m or breaks");
}

/* The offset keeps the drawn pose where it was and gives it back by one law, whatever set it: a
   tenth of its length a tick at 60 Hz, never less than 2 cm and up to 1 m never more than 5 cm,
   its turn by the tenth and never less than 4 degrees; past 5 m it is cleared and the copy is
   seen to jump. */
static void test_render_offset(void) {
    sync_offset_t o;
    sync_offset_clear(&o);
    const float a[3] = {0, 0, 0}, b[3] = {1.5f, 0, 0}, q[4] = {0, 0, 0, 1};
    sync_offset_absorb(&o, a, q, b, q);
    SAME(-1.5f, o.position[0]);
    /* 1 m steps at most 5 cm a tick and closes in 29 ticks; 5 m closes in 50, 0.83 s, and in about
       the same time at 30 Hz: the law is set in time, not in ticks. */
    TEST_ASSERT_TRUE(offset_closes(0.5f, 60.0f) <= 19u);
    TEST_ASSERT_TRUE(offset_closes(1.0f, 60.0f) <= 29u);
    for (float d = 0.003f; d <= SYNC_OFFSET_SNAP_M; d *= 1.7f) {
        TEST_ASSERT_TRUE(offset_closes(d, 60.0f) <= 50u);
        TEST_ASSERT_TRUE(offset_closes(d, 30.0f) <= 26u);
    }
    TEST_ASSERT_TRUE(offset_closes(SYNC_OFFSET_SNAP_M, 60.0f) <= 50u);
    /* A half turn closes in 25 ticks, each at most a tenth of its angle or 4 degrees. */
    sync_offset_clear(&o);
    const float turned[4] = {0.0f, 1.0f, 0.0f, 0.0f};
    sync_offset_absorb(&o, a, turned, a, q);
    uint32_t ticks = 0;
    float angle = 3.14159265f;
    while (o.rotation[3] < 1.0f && ticks < 1000u) {
        sync_offset_decay(&o, 1.0f / 60.0f);
        float left = 2.0f * atan2f(sqrtf(o.rotation[0] * o.rotation[0] + o.rotation[1] * o.rotation[1] + o.rotation[2] * o.rotation[2]), fabsf(o.rotation[3]));
        TEST_ASSERT_TRUE(angle - left <= fmaxf(0.1f * angle, 0.0698f) * 1.001f + 1e-5f);
        angle = left;
        ticks++;
    }
    TEST_ASSERT_TRUE(ticks <= 25u);
    /* A turn stored on the w < 0 hemisphere (-q is the same turn) shortens the same way: its angle
       falls every tick and its axis stays, never flipping to the other side. */
    sync_offset_clear(&o);
    const float half = 0.5f * 0.5236f, axis[3] = {0.6f, 0.0f, 0.8f};
    for (int i = 0; i < 3; i++) {
        o.rotation[i] = -axis[i] * sinf(half);
    }
    o.rotation[3] = -cosf(half);
    angle = 0.5236f;
    for (ticks = 0; o.rotation[3] != 1.0f && fabsf(o.rotation[3]) < 1.0f && ticks < 1000u; ticks++) {
        sync_offset_decay(&o, 1.0f / 60.0f);
        float v = sqrtf(o.rotation[0] * o.rotation[0] + o.rotation[1] * o.rotation[1] + o.rotation[2] * o.rotation[2]);
        float left = 2.0f * atan2f(v, fabsf(o.rotation[3]));
        TEST_ASSERT_TRUE(left < angle);
        if (v > 0.0f) {
            /* the turn as the same rotation on the w >= 0 side: the axis it turns about */
            float side = o.rotation[3] < 0.0f ? -1.0f : 1.0f;
            float dot = side * (o.rotation[0] * axis[0] + o.rotation[1] * axis[1] + o.rotation[2] * axis[2]) / v;
            TEST_ASSERT_TRUE_MESSAGE(dot > 0.999f, "the turn's axis flipped or drifted");
        }
        angle = left;
    }
    TEST_ASSERT_TRUE(ticks <= 25u && angle == 0.0f);
    /* Past the reach: cleared on the jump, and an offset the caller left past it, or not a number,
       is cleared on the next tick. */
    const float far[3] = {SYNC_OFFSET_SNAP_M + 0.5f, 0, 0};
    sync_offset_clear(&o);
    sync_offset_absorb(&o, a, q, far, q);
    SAME(0.0f, o.position[0]);
    o.position[0] = SYNC_OFFSET_SNAP_M * 1.01f;
    sync_offset_decay(&o, 1.0f / 60.0f);
    SAME(0.0f, o.position[0]);
    o.position[0] = NAN;
    sync_offset_decay(&o, 1.0f / 60.0f);
    SAME(0.0f, o.position[0]);
}

/* The line a relay ages by: the earliest arrival, not the late one. */
static void test_the_line_is_the_earliest_arrival(void) {
    sync_playback_init(&pb, 60, 100.0f);
    for (uint32_t local = 0; local < 200; local++) {
        uint32_t late = local % 3 == 0 ? 2u : 0u; /* a third of the packets two ticks late */
        sync_playback_arrival(&pb, 1, 500u + local, local + late);
    }
    uint32_t at = 0;
    TEST_ASSERT_TRUE(sync_playback_line_tick(&pb, 1, 650, &at));
    TEST_ASSERT_EQUAL_UINT32(150, at);
    TEST_ASSERT_FALSE(sync_playback_line_tick(&pb, 2, 650, &at));
}

/* The line tick of a sample half the circle from the line, or of a timeline with no sample yet, is
   unknown rather than a step past int32. */
static void test_a_line_tick_off_the_line_is_unknown(void) {
    sync_playback_init(&pb, 60, 100.0f);
    uint32_t at = 0;
    TEST_ASSERT_FALSE(sync_playback_line_tick(&pb, 1, 510, &at));
    sync_playback_arrival(&pb, 1, 500, 0);
    sync_playback_arrival(&pb, 1, 503, 1); /* the line runs 2 ticks above the first sample */
    TEST_ASSERT_TRUE(sync_playback_line_tick(&pb, 1, 510, &at));
    TEST_ASSERT_EQUAL_UINT32(8, at);
    TEST_ASSERT_FALSE(sync_playback_line_tick(&pb, 1, 500u + 0x80000000u, &at));
    TEST_ASSERT_FALSE(sync_playback_line_tick(&pb, 1, 500u + 0x80000001u, &at));
}

/* A stream that starts 600 ticks before the owner's 32-bit tick wraps plays on through the wrap:
   one arithmetic for time, relative to the timeline. */
static void test_time_runs_through_the_wrap(void) {
    sync_playback_init(&pb, 60, 100.0f);
    const uint32_t start = 0xFFFFFFFFu - 600u;
    double last = -1.0, total = 0.0;
    for (uint32_t local = 0; local < 1200; local++) {
        uint32_t sample = start + local;
        sync_playback_arrival(&pb, 0, sample, local);
        sync_record_t r = moving(4, local);
        sync_playback_file(&pb, 0, sample, &r);
        sync_playback_advance(&pb, local);
        double tick = 0.0;
        TEST_ASSERT_TRUE(sync_playback_tick(&pb, 4, &tick));
        TEST_ASSERT_TRUE_MESSAGE(tick >= 0.0 && tick < 4294967296.0, "the owner tick left the owner's 32-bit count");
        if (last >= 0.0) {
            double step = tick - last;
            step += step < -2147483648.0 ? 4294967296.0 : 0.0; /* the owner's count wrapped */
            TEST_ASSERT_TRUE_MESSAGE(step >= 0.0 && step <= 1.25 * 1.0 + 1e-6, "playback went back at the wrap");
            total += step;
        }
        last = tick;
        sync_play_t play;
        sync_playback_sample(&pb, 4, &play);
        TEST_ASSERT_TRUE(play.known && !play.frozen);
    }
    TEST_ASSERT_TRUE(total > 1150.0);
}

/* A seat that leaves keeps its bodies' snapshots (the host takes them back from there); one that
   joins forgets them. A snapshot exactly at playback time is still to play, not late. */
static void test_leave_keeps_and_a_sample_at_playback_is_taken(void) {
    sync_playback_init(&pb, 60, 100.0f);
    for (uint32_t local = 0; local < 50; local++) {
        deliver(1, local, local, 6);
        sync_playback_advance(&pb, local);
    }
    sync_playback_forget_seat(&pb, 1, true);
    TEST_ASSERT_TRUE(pb.bodies[6].has && pb.bodies[6].count > 0);
    sync_playback_forget_seat(&pb, 1, false);
    TEST_ASSERT_FALSE(pb.bodies[6].has);
    sync_playback_init(&pb, 60, 100.0f);
    set_playback(20.0);
    sync_record_t r = moving(6, 20);
    TEST_ASSERT_EQUAL(SYNC_FILE_TAKEN, sync_playback_file(&pb, 0, 20, &r));
}

/* A fast body that stopped dead between two snapshots is never drawn past where it stopped. */
static void test_hermite_stays_between_its_snapshots(void) {
    sync_playback_init(&pb, 60, 100.0f);
    sync_record_t a0 = moving(9, 0), a1 = moving(9, 0);
    a0.position[0] = 0.0f;
    a0.velocity[0] = 50.0f;
    a1.position[0] = 0.5f; /* the wall */
    a1.velocity[0] = 0.0f;
    file_at(9, 10, &a0);
    file_at(9, 12, &a1);
    for (double t = 10.0; t <= 12.0; t += 0.125) {
        set_playback(t);
        sync_play_t play;
        sync_playback_sample(&pb, 9, &play);
        TEST_ASSERT_TRUE_MESSAGE(play.position[0] >= 0.0f && play.position[0] <= 0.5f, "drawn past where the body stopped");
    }
}

static double owner_tick(uint16_t slot) {
    double tick = 0.0;
    TEST_ASSERT_TRUE(sync_playback_tick(&pb, slot, &tick));
    return tick;
}

/* A rebase moves the base and playback together: the owner tick goes on without a step. */
static void test_a_rebase_keeps_the_owner_tick(void) {
    sync_playback_init(&pb, 60, 100.0f);
    for (uint32_t l = 0; l < 60; l++) {
        deliver(0, 7000u + l, l, 2);
        sync_playback_advance(&pb, l);
    }
    sync_timeline_t *t = &pb.timelines[0];
    const double shift = (double)SYNC_REBASE_TICKS + 5.0;
    t->base -= (uint32_t)shift; /* the same times, counted from further back */
    t->playback += shift;
    t->offset += shift;
    t->latest += shift;
    double before = owner_tick(2);
    deliver(0, 7060u, 60, 2);
    sync_playback_advance(&pb, 60);
    TEST_ASSERT_EQUAL_UINT32(t->newest, t->base); /* it rebased */
    double step = owner_tick(2) - before;
    TEST_ASSERT_TRUE_MESSAGE(step >= 0.0 && step <= SYNC_PACE_FAST + 1e-6, "a rebase moved the owner tick");
}

/* forget_until drops the snapshot at its tick too; a copy waiting at its newest snapshot keeps
   that snapshot's motion for a dynamic hold. With every snapshot dropped it plays nothing, and
   reports no owner tick: its timeline's would name a picture it does not show. */
static void test_forget_until_and_a_waiting_copys_motion(void) {
    sync_playback_init(&pb, 60, 100.0f);
    for (uint32_t k = 10; k <= 14; k++) {
        sync_record_t r = moving(3, k);
        file_at(3, k, &r);
    }
    sync_playback_forget_until(&pb, 3, 12);
    TEST_ASSERT_EQUAL_UINT8(2, pb.bodies[3].count);
    TEST_ASSERT_EQUAL_UINT32(13, pb.bodies[3].snapshots[0].tick);
    set_playback(14.5);
    sync_play_t play;
    sync_playback_sample(&pb, 3, &play);
    TEST_ASSERT_FALSE(play.frozen);
    SAME(3.0f, play.velocity[0]);
    double tick;
    TEST_ASSERT_TRUE(sync_playback_tick(&pb, 3, &tick));
    sync_playback_forget_until(&pb, 3, 14);
    sync_playback_sample(&pb, 3, &play);
    TEST_ASSERT_FALSE(play.known);
    TEST_ASSERT_FALSE_MESSAGE(sync_playback_tick(&pb, 3, &tick), "a body with nothing to play reported its timeline's tick");
}

/* The locked axes' part of a turn, and only that. */
static void test_the_locked_turn(void) {
    const float now[4] = {0, 0, 0, 1};
    float half = 0.5f * 20.0f * 3.14159265f / 180.0f;
    const float about_z[4] = {0, 0, sinf(half), cosf(half)};
    float out[4];
    TEST_ASSERT_FALSE_MESSAGE(sync_drive_locked_turn(now, about_z, 1u, out), "a turn on a free axis was set");
    const float about_x[4] = {sinf(half), 0, 0, cosf(half)};
    TEST_ASSERT_TRUE(sync_drive_locked_turn(now, about_x, 1u, out));
    NEAR(1e-4f, about_x[0], out[0]);
    NEAR(1e-4f, 0.0f, out[2]);
    TEST_ASSERT_FALSE(sync_drive_locked_turn(now, about_x, 0u, out));
    float tiny = 0.5f * 0.3f * 3.14159265f / 180.0f;
    const float hair[4] = {sinf(tiny), 0, 0, cosf(tiny)};
    TEST_ASSERT_FALSE(sync_drive_locked_turn(now, hair, 1u, out));
}

/* Copy records carry no velocity, so the line between two gives it: a sender's two poses 60 m
   apart a tick apart would say 3600 m/s. The line plays at most max_speed, between the two and
   while waiting past the newest. */
static void test_a_copy_line_is_never_faster_than_max_speed(void) {
    sync_playback_init(&pb, 60, 100.0f);
    uint32_t known = 0;
    for (uint32_t local = 0; local < 40; local++) {
        if (local < 2) {
            sync_record_t r;
            memset(&r, 0, sizeof(r));
            r.slot = 3;
            r.position[0] = local == 0 ? -30.0f : 30.0f;
            r.rotation[3] = 1.0f;
            sync_playback_arrival(&pb, 1, 100u + local, local);
            sync_playback_file(&pb, 1, 100u + local, &r);
        }
        sync_playback_advance(&pb, local);
        sync_play_t play;
        sync_playback_sample(&pb, 3, &play);
        if (!play.known) {
            continue;
        }
        known++;
        float v = sqrtf(play.velocity[0] * play.velocity[0] + play.velocity[1] * play.velocity[1] + play.velocity[2] * play.velocity[2]);
        TEST_ASSERT_TRUE_MESSAGE(v <= 100.0f + 1e-3f, "a copy line played past max_speed");
    }
    TEST_ASSERT_TRUE(known > 0);
}

/* Two poses too far apart for a float to hold the line between them give no motion, never NaN;
   nor does a vector with a component off the numbers. */
static void test_a_line_off_the_numbers_is_no_motion(void) {
    sync_playback_init(&pb, 60, 100.0f);
    for (uint32_t local = 0; local < 40; local++) {
        if (local < 2) {
            sync_record_t r;
            memset(&r, 0, sizeof(r));
            r.slot = 4;
            r.position[0] = local == 0 ? -3e38f : 3e38f;
            r.rotation[3] = 1.0f;
            sync_playback_arrival(&pb, 1, 100u + local, local);
            sync_playback_file(&pb, 1, 100u + local, &r);
        }
        sync_playback_advance(&pb, local);
        sync_play_t play;
        sync_playback_sample(&pb, 4, &play);
        for (int i = 0; i < 3; i++) {
            TEST_ASSERT_TRUE_MESSAGE(isfinite(play.velocity[i]) && fabsf(play.velocity[i]) <= 100.0f, "a line off the numbers played as motion");
        }
    }
    const float off[3][3] = {{INFINITY, 1.0f, 0.0f}, {NAN, 0.0f, 0.0f}, {1e30f, -INFINITY, NAN}};
    for (int k = 0; k < 3; k++) {
        float v[3] = {off[k][0], off[k][1], off[k][2]};
        sync_limit3(v, 100.0f);
        TEST_ASSERT_TRUE(v[0] == 0.0f && v[1] == 0.0f && v[2] == 0.0f);
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_playback_time_is_monotone_and_bounded);
    RUN_TEST(test_the_clock_starts_a_delay_behind_and_after_a_rejoin);
    RUN_TEST(test_the_clock_table);
    RUN_TEST(test_an_underrun_lets_the_next_sample_set_the_offset);
    RUN_TEST(test_a_jump_then_quiet_plays_the_newest);
    RUN_TEST(test_freeze_and_jump);
    RUN_TEST(test_hermite_for_sim_linear_for_copy);
    RUN_TEST(test_a_still_owner_is_not_corrected_for_a_hair);
    RUN_TEST(test_rotation_takes_the_shorter_arc);
    RUN_TEST(test_a_rest_pose_is_exact);
    RUN_TEST(test_rare_groups_play_on_time_and_stay);
    RUN_TEST(test_a_full_buffer_thins_and_keeps_its_span);
    RUN_TEST(test_drive_limits);
    RUN_TEST(test_render_offset);
    RUN_TEST(test_offset_cap_holds);
    RUN_TEST(test_the_line_is_the_earliest_arrival);
    RUN_TEST(test_a_line_tick_off_the_line_is_unknown);
    RUN_TEST(test_time_runs_through_the_wrap);
    RUN_TEST(test_leave_keeps_and_a_sample_at_playback_is_taken);
    RUN_TEST(test_hermite_stays_between_its_snapshots);
    RUN_TEST(test_a_rebase_keeps_the_owner_tick);
    RUN_TEST(test_forget_until_and_a_waiting_copys_motion);
    RUN_TEST(test_the_locked_turn);
    RUN_TEST(test_a_copy_line_is_never_faster_than_max_speed);
    RUN_TEST(test_a_line_off_the_numbers_is_no_motion);
    return UNITY_END();
}
