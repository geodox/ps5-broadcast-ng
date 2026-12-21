#include "vault.h"
#include "libressl_dyn.h"

#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

int sceKernelGetOpenPsId(uint8_t out[16]) __attribute__((weak));

static const uint8_t VAULT_MAGIC[8] = { 'B','N','G','V','0','0','0','1' };

struct vault_file_hdr {
    uint8_t  magic[8];
    uint8_t  salt[16];
    uint8_t  iv[12];
    uint32_t ct_len;
    uint8_t  tag[16];
};

static void get_console_id(uint8_t out[16]) {
    memset(out, 0, 16);
    if (sceKernelGetOpenPsId && sceKernelGetOpenPsId(out) == 0) {
        int nz = 0;
        for (int i = 0; i < 16; i++) nz |= out[i];
        if (nz) return;
    }
    char uuid[64] = {0};
    size_t sz = sizeof(uuid);
    if (sysctlbyname("kern.hostuuid", uuid, &sz, NULL, 0) == 0 && sz > 0) {
        uint8_t h[32];
        g_ssl.SHA256((const uint8_t *)uuid, sz, h);
        memcpy(out, h, 16);
    }
}

static void derive_key(const uint8_t salt[16], uint8_t key[32]) {
    uint8_t psid[16];
    get_console_id(psid);
    const char *domain = "ps5-broadcast-ng-vault-v1";
    uint8_t material[64];
    size_t dlen = strlen(domain);
    memcpy(material, domain, dlen);
    memcpy(material + dlen, psid, 16);
    memcpy(material + dlen + 16, salt, 16);
    g_ssl.SHA256(material, dlen + 32, key);
    memset(material, 0, sizeof(material));
    memset(psid, 0, sizeof(psid));
}

void vault_zero(bng_vault_keys_t *keys) {
    volatile uint8_t *p = (volatile uint8_t *)keys;
    for (size_t i = 0; i < sizeof(*keys); i++) p[i] = 0;
}

