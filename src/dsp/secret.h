/* The AllStarLink password as it is kept on disk.
 *
 * secrets/password.txt holds either what was typed on the settings page, as it
 * is, or the same password sealed: encrypted and authenticated with a key made
 * from this device's hardware numbers. Sealed, the file is of no use by itself;
 * it is not proof against someone who can run code on the device.
 *
 * Nothing here may be called from the audio callback. */
#ifndef MV_SECRET_H
#define MV_SECRET_H

#include <stddef.h>
#include <stdint.h>

#define MV_SECRET_MAX 256 /* bytes of password */
#define MV_SEALED_PREFIX "mvsealed1:"
/* prefix, then hex of: 16 bytes of nonce, length and padded password, 32 of tag */
#define MV_SEALED_LEN (10 + 2 * (16 + 2 + MV_SECRET_MAX + 32))
#define MV_SECRET_FILE_MAX (MV_SEALED_LEN + 8)

typedef enum {
    MV_SECRET_OK = 0,
    MV_SECRET_NONE,      /* nothing there */
    MV_SECRET_TOO_LONG,
    MV_SECRET_UNREADABLE /* sealed on another device, or damaged */
} mv_secret_status_t;

/* For tests: the files holding the two hardware numbers. NULL: the device's. */
void mv_secret_device_files(const char *serial, const char *card);

/* Seal a password into out. Returns 0 if this device has no hardware numbers to
 * make a key from, or the password is empty or too long. */
int mv_secret_seal(const char *password, size_t len, char out[MV_SEALED_LEN + 1]);

/* Whether the text of a password file is a sealed one. */
int mv_secret_is_sealed(const char *text, size_t len);

/* The password in the text of a password file, sealed or not. */
mv_secret_status_t mv_secret_open(const char *text, size_t len, char *password, size_t cap);

/* Exposed for the tests. */
void mv_sha256(const void *data, size_t len, uint8_t out[32]);
void mv_hmac_sha256(const void *key, size_t key_len, const void *data, size_t len,
                    uint8_t out[32]);

#endif
