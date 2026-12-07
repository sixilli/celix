#include "core/num.h"

#include "test.h"

void test_num(void) {
    CHECK(num_min(3, 5) == 3 && num_min(-2, -7) == -7 && num_min(4, 4) == 4);
    CHECK(num_max(3, 5) == 5 && num_max(-2, -7) == -2);
    CHECK(num_clamp(5, 0, 10) == 5 && num_clamp(-1, 0, 10) == 0 && num_clamp(11, 0, 10) == 10);
    CHECK(num_clamp(0, 0, 0) == 0 && num_clamp(1000000000, 0, 10) == 10);
}
