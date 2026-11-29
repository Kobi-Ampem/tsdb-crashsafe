#include <string.h>

#include "crc32c.h"
#include "test.h"

int main(void) {
    /* Check value from the CRC catalogue, and the test vectors in RFC 3720 appendix B.4. */
    CHECK(crc32c(0, "123456789", 9) == 0xE3069283u);
    CHECK(crc32c(0, "", 0) == 0);

    unsigned char buf[32];
    memset(buf, 0, sizeof buf);
    CHECK(crc32c(0, buf, sizeof buf) == 0x8A9136AAu);
    memset(buf, 0xFF, sizeof buf);
    CHECK(crc32c(0, buf, sizeof buf) == 0x62A8AB43u);
    for (int i = 0; i < 32; i++) buf[i] = (unsigned char)i;
    CHECK(crc32c(0, buf, sizeof buf) == 0x46DD794Eu);
    for (int i = 0; i < 32; i++) buf[i] = (unsigned char)(31 - i);
    CHECK(crc32c(0, buf, sizeof buf) == 0x113FDB5Cu);

    /* Incremental use gives the same answer. */
    uint32_t whole = crc32c(0, "hello, power cut", 16);
    uint32_t parts = crc32c(crc32c(0, "hello, ", 7), "power cut", 9);
    CHECK(whole == parts);

    /* A single flipped bit changes it. */
    buf[5] ^= 0x10;
    CHECK(crc32c(0, buf, sizeof buf) != 0x113FDB5Cu);
    return DONE();
}