int vault_save(const bng_vault_keys_t *keys) {
    if (!g_ssl.loaded && libressl_init() != 0) return -1;
    mkdir(BNG_VAULT_DIR, 0700);
    chmod(BNG_VAULT_DIR, 0700);

    struct vault_file_hdr hdr;
    memset(&hdr, 0, sizeof(hdr));
    memcpy(hdr.magic, VAULT_MAGIC, 8);
    if (g_ssl.RAND_bytes(hdr.salt, sizeof(hdr.salt)) != 1) return -1;
    if (g_ssl.RAND_bytes(hdr.iv, sizeof(hdr.iv)) != 1) return -1;

    uint8_t key[32];
    derive_key(hdr.salt, key);

    uint8_t ct[sizeof(*keys) + 32];
    int outl1 = 0, outl2 = 0;
    void *ctx = g_ssl.EVP_CIPHER_CTX_new();
    if (!ctx) { memset(key, 0, sizeof(key)); return -1; }

    int ok = 0;
    if (g_ssl.EVP_EncryptInit_ex(ctx, g_ssl.EVP_aes_256_gcm(), NULL, NULL, NULL) == 1 &&
        g_ssl.EVP_CIPHER_CTX_ctrl(ctx, LSSL_EVP_CTRL_GCM_SET_IVLEN, sizeof(hdr.iv), NULL) == 1 &&
        g_ssl.EVP_EncryptInit_ex(ctx, NULL, NULL, key, hdr.iv) == 1 &&
        g_ssl.EVP_EncryptUpdate(ctx, ct, &outl1, (const uint8_t *)keys, (int)sizeof(*keys)) == 1 &&
        g_ssl.EVP_EncryptFinal_ex(ctx, ct + outl1, &outl2) == 1 &&
        g_ssl.EVP_CIPHER_CTX_ctrl(ctx, LSSL_EVP_CTRL_GCM_GET_TAG, sizeof(hdr.tag), hdr.tag) == 1) {
        hdr.ct_len = (uint32_t)(outl1 + outl2);
        ok = 1;
    }
    g_ssl.EVP_CIPHER_CTX_free(ctx);
    memset(key, 0, sizeof(key));
    if (!ok) return -1;

    int fd = open(BNG_VAULT_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    ssize_t w1 = write(fd, &hdr, sizeof(hdr));
    ssize_t w2 = write(fd, ct, hdr.ct_len);
    close(fd);
    chmod(BNG_VAULT_PATH, 0600);
    return (w1 == (ssize_t)sizeof(hdr) && w2 == (ssize_t)hdr.ct_len) ? 0 : -1;
}

int vault_load(bng_vault_keys_t *out) {
    if (!g_ssl.loaded && libressl_init() != 0) return -1;
    vault_zero(out);

    int fd = open(BNG_VAULT_PATH, O_RDONLY);
    if (fd < 0) return -1;
    struct vault_file_hdr hdr;
    if (read(fd, &hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr)) { close(fd); return -1; }
    const size_t v1_len = offsetof(bng_vault_keys_t, custom_keys);
    const size_t v2_len = offsetof(bng_vault_keys_t, facebook_key);
    const size_t v3_len = offsetof(bng_vault_keys_t, tiktok_key);
    const size_t v4_len = offsetof(bng_vault_keys_t, kick_key);
    if (memcmp(hdr.magic, VAULT_MAGIC, 8) != 0 ||
        (hdr.ct_len != sizeof(*out) && hdr.ct_len != v1_len && hdr.ct_len != v2_len &&
         hdr.ct_len != v3_len && hdr.ct_len != v4_len)) {
        close(fd);
        return -1;
    }
    uint8_t ct[sizeof(*out)];
    if (read(fd, ct, hdr.ct_len) != (ssize_t)hdr.ct_len) { close(fd); return -1; }
    close(fd);

    uint8_t key[32];
    derive_key(hdr.salt, key);

    void *ctx = g_ssl.EVP_CIPHER_CTX_new();
    if (!ctx) { memset(key, 0, sizeof(key)); return -1; }

    int outl1 = 0, outl2 = 0, ok = 0;
    if (g_ssl.EVP_DecryptInit_ex(ctx, g_ssl.EVP_aes_256_gcm(), NULL, NULL, NULL) == 1 &&
        g_ssl.EVP_CIPHER_CTX_ctrl(ctx, LSSL_EVP_CTRL_GCM_SET_IVLEN, sizeof(hdr.iv), NULL) == 1 &&
        g_ssl.EVP_DecryptInit_ex(ctx, NULL, NULL, key, hdr.iv) == 1 &&
        g_ssl.EVP_DecryptUpdate(ctx, (uint8_t *)out, &outl1, ct, (int)hdr.ct_len) == 1 &&
        g_ssl.EVP_CIPHER_CTX_ctrl(ctx, LSSL_EVP_CTRL_GCM_SET_TAG, sizeof(hdr.tag), hdr.tag) == 1 &&
        g_ssl.EVP_DecryptFinal_ex(ctx, ((uint8_t *)out) + outl1, &outl2) == 1) {
        out->twitch_key[sizeof(out->twitch_key) - 1] = '\0';
        out->youtube_key[sizeof(out->youtube_key) - 1] = '\0';
        out->custom_key[sizeof(out->custom_key) - 1] = '\0';
        out->twitch_client_id[sizeof(out->twitch_client_id) - 1] = '\0';
        out->twitch_access_token[sizeof(out->twitch_access_token) - 1] = '\0';
        out->twitch_refresh_token[sizeof(out->twitch_refresh_token) - 1] = '\0';
        out->twitch_broadcaster_id[sizeof(out->twitch_broadcaster_id) - 1] = '\0';
        out->twitch_login[sizeof(out->twitch_login) - 1] = '\0';
        out->youtube_client_id[sizeof(out->youtube_client_id) - 1] = '\0';
        out->youtube_client_secret[sizeof(out->youtube_client_secret) - 1] = '\0';
        out->youtube_access_token[sizeof(out->youtube_access_token) - 1] = '\0';
        out->youtube_refresh_token[sizeof(out->youtube_refresh_token) - 1] = '\0';
        out->youtube_channel_name[sizeof(out->youtube_channel_name) - 1] = '\0';
        out->youtube_broadcast_id[sizeof(out->youtube_broadcast_id) - 1] = '\0';
        for (int i = 0; i < BNG_MAX_CUSTOM_DESTS; i++) {
            out->custom_keys[i][sizeof(out->custom_keys[i]) - 1] = '\0';
        }
        out->facebook_key[sizeof(out->facebook_key) - 1] = '\0';
        out->facebook_app_id[sizeof(out->facebook_app_id) - 1] = '\0';
        out->facebook_client_token[sizeof(out->facebook_client_token) - 1] = '\0';
        out->facebook_access_token[sizeof(out->facebook_access_token) - 1] = '\0';
        out->facebook_target_id[sizeof(out->facebook_target_id) - 1] = '\0';
        out->facebook_page_name[sizeof(out->facebook_page_name) - 1] = '\0';
        out->facebook_video_id[sizeof(out->facebook_video_id) - 1] = '\0';
        out->tiktok_key[sizeof(out->tiktok_key) - 1] = '\0';
        out->kick_key[sizeof(out->kick_key) - 1] = '\0';
        /* Lossless v1 -> v2 migration */
        if (hdr.ct_len == v1_len && out->custom_key[0] && !out->custom_keys[0][0]) {
            snprintf(out->custom_keys[0], sizeof(out->custom_keys[0]), "%s", out->custom_key);
        }
        if (out->custom_keys[0][0]) {
            snprintf(out->custom_key, sizeof(out->custom_key), "%s", out->custom_keys[0]);
        }
        ok = 1;
    }
    g_ssl.EVP_CIPHER_CTX_free(ctx);
    memset(key, 0, sizeof(key));
    if (!ok) {
        vault_zero(out);
        return -1;
    }
    return 0;
}
