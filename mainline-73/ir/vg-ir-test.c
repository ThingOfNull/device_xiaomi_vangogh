/*
 * vg-ir-test - minimal IR transmit test for the vangogh ir-spi/lirc path.
 *
 * Sends one (or more) NEC frames on /dev/lirc0 in LIRC_MODE_PULSE.  Each word
 * is a carrier-on (mark) or carrier-off (space) duration in microseconds, the
 * format ir-spi's tx_ir() expects.
 *
 * Reachable only through the same kernel path the Lineage AIDL IR service uses:
 *   open("/dev/lirc0") -> LIRC_SET_SEND_CARRIER -> write(pattern).
 *
 * usage: vg-ir-test [carrier_hz] [repeats]
 * exit:  0 ok, 1 open failed, 2 carrier ioctl failed, 3 write failed.
 */

#include <errno.h>
#include <fcntl.h>
#include <linux/lirc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define IR_DEV    "/dev/lirc0"
#define MAX_WORDS 128

/* NEC framing: 9 ms mark / 4.5 ms space, 560 us unit, 1690 us one-bit space. */
static size_t build_nec(uint32_t *f) {
    static const uint8_t bytes[4] = {0x00, 0xFF, 0x00, 0xFF}; /* addr, ~addr, cmd, ~cmd */
    size_t n = 0;

    f[n++] = 9000;
    f[n++] = 4500;

    for (size_t b = 0; b < sizeof(bytes); b++) {
        for (int bit = 7; bit >= 0; bit--) {
            f[n++] = 560;
            f[n++] = (bytes[b] >> bit) & 1 ? 1690 : 560;
        }
    }

    f[n++] = 560; /* trailing mark, pattern length stays odd */

    return n;
}

int main(int argc, char **argv) {
    uint32_t carrier = 38000;
    int repeats = 1;
    uint32_t frame[MAX_WORDS];
    size_t words;
    int fd;

    if (argc > 3) {
        fprintf(stderr, "usage: %s [carrier_hz] [repeats]\n", argv[0]);
        return 64;
    }
    if (argc > 1)
        carrier = strtoul(argv[1], NULL, 10);
    if (argc > 2)
        repeats = atoi(argv[2]);
    if (!carrier || repeats < 1) {
        fprintf(stderr, "invalid carrier or repeat count\n");
        return 64;
    }

    fd = open(IR_DEV, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "open %s: %s\n", IR_DEV, strerror(errno));
        return 1;
    }

    uint32_t mode = LIRC_MODE_PULSE;
    if (ioctl(fd, LIRC_SET_SEND_MODE, &mode) < 0)
        printf("LIRC_SET_SEND_MODE(PULSE): %s (continuing)\n", strerror(errno));

    if (ioctl(fd, LIRC_SET_SEND_CARRIER, &carrier) < 0) {
        fprintf(stderr, "LIRC_SET_SEND_CARRIER(%u): %s\n", carrier, strerror(errno));
        close(fd);
        return 2;
    }

    words = build_nec(frame);
    for (int i = 0; i < repeats; i++) {
        ssize_t w = write(fd, frame, words * sizeof(frame[0]));

        if (w < 0) {
            fprintf(stderr, "write: %s\n", strerror(errno));
            close(fd);
            return 3;
        }
        printf("write: %zd/%zu bytes\n", w, words * sizeof(frame[0]));
    }

    close(fd);
    printf("ir: carrier=%u Hz, %zu words/frame, %d frame(s)\n", carrier, words, repeats);
    return 0;
}
