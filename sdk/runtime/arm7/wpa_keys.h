// Which keys the Wi-Fi card gets from the router's messages. nix/dswifi.nix copies this beside DSWifi's
// wmi.twl.c, and tests/keys tries it on a computer.
//
// A card numbers the packets it sends under a key, and starts again when it is given the key again, also when it
// is the same one. A router refuses numbers it has seen, so all that the console sends would be lost until they
// pass the old ones, or until the router lets it go. So a key goes in once: the console's own only by the third
// message of the handshake, never by a message that changes the network's group key, and not when the router
// repeats either because our answer was lost. wpa_supplicant does the same since 2017, and Linux's driver for this
// card, ath6kl, puts in one key at a time, as it is told.
#pragma once
#include <stdbool.h>
#include <string.h>

enum { WPA_MESSAGE_3 = 0x13CA, WPA_GROUP_MESSAGE = 0x1382 }; // the kind of a message, as it comes
enum { WPA_PUT_OWN = 1, WPA_PUT_GROUP = 2 };

typedef struct {
    bool own_in, group_in;
    unsigned char own[16], group[32], group_at;
} WpaKeys;

// The card forgets its keys with each connection, and so must this.
static inline void wpa_keys_forget(WpaKeys *k) { memset(k, 0, sizeof(*k)); }

// What to put in the card, given the keys that came of a message: the group's is NULL when the message had none
// that could be read. The place of a group key is 0 to 3, and the bit above says something else.
static inline int wpa_keys_take(WpaKeys *k, unsigned message, const unsigned char own[16], const unsigned char *group, unsigned at) {
    int put = 0;
    if (message == WPA_MESSAGE_3 && !(k->own_in && !memcmp(k->own, own, sizeof(k->own)))) {
        memcpy(k->own, own, sizeof(k->own));
        k->own_in = true;
        put |= WPA_PUT_OWN;
    }
    at &= 3;
    if (group && !(k->group_in && k->group_at == at && !memcmp(k->group, group, sizeof(k->group)))) {
        memcpy(k->group, group, sizeof(k->group));
        k->group_at = at;
        k->group_in = true;
        put |= WPA_PUT_GROUP;
    }
    return put;
}
