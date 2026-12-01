#include <math.h>
#include <string.h>

#include "features/body_sync/body_sync_table.h"
#include "unity.h"

/* A late joiner's table is the host's bytes: the check takes a whole honest one, refuses any field
   out of place, and bytes flipped at random are refused or taken, never a crash; a table it takes
   reads back as the same bytes and holds every rule. */

void setUp(void) {}
void tearDown(void) {}

enum { SEATS = 3, SLOTS = 64, BASE = 8, TEMPLATES = 2, COUNT = 12 };

static body_sync_id_t scene_id(void *context, uint32_t slot) {
    (void)context;
    return slot < 6 ? body_sync_id_make(slot, 1) : BODY_SYNC_ID_NONE; /* slots 6 and 7: static */
}

static const body_sync_table_limits_t LIMITS = {
    .seats = SEATS,
    .bounds_min = {-10.0f, -1.0f, -10.0f},
    .bounds_max = {10.0f, 5.0f, 10.0f},
    .max_speed = 30.0f,
    .max_spin = 40.0f,
    .slots = SLOTS,
    .spawn_base = BASE,
    .template_count = TEMPLATES,
    .scene_id = scene_id,
};

static body_sync_table_entry_t entries[COUNT];
static uint8_t table[BODY_SYNC_TABLE_HEADER_BYTES + COUNT * BODY_SYNC_TABLE_ENTRY_BYTES];
static uint8_t bad[sizeof(table)];

/* Six scene bodies, six spawns; body 1 held by body 0 (a character), body 7 in flight. */
static uint32_t honest(void) {
    for (uint32_t i = 0; i < COUNT; i++) {
        body_sync_table_entry_t *e = &entries[i];
        memset(e, 0, sizeof(*e));
        uint32_t slot = i < 6 ? i : BASE + 3u * i;
        e->id = body_sync_id_make(slot, 1);
        e->seat = (uint8_t)(i % SEATS);
        e->number = (uint16_t)(7u * i);
        e->flags = (uint8_t)(i & 0x0Fu);
        e->base_kinematic = i == 5;
        e->source = i < 6 ? (uint8_t)BODY_SYNC_TABLE_SCENE : (uint8_t)(i % TEMPLATES);
        e->position[0] = -2.0f + 0.5f * (float)i;
        e->position[1] = 0.5f;
        e->rotation[1] = sinf(0.1f * (float)i);
        e->rotation[3] = cosf(0.1f * (float)i);
        e->velocity[2] = (float)i;
        e->angular[0] = -(float)i;
    }
    entries[1].hold = BODY_SYNC_HOLD_UNTIL_RELEASE;
    entries[1].holder = entries[0].id;
    entries[7].hold = BODY_SYNC_HOLD_UNTIL_SETTLED;
    uint32_t size = body_sync_table_encode(entries, COUNT, table, sizeof(table));
    TEST_ASSERT_EQUAL_UINT32(sizeof(table), size);
    return size;
}

static bool check(const uint8_t *data, uint32_t size) {
    uint32_t count = 0;
    char why[96];
    return body_sync_table_check(data, size, &LIMITS, &count, why, sizeof(why));
}

static void test_an_honest_table_reads_back(void) {
    uint32_t size = honest();
    uint32_t count = 0;
    char why[96] = "";
    TEST_ASSERT_TRUE_MESSAGE(body_sync_table_check(table, size, &LIMITS, &count, why, sizeof(why)), why);
    TEST_ASSERT_EQUAL_UINT32(COUNT, count);
    for (uint32_t i = 0; i < COUNT; i++) {
        body_sync_table_entry_t e;
        memset(&e, 0, sizeof(e)); /* the padding too, for the comparison */
        body_sync_table_entry(table, i, &e);
        TEST_ASSERT_EQUAL_MEMORY(&entries[i], &e, sizeof(e));
    }
    TEST_ASSERT_EQUAL_UINT32(0, body_sync_table_encode(entries, COUNT, bad, size - 1));
}

