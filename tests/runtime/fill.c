/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

int main(void)
{
    unsigned long storage[18];
    unsigned char *bytes = (unsigned char *)storage;
    void *(*volatile fill)(void *, int, size_t) = memset;

    for (unsigned offset = 0; offset < 4; ++offset) {
        for (unsigned count = 0; count <= 64; ++count) {
            fill(bytes, 0x5a, sizeof(storage));
            if (fill(bytes + offset, 0xa5, count) != bytes + offset)
                return 20;

            for (unsigned i = 0; i < sizeof(storage); ++i) {
                unsigned expected = i >= offset && i < offset + count ? 0xa5 : 0x5a;
                if (bytes[i] != expected) {
                    printf("memset offset %u length %u failed at byte %u\n", offset, count, i);
                    return 20;
                }
            }
        }
    }

    puts("PASS: resident memset, 260 aligned and unaligned fills");
    return 0;
}
