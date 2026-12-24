#include "calibration.h"

int main(int argc, char **argv) {
    const nc_shot shot = {.version=1, .width=640, .height=360, .fps=30, .sample_rate=48000,
                          .count=48, .cut_in=6, .cut_out=42, .marker=24};
    return nc_calibrate(shot,argc,argv);
}