static void test_each_field_out_of_place_is_refused(void) {
    uint32_t size = honest();
    const uint32_t e = BODY_SYNC_TABLE_HEADER_BYTES + 2u * BODY_SYNC_TABLE_ENTRY_BYTES, f = e + 15;
    struct {
        uint32_t at;
        uint8_t value;
        const char *what;
    } cases[] = {
        {0, 1, "version"},
        {1, 0xFF, "count past the size"},
        {e + 0, SLOTS, "slot past the world"},
        {e + 2, 0, "generation 0"},
        {e + 0, 1, "a body named twice"},
        {e + 0, 6, "a scene body the joiner lacks"},
        {e + 4, SEATS, "seat past the session's"},
        {e + 7, 3, "hold past until rest"},
        {e + 8, 2, "holder of generation 0"},
        {e + 12, 0x10, "flags past the flag bits"},
        {e + 13, 2, "motion bits past the base"},
        {e + 14, 0, "a scene body as a spawn below the spawned slots"},
        {f + 3, 0x7F, "position past the bounds"},
        {f + 3, 0xFF, "position not a number"},
        {f + 15, 0x40, "rotation not a unit"},
        {f + 35, 0x7F, "speed past the limit"},
        {f + 47, 0x7F, "spin past the limit"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        memcpy(bad, table, size);
        bad[cases[i].at] = cases[i].value;
        TEST_ASSERT_FALSE_MESSAGE(check(bad, size), cases[i].what);
    }
    memcpy(bad, table, size);
    memcpy(bad + e + 8, bad + e, 4);
    TEST_ASSERT_FALSE_MESSAGE(check(bad, size), "a holder: the body itself");
    memcpy(bad, table, size);
    bad[e + 8] = 40;
    bad[e + 10] = 1;
    TEST_ASSERT_FALSE_MESSAGE(check(bad, size), "a holder the table does not name");
    const uint32_t spawn = BODY_SYNC_TABLE_HEADER_BYTES + 7u * BODY_SYNC_TABLE_ENTRY_BYTES;
    memcpy(bad, table, size);
    bad[spawn + 14] = TEMPLATES;
    TEST_ASSERT_FALSE_MESSAGE(check(bad, size), "a template past the count");
    memcpy(bad, table, size);
    bad[spawn + 0] = BASE - 1; /* a spawn below the spawned slots */
    TEST_ASSERT_FALSE(check(bad, size));
    TEST_ASSERT_FALSE(check(table, size - 1));
    TEST_ASSERT_FALSE(check(table, 2));
    TEST_ASSERT_FALSE(check(NULL, 0));
    body_sync_table_limits_t wide = LIMITS;
    wide.slots = BODY_SYNC_BODIES_MAX + 1u;
    TEST_ASSERT_FALSE(body_sync_table_check(table, size, &wide, NULL, NULL, 0));
}

/* Random bit flips: refused or taken; a table taken holds every rule and encodes back to itself. */
static void test_bit_flips_are_refused_or_taken_whole(void) {
    uint32_t size = honest();
    uint32_t seed = 977u, taken = 0;
    for (int round = 0; round < 20000; round++) {
        memcpy(bad, table, size);
        int flips = 1 + round % 4;
        for (int k = 0; k < flips; k++) {
            seed = seed * 1664525u + 1013904223u;
            bad[(seed >> 8) % size] ^= (uint8_t)(1u << ((seed >> 4) & 7u));
        }
        uint32_t count = 0;
        if (!body_sync_table_check(bad, size, &LIMITS, &count, NULL, 0)) {
            continue;
        }
        taken++;
        TEST_ASSERT_EQUAL_UINT32(COUNT, count);
        static body_sync_table_entry_t back[COUNT];
        for (uint32_t i = 0; i < count; i++) {
            body_sync_table_entry(bad, i, &back[i]);
            TEST_ASSERT_TRUE(back[i].seat < SEATS && back[i].hold <= BODY_SYNC_HOLD_UNTIL_REST && body_sync_id_slot(back[i].id) < SLOTS);
            for (int a = 0; a < 3; a++) {
                TEST_ASSERT_TRUE(back[i].position[a] >= LIMITS.bounds_min[a] && back[i].position[a] <= LIMITS.bounds_max[a]);
            }
        }
        static uint8_t again[sizeof(table)];
        TEST_ASSERT_EQUAL_UINT32(size, body_sync_table_encode(back, count, again, sizeof(again)));
        TEST_ASSERT_EQUAL_MEMORY(bad, again, size);
    }
    /* Flips that land on float bits inside their limits are taken: the run saw both verdicts. */
    TEST_ASSERT_TRUE(taken > 0 && taken < 20000);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_an_honest_table_reads_back);
    RUN_TEST(test_each_field_out_of_place_is_refused);
    RUN_TEST(test_bit_flips_are_refused_or_taken_whole);
    return UNITY_END();
}
