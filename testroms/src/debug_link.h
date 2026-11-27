#if !defined(DEBUG_LINK_H)
#define DEBUG_LINK_H 1

#include <stdbool.h>

// The PicoROM device address of the comms registers, the host's start_comms argument (and the
// simulator's debug_link.start comms_addr). It is the CPU word address: CPU ROM 3F000h-3F7FFh.
#define DEBUG_LINK_DEVICE_ADDR 0x1f800

bool debug_link_check_active(void);
bool debug_link_update(void);
void debug_link_status(char *str, int len);
int debug_link_read(void *buffer, int maxlen);
int debug_link_write(const void *data, int len);

#endif // DEBUG_LINK_H
