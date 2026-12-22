#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../include/telemetry_busmessage_sender.h"

/* Usage: event_sender <s|f|d> <marker> <value> [component] */
int main(int argc, char *argv[])
{
    if (argc < 4)
    {
        fprintf(stderr, "usage: %s <s|f|d> <marker> <value> [component]\n", argv[0]);
        return 2;
    }
    t2_init(argc > 4 ? argv[4] : "event_sender");
    if (strcmp(argv[1], "f") == 0)
    {
        t2_event_f(argv[2], atof(argv[3]));
    }
    else if (strcmp(argv[1], "d") == 0)
    {
        t2_event_d(argv[2], atoi(argv[3]));
    }
    else
    {
        t2_event_s(argv[2], argv[3]);
    }
    t2_uninit();
    return 0;
}
