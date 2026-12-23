/*
 * users.h: the accounts in /etc/passwd, /etc/shadow and /etc/group.
 *
 * Passwords are kept only as SHA-512 crypt hashes ($6$, a random salt) in
 * /etc/shadow, readable by root alone.  A password given here is hashed
 * and the plain text wiped; it is never written or logged anywhere.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SETTINGS_USERS_H
#define DITTO_SETTINGS_USERS_H

#include <stdbool.h>
#include <stddef.h>

struct account {
    char name[33];
    char full[96];              /* the GECOS field */
    char home[256];
    char shell[128];
    int uid, gid;
    bool has_password;          /* a hash in /etc/shadow */
    bool locked;                /* "!" or "*": no logging in with a password */
    bool admin;                 /* uid 0, or in the wheel group */
};

/* The accounts people log in as (uid 0 and 1000 and up), in uid order. */
int users_list(struct account *out, int max);
bool users_get(const char *name, struct account *out);
bool users_valid_name(const char *name);

/* Each false with a reason in err (Korean). */
bool users_add(const char *name, const char *full, const char *shell, char *err, size_t errlen);
bool users_rename(const char *old, const char *name, char *err, size_t errlen);
bool users_delete(const char *name, bool remove_home, char *err, size_t errlen);
/* pw NULL or "" takes the password away (no password needed). */
bool users_set_password(const char *name, const char *pw, char *err, size_t errlen);
bool users_check_password(const char *name, const char *pw);
bool users_set_shell(const char *name, const char *shell, char *err, size_t errlen);
bool users_set_full(const char *name, const char *full, char *err, size_t errlen);

/* Administrators: root and the wheel group, who may change the machine's
 * settings through the `settings` command (it runs as root for them). */
bool users_is_admin(const char *name);
bool users_set_admin(const char *name, bool admin, char *err, size_t errlen);

/* The shells in /etc/shells (that are there, when only_installed). */
int users_shells(char (*out)[128], int max, bool only_installed);

#endif
