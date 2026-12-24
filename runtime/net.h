// Between net.c and tls.c.
#pragma once
#include "runtime.h"

typedef struct Tls Tls;

// What receiving gives when it is not a number of bytes.
enum { LINK_EMPTY = 0, LINK_ENDED = -1, LINK_CUT = -2 };

extern const char *problem; // why the last call failed, for the player or the developer
bool ready_to(int fd, short what, int ms);

Tls *tls_open(int fd, const char *host); // NULL when refused, with the reason in problem
bool tls_send(Tls *t, const u8 *data, u32 len);
int tls_receive(Tls *t, u8 *out, u32 room);
void tls_close(Tls *t);
