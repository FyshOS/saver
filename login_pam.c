//go:build unix && !openbsd

// The code in this file is from the excellent blog post https://www.gulshansingh.com/posts/how-to-write-a-display-manager/

#include <security/pam_appl.h>
#if defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__APPLE__)
#include <security/openpam.h>
#else
#include <security/pam_misc.h>
#endif

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pwd.h>
#include <paths.h>
#include <unistd.h>
#include <sys/types.h>
#include <grp.h>

#define SERVICE_NAME "display_manager"

#define err(name)                                   \
    do {                                            \
        fprintf(stderr, "%s: %s\n", name,           \
                pam_strerror(pam_handle, result));  \
        end(result);                                \
        return false;                               \
    } while (1);                                    \

static pam_handle_t *pam_handle;

static bool service_exists(const char *name) {
    static const char *dirs[] = { "/etc/pam.d", "/usr/lib/pam.d", NULL };
    char path[256];
    int i;

    for (i = 0; dirs[i] != NULL; i++) {
        snprintf(path, sizeof(path), "%s/%s", dirs[i], name);
        if (access(path, F_OK) == 0) {
            return true;
        }
    }
    return false;
}

// service_name picks the PAM service used for the password check. A dedicated
// SERVICE_NAME file always wins. Otherwise try system logins before falling
// back to "other".
static const char *service_name(void) {
    static const char *fallbacks[] = { "system-local-login", "system-auth", NULL };
    int i;

    if (service_exists(SERVICE_NAME)) {
        return SERVICE_NAME;
    }
    for (i = 0; fallbacks[i] != NULL; i++) {
        if (service_exists(fallbacks[i])) {
            return fallbacks[i];
        }
    }
    return SERVICE_NAME;
}

static void change_identity (struct passwd *pw) {
    if (initgroups(pw->pw_name, pw->pw_gid) == -1)
        _Exit(1);
    endgrent();
    if (setgid(pw->pw_gid) || setuid(pw->pw_uid))
        _Exit(1);
}


static int end(int last_result) {
    int result = pam_end(pam_handle, last_result);
    pam_handle = 0;
    return result;
}

static int conv(int num_msg, const struct pam_message **msg,
        struct pam_response **resp, void *appdata_ptr) {
    int i;

    *resp = calloc(num_msg, sizeof(struct pam_response));
    if (*resp == NULL) {
        return PAM_BUF_ERR;
    }

    int result = PAM_SUCCESS;
    for (i = 0; i < num_msg; i++) {
        char *username, *password;
        switch (msg[i]->msg_style) {
            case PAM_PROMPT_ECHO_ON:
                username = ((char **) appdata_ptr)[0];
                (*resp)[i].resp = strdup(username);
                break;
            case PAM_PROMPT_ECHO_OFF:
                password = ((char **) appdata_ptr)[1];
                (*resp)[i].resp = strdup(password);
                break;
            case PAM_ERROR_MSG:
                fprintf(stderr, "%s\n", msg[i]->msg);
                result = PAM_CONV_ERR;
                break;
            case PAM_TEXT_INFO:
                printf("%s\n", msg[i]->msg);
                break;
        }
        if (result != PAM_SUCCESS) {
            break;
        }
    }

    if (result != PAM_SUCCESS) {
        free(*resp);
        *resp = 0;
    }

    return result;
}

#define FPRINT_SERVICE_NAME "display_manager-fingerprint"

// fconv is a conversation function for fingerprint authentication. pam_fprintd
// only emits informational messages ("Swipe your finger...") and needs no input
// from us, so we accept every message and return empty responses.
static int fconv(int num_msg, const struct pam_message **msg,
        struct pam_response **resp, void *appdata_ptr) {
    (void)msg;
    (void)appdata_ptr;
    *resp = calloc(num_msg, sizeof(struct pam_response));
    if (*resp == NULL) {
        return PAM_BUF_ERR;
    }
    return PAM_SUCCESS;
}

// canUnlockFingerprint blocks on a single fingerprint verification via the
// display_manager-fingerprint PAM service (pam_fprintd) and returns true on a
// matching finger. It uses a private pam handle so it can run concurrently with
// canUnlock's password check, and fails fast (returns false) when fingerprint
// login is not configured.
bool canUnlockFingerprint(const char *username) {
    struct pam_conv pam_conv = { fconv, NULL };
    pam_handle_t *handle = NULL;

    int result = pam_start(FPRINT_SERVICE_NAME, username, &pam_conv, &handle);
    if (result != PAM_SUCCESS) {
        if (handle != NULL) {
            pam_end(handle, result);
        }
        return false;
    }

    result = pam_authenticate(handle, 0);

    // Log distinct failure reasons.
    static int last_logged = PAM_SUCCESS;
    if (result != PAM_SUCCESS && result != last_logged) {
        fprintf(stderr, "fingerprint: pam_authenticate: %s (%d)\n",
                pam_strerror(handle, result), result);
    }
    last_logged = result;

    pam_end(handle, result);
    return result == PAM_SUCCESS;
}

bool canUnlock(const char *username, const char *password) {
    const char *data[2] = {username, password};
    struct pam_conv pam_conv = {
        conv, data
    };

    int result = pam_start(service_name(), username, &pam_conv, &pam_handle);
    if (result != PAM_SUCCESS) {
        err("pam_start");
    }

    result = pam_authenticate(pam_handle, 0);
    if (result != PAM_SUCCESS) {
        err("pam_authenticate");
        return false;
    }

    end(result);
    return true;
}
