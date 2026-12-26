// Host harness: run the Epson driver's test_page into a file, for comparison
// with epson_escpr_test.py's job (the stream proven on the real L3151).
#include <stdio.h>
#include <stdlib.h>

#include "printer_driver.h"

extern const printer_driver_t epson_l3150_driver;

static int wr(void *ctx, const uint8_t *data, size_t len)
{
    return fwrite(data, 1, len, (FILE *)ctx) == len ? 0 : -1;
}

static int sy(void *ctx, const char *what)
{
    (void)ctx;
    (void)what;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s out.bin\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(argv[1], "wb");
    if (!f) {
        perror("fopen");
        return 2;
    }
    printer_io_t io = {.write = wr, .sync = sy, .ctx = f};
    int rc = epson_l3150_driver.test_page(&epson_l3150_driver, &io, 360, "L3151");
    fclose(f);
    if (rc != 0) {
        fprintf(stderr, "test_page failed: %d\n", rc);
        return 1;
    }
    printf("ok: %s\n", argv[1]);
    return 0;
}
