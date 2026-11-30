/* The capture reader (net_link_capture_reader_next): a capture holds another machine's traffic
   and comes as a file like any other, so it is read as untrusted bytes. The input is the whole
   file. Every record read is written again by the capture writer, and the copy reads back to
   the same records, read side by side with the input again: every field and payload byte, and
   the time exactly below 1e9 s (1e15 us, under 2^50, where the double the reader hands out and
   the writer's rounding give back the same microsecond); past it within 2^-50 of itself. */

#include "features/net_link/net_link_capture.h"
#include "fuzz_common.h"
#include "net_link_capture_internal.h"

#include <unistd.h>

static char input_path[512], copy_path[512];

static void write_file(const char *path, const uint8_t *data, size_t size) {
    FILE *file = fopen(path, "wb");
    FUZZ_CHECK(file);
    FUZZ_CHECK(size == 0 || fwrite(data, 1, size, file) == size);
    FUZZ_CHECK(fclose(file) == 0);
}

static void write_seeds(void) {
    char path[1024];
    for (uint32_t seed = 0; seed < 6; seed++) {
        snprintf(path, sizeof(path), "%s/capture-%03u", fuzz_seed_dir(), (unsigned)seed);
        net_link_capture_t *capture = net_link_capture_open(path, seed % 2 ? NET_LINK_CAPTURE_PAYLOAD : 0u);
        FUZZ_CHECK(capture);
        uint8_t payload[48];
        for (uint32_t i = 0; i < 1 + seed * 2; i++) {
            for (uint32_t k = 0; k < sizeof(payload); k++) {
                payload[k] = (uint8_t)(i * 7 + k);
            }
            net_link_capture_set_time(capture, (seed == 5 ? 4e9 : 15e-6) + i * 0.016667);
            net_link_capture_record(capture, (uint8_t)seed, (net_link_capture_direction_t)(i & 1u), 100 + i, (uint8_t)(i % 3), (i & 2u) != 0, payload,
                                    1 + i * 5 % sizeof(payload));
        }
        FUZZ_CHECK(net_link_capture_ok(capture));
        net_link_capture_close(capture);
    }
}

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
    if (fuzz_seed_dir()) {
        write_seeds();
        exit(0);
    }
    /* Files of this process only, on a memory file system where there is one. */
    const char *dir = getenv("FUZZ_WORK_DIR");
    if (!dir || !dir[0]) {
        dir = access("/dev/shm", W_OK) == 0 ? "/dev/shm" : ".";
    }
    snprintf(input_path, sizeof(input_path), "%s/net_link_capture_fuzz_%d.in", dir, (int)getpid());
    snprintf(copy_path, sizeof(copy_path), "%s/net_link_capture_fuzz_%d.copy", dir, (int)getpid());
    return 0;
}

static void same_record(const net_link_capture_record_t *a, const net_link_capture_record_t *b) {
    FUZZ_CHECK(a->identity == b->identity && a->size == b->size && a->tag == b->tag);
    FUZZ_CHECK(a->direction == b->direction && a->lane == b->lane && a->reliable == b->reliable);
    FUZZ_CHECK((a->payload == NULL) == (b->payload == NULL));
    FUZZ_CHECK(!a->payload || memcmp(a->payload, b->payload, a->size) == 0);
    if (a->time_s < 1e9) {
        FUZZ_CHECK(a->time_s == b->time_s);
    } else {
        FUZZ_CHECK(fabs(a->time_s - b->time_s) <= a->time_s * 0x1p-50);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    write_file(input_path, data, size);
    net_link_capture_reader_t *reader = net_link_capture_reader_open(input_path);
    if (!reader) {
        return 0;
    }
    uint32_t flags = size >= 8 ? (uint32_t)(data[6] | (data[7] << 8)) : 0u;
    net_link_capture_t *copy = net_link_capture_open(copy_path, flags);
    FUZZ_CHECK(copy);
    net_link_capture_record_t record;
    uint32_t count = 0;
    double last_time = 0.0;
    while (net_link_capture_reader_next(reader, &record)) {
        FUZZ_CHECK(record.size > 0 && record.direction <= NET_LINK_CAPTURE_IN && record.lane < NET_LINK_LANES_MAX);
        FUZZ_CHECK(record.time_s >= last_time);
        FUZZ_CHECK((record.payload != NULL) == ((flags & NET_LINK_CAPTURE_PAYLOAD) != 0));
        last_time = record.time_s;
        net_link_capture_set_time(copy, record.time_s);
        net_link_capture_record(copy, record.tag, (net_link_capture_direction_t)record.direction, record.identity, record.lane, record.reliable,
                                record.payload, record.size);
        count++;
    }
    net_link_capture_reader_close(reader);
    FUZZ_CHECK(net_link_capture_ok(copy));
    net_link_capture_close(copy);
    net_link_capture_reader_t *again = net_link_capture_reader_open(input_path);
    net_link_capture_reader_t *back = net_link_capture_reader_open(copy_path);
    FUZZ_CHECK(again && back);
    net_link_capture_record_t original;
    for (uint32_t i = 0; i < count; i++) {
        FUZZ_CHECK(net_link_capture_reader_next(again, &original));
        FUZZ_CHECK(net_link_capture_reader_next(back, &record));
        same_record(&original, &record);
    }
    FUZZ_CHECK(!net_link_capture_reader_next(back, &record) && !net_link_capture_reader_failed(back));
    net_link_capture_reader_close(again);
    net_link_capture_reader_close(back);
    return 0;
}
