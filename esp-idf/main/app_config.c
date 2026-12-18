#include "app_config.h"

#include "sdkconfig.h"

#include "oih/oih_pal.h"

#define APP_NVS_NAMESPACE "oihgw"

static oih_store_t s_store;
static oih_mutex_t *s_mx;
static char s_uuid[OIH_STORE_UUID_LEN];
static uint32_t s_gen; /* token 列表 / 当前登录的写入次数（原子访问） */

static void bump_gen(void)
{
    __atomic_add_fetch(&s_gen, 1, __ATOMIC_RELEASE);
}

uint32_t app_config_generation(void)
{
    return __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE);
}

int app_config_init(void)
{
    const oih_kv_ops_t *ops = NULL;
    void *ctx = NULL;

    s_mx = oih_mutex_new();
    if (!s_mx || oih_kv_nvs_open(APP_NVS_NAMESPACE, &ops, &ctx) != OIH_KV_OK) {
        return -1;
    }
    /* 槽位用来保存多份配置；同时登录的只有“当前”那一份。 */
    if (oih_store_open(&s_store, ops, ctx, OIH_STORE_MAX_TOKENS) != OIH_STORE_OK) {
        return -1;
    }
    /* UUID 写不进 NVS 时仍然可用（本次开机内有效），所以不把它当作致命错误 */
    (void)oih_store_get_uuid(&s_store, s_uuid);
    return 0;
}

const char *app_config_uuid(void)
{
    return s_uuid;
}

int app_config_http_port(void)
{
    int port;
    oih_mutex_lock(s_mx);
    port = oih_store_get_http_port(&s_store, CONFIG_OIH_APP_HTTP_PORT);
    oih_mutex_unlock(s_mx);
    return port;
}

int app_config_get_wifi(char ssid[OIH_STORE_SSID_CAP], char pass[OIH_STORE_PASS_CAP])
{
    int rc;
    oih_mutex_lock(s_mx);
    rc = oih_store_get_wifi(&s_store, ssid, pass);
    oih_mutex_unlock(s_mx);
    return rc;
}

int app_config_set_wifi(const char *ssid, const char *pass)
{
    int rc;
    oih_mutex_lock(s_mx);
    rc = oih_store_set_wifi(&s_store, ssid, pass);
    oih_mutex_unlock(s_mx);
    return rc;
}

int app_config_token_count(void)
{
    int n;
    oih_mutex_lock(s_mx);
    n = oih_store_token_count(&s_store);
    oih_mutex_unlock(s_mx);
    return n;
}

int app_config_token_get(int index, char *token, size_t cap, char run_id[OIH_STORE_RUNID_CAP])
{
    int rc;
    oih_mutex_lock(s_mx);
    rc = oih_store_token_get(&s_store, index, token, cap, run_id);
    oih_mutex_unlock(s_mx);
    return rc;
}

int app_config_token_put(const char *token, char run_id_out[OIH_STORE_RUNID_CAP], bool *replaced)
{
    int rc;
    oih_mutex_lock(s_mx);
    rc = oih_store_token_put(&s_store, token, run_id_out, replaced);
    bump_gen();
    oih_mutex_unlock(s_mx);
    return rc;
}

int app_config_token_del(const char *run_id)
{
    int rc;
    oih_mutex_lock(s_mx);
    rc = oih_store_token_del(&s_store, run_id);
    bump_gen();
    oih_mutex_unlock(s_mx);
    return rc;
}

int app_config_active_get(char run_id[OIH_STORE_RUNID_CAP])
{
    int rc;
    oih_mutex_lock(s_mx);
    rc = oih_store_active_get(&s_store, run_id);
    oih_mutex_unlock(s_mx);
    return rc;
}

int app_config_active_set(const char *run_id)
{
    int rc;
    oih_mutex_lock(s_mx);
    rc = oih_store_active_set(&s_store, run_id);
    bump_gen();
    oih_mutex_unlock(s_mx);
    return rc;
}

int app_config_get_str(const char *key, char *buf, size_t cap)
{
    int rc;
    oih_mutex_lock(s_mx);
    rc = oih_store_get_str(&s_store, key, buf, cap);
    oih_mutex_unlock(s_mx);
    return rc;
}

int app_config_set_str(const char *key, const char *value)
{
    int rc;
    oih_mutex_lock(s_mx);
    rc = oih_store_set_str(&s_store, key, value);
    oih_mutex_unlock(s_mx);
    return rc;
}

int app_config_factory_reset(void)
{
    int rc;
    oih_mutex_lock(s_mx);
    rc = oih_store_factory_reset(&s_store);
    bump_gen();
    oih_mutex_unlock(s_mx);
    return rc;
}
