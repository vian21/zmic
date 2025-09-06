#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lib.h"

static void usage(const char* prog) {
    printf("Usage: %s\n", prog);
    printf("  Default: bridge selected ALSA capture device into JACK playback.\n");
    printf("  -h, --help     Show this help.\n");
}

int main(int argc, char** argv) {
    // 1. Parse args
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            usage(argv[0]);
            return 1;
        }
    }

    // 2. Enumerate devices
    CaptureDevice* list = NULL;
    int count = enumerate_capture_devices(&list);
    if (count < 0)
        return 1;
    if (count == 0) {
        printf("No capture devices found.\n");
        return 0;
    }

    printf("Available capture devices:\n");
    for (int i = 0; i < count; ++i) {
        printf("%d) Card %d, Device %d: %s (%s)%s\n",
               i + 1,
               list[i].card,
               list[i].device,
               list[i].name,
               list[i].card_name,
               list[i].subdevices > 1 ? " (multi-sub)" : "");
    }
    printf("\nSelect a device by index (1-%d): ", count);
    fflush(stdout);

    int idx = 0;
    if (scanf("%d", &idx) != 1 || idx < 1 || idx > count) {
        fprintf(stderr, "Invalid selection.\n");
        free(list);
        return 1;
    }
    int card = list[idx - 1].card;
    int device = list[idx - 1].device;
    free(list);

    return bridge_to_jack(card, device) < 0 ? 1 : 0;
}
