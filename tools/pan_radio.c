/* Read local BR/EDR link telemetry for a single peer. No HCI writes. */
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <bluetooth/bluetooth.h>
#include <bluetooth/hci.h>
#include <bluetooth/hci_lib.h>

int main(int argc, char **argv)
{
    bdaddr_t peer;
    if (argc != 2 || str2ba(argv[1], &peer)) {
        fprintf(stderr, "usage: pan-radio PEER_ADDRESS\n");
        return 2;
    }
    int dev = hci_get_route(&peer);
    if (dev < 0) { perror("hci_get_route"); return 1; }
    int fd = hci_open_dev(dev);
    if (fd < 0) { perror("hci_open_dev"); return 1; }
    struct hci_conn_info_req *link = calloc(1, sizeof(*link) + sizeof(struct hci_conn_info));
    if (!link) return 1;
    link->type = ACL_LINK;
    bacpy(&link->bdaddr, &peer);
    if (ioctl(fd, HCIGETCONNINFO, link)) { perror("ACL"); return 1; }
    uint16_t handle = link->conn_info->handle, wire = htobs(handle);
    free(link);
    printf("hci%d handle=%u", dev, handle);
    const unsigned ops[] = {0x0c36, 0x1405, 0x1403, 0x1401};
    const char *names[] = {"slots", "rssi", "quality", "failed"};
    int errors = 0;
    for (unsigned i = 0; i < 4; ++i) {
        unsigned char result[5] = {0};
        int size = i == 0 || i == 3 ? 5 : 4;
        struct hci_request req = {.ogf = ops[i] >> 10, .ocf = ops[i] & 1023,
            .cparam = &wire, .clen = 2, .rparam = result, .rlen = sizeof result};
        printf(" %s=", names[i]);
        if (hci_send_req(fd, &req, 1200)) {
            perror(names[i]);
            printf("unavailable");
            errors++;
        } else if (req.rlen < 1 || result[0] || req.rlen != size ||
                   (result[1] | result[2] << 8) != handle) {
            printf("error(0x%02x,len=%d)", result[0], req.rlen);
            errors++;
        } else if (i == 1) printf("%d", (int8_t)result[3]);
        else printf("%u", result[3] | result[4] << 8);
    }
    puts("");
    hci_close_dev(fd);
    return errors != 0;
}
