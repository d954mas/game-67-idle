#include <stdio.h>
#include <stdlib.h>

#include "features/coop_net/coop_capture_report.h"

/* coop_capture_report <capture.nlcp> [window_s]: 0 when read, 2 when the file is not a capture,
   1 when the read was cut short or records were refused. */
int main(int argc, char **argv) {
    if (argc < 2 || argc > 3) {
        (void)fprintf(stderr, "usage: coop_capture_report <capture.nlcp> [window_s]\n");
        return 2;
    }
    double window_s = argc == 3 ? strtod(argv[2], NULL) : 1.0;
    static coop_capture_report_t report;
    if (!coop_capture_report_read(argv[1], window_s, &report)) {
        (void)fprintf(stderr, "coop_capture_report: %s is not a readable capture\n", argv[1]);
        return 2;
    }
    static char text[8192];
    coop_capture_report_format(text, sizeof(text), &report);
    (void)fputs(text, stdout);
    return report.cut || report.refused > 0 ? 1 : 0;
}
