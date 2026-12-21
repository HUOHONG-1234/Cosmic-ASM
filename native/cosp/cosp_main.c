#include "cosp.h"
#include <stdio.h>
int main(int argc, char **argv) {
    return cosp_main(argc - 1, argv + 1, "cosp");
}
