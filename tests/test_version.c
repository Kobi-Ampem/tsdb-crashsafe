#include <string.h>

#include "test.h"
#include "tsdb.h"

int main(void) {
    CHECK(strcmp(tsdb_version(), "0.1.0") == 0);
    return DONE();
}
