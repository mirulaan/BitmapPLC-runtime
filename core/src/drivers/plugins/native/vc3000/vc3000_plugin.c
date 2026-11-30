// SPDX-License-Identifier: GPL-3.0-only
/**
 * @file vc3000_plugin.c
 * @brief Native HIK VC3000 I/O Plugin for OpenPLC Runtime v4.
 *
 * Maps:
 *   DI1-DI8   -> %IX0.0-%IX0.7  (bool_input[0][0..7])
 *   GPI1-GPI8 -> %IX1.0-%IX1.7  (bool_input[1][0..7], when enableGpio=true)
 *   DO1-DO16  -> %QX0.0-%QX1.7  (bool_output[0..1][0..7])
 *   GPO1-GPO8 -> %QX2.0-%QX2.7  (bool_output[2][0..7], when enableGpio=true)
 *   Light 1-4 -> %QW10-%QW13    (int_output[10..13], clamped 0..100)
 */

#include <ctype.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"
#include "plugin_image_sizes.h"
#include "plugin_logger.h"
#include "plugin_types.h"
#include "vc3000_sdk.h"

#define VC3000_DI_COUNT    8
#define VC3000_GPI_COUNT   8
#define VC3000_DO_COUNT    16
#define VC3000_GPO_COUNT   8
#define VC3000_LIGHT_COUNT 4

typedef struct {
    int channel;
    int brightness;
    uint16_t state;
    uint16_t edge;
    uint32_t duration_ms;
} vc3000_light_cfg_t;

typedef struct {
    char com_port[32];
    bool enable_gpio;
    bool di_npn;
    bool do_npn;
    int poll_interval_ms;
    char dll_dir[256];
    vc3000_light_cfg_t light[VC3000_LIGHT_COUNT];
} vc3000_config_t;

static plugin_logger_t g_logger;
static plugin_runtime_args_t g_args;
static vc3000_config_t g_cfg;
static vc3000_sdk_t g_sdk;

static void *g_serial_handle = NULL;
static bool g_serial_connected = false;
static bool g_gpio_connected = false;
static bool g_initialized = false;

static volatile bool g_running = false;
static bool g_thread_started = false;
static pthread_t g_poll_thread;

static bool g_cached_do[VC3000_DO_COUNT];
static bool g_cached_gpo[VC3000_GPO_COUNT];
static int g_cached_light[VC3000_LIGHT_COUNT];

static int ci_eq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static void init_default_config(vc3000_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->com_port, sizeof(cfg->com_port), "AUTO");
    cfg->enable_gpio = false;
    cfg->di_npn = false;
    cfg->do_npn = false;
    cfg->poll_interval_ms = 50;
    snprintf(cfg->dll_dir, sizeof(cfg->dll_dir), "./drivers/vc3000");
    for (int i = 0; i < VC3000_LIGHT_COUNT; ++i) {
        cfg->light[i].channel = i + 1;
        cfg->light[i].brightness = 0;
        cfg->light[i].state = MV_IO_LIGHTSTATE_OFF;
        cfg->light[i].edge = MV_IO_EDGE_RISING;
        cfg->light[i].duration_ms = 1000;
    }
}

static void load_config_file(const char *path, vc3000_config_t *cfg)
{
    init_default_config(cfg);
    if (!path || path[0] == '\0') return;

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        plugin_logger_warn(&g_logger, "Config file not found (%s), using defaults", path);
        return;
    }

    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 1024 * 1024) {
        fclose(fp);
        return;
    }

    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(fp);
        return;
    }
    size_t n = fread(buf, 1, (size_t)sz, fp);
    buf[n] = '\0';
    fclose(fp);

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) {
        plugin_logger_warn(&g_logger, "Failed to parse %s, using defaults", path);
        return;
    }

    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, "comPort");
    if (cJSON_IsString(item) && item->valuestring) {
        snprintf(cfg->com_port, sizeof(cfg->com_port), "%s", item->valuestring);
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "enableGpio");
    if (cJSON_IsBool(item)) {
        cfg->enable_gpio = cJSON_IsTrue(item);
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "diPolarity");
    if (cJSON_IsString(item) && item->valuestring) {
        cfg->di_npn = ci_eq(item->valuestring, "NPN");
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "doPolarity");
    if (cJSON_IsString(item) && item->valuestring) {
        cfg->do_npn = ci_eq(item->valuestring, "NPN");
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "pollIntervalMs");
    if (cJSON_IsNumber(item)) {
        int ms = item->valueint;
        if (ms < 10) ms = 10;
        if (ms > 1000) ms = 1000;
        cfg->poll_interval_ms = ms;
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "dllDir");
    if (cJSON_IsString(item) && item->valuestring && item->valuestring[0] != '\0') {
        snprintf(cfg->dll_dir, sizeof(cfg->dll_dir), "%s", item->valuestring);
    }

    const cJSON *lights = cJSON_GetObjectItemCaseSensitive(root, "lightChannels");
    if (cJSON_IsArray(lights)) {
        const cJSON *ch = NULL;
        cJSON_ArrayForEach(ch, lights) {
            const cJSON *c_num = cJSON_GetObjectItemCaseSensitive(ch, "channel");
            if (!cJSON_IsNumber(c_num)) continue;
            int idx = c_num->valueint - 1;
            if (idx < 0 || idx >= VC3000_LIGHT_COUNT) continue;

            const cJSON *b = cJSON_GetObjectItemCaseSensitive(ch, "brightness");
            if (cJSON_IsNumber(b)) {
                int val = b->valueint;
                if (val < 0) val = 0;
                if (val > 100) val = 100;
                cfg->light[idx].brightness = val;
            }

            const cJSON *st = cJSON_GetObjectItemCaseSensitive(ch, "state");
            if (cJSON_IsString(st) && st->valuestring) {
                if (ci_eq(st->valuestring, "ON")) cfg->light[idx].state = MV_IO_LIGHTSTATE_ON;
                else if (ci_eq(st->valuestring, "TRIGGER")) cfg->light[idx].state = MV_IO_LIGHTSTATE_TRIGGER;
                else cfg->light[idx].state = MV_IO_LIGHTSTATE_OFF;
            }

            const cJSON *ed = cJSON_GetObjectItemCaseSensitive(ch, "edge");
            if (cJSON_IsString(ed) && ed->valuestring) {
                cfg->light[idx].edge = ci_eq(ed->valuestring, "FALLING") ? MV_IO_EDGE_FALLING : MV_IO_EDGE_RISING;
            }

            const cJSON *dur = cJSON_GetObjectItemCaseSensitive(ch, "durationMs");
            if (cJSON_IsNumber(dur) && dur->valueint > 0) {
                cfg->light[idx].duration_ms = (uint32_t)dur->valueint;
            }
        }
    }

    cJSON_Delete(root);
}

static bool write_serial_do(int channel, bool active)
{
    if (!g_serial_connected || !g_serial_handle) return false;
    uint32_t port_mask = 1u << (channel - 1);

    if (active) {
        uint32_t valid_level = g_cfg.do_npn ? 0u : 1u;
        MV_IO_SET_OUTPUT candidates[5];
        memset(candidates, 0, sizeof(candidates));

        candidates[0].nPort = port_mask;
        candidates[0].nType = MV_IO_PATTERN_PWM;
        candidates[0].nPulseWidth = 999;
        candidates[0].nPulsePeriod = 1000;
        candidates[0].nDurationTime = 10000000;
        candidates[0].nValidLevel = valid_level;

        candidates[1] = candidates[0];
        candidates[1].nDurationTime = 60000;

        candidates[2].nPort = port_mask;
        candidates[2].nType = MV_IO_PATTERN_SINGLE;
        candidates[2].nDurationTime = 10000000;
        candidates[2].nValidLevel = valid_level;

        candidates[3] = candidates[2];
        candidates[3].nDurationTime = 60000;

        candidates[4] = candidates[2];
        candidates[4].nDurationTime = 0xFFFFFFFFu;

        int ret = -1;
        for (int i = 0; i < 5; ++i) {
            ret = g_sdk.MV_IO_SetOutput(g_serial_handle, &candidates[i]);
            if (ret == MV_OK) break;
        }
        if (ret != MV_OK) {
            plugin_logger_warn(&g_logger, "MV_IO_SetOutput(DO%d) failed: 0x%08X", channel, (unsigned)ret);
            return false;
        }

        MV_IO_OUTPUT_ENABLE en;
        memset(&en, 0, sizeof(en));
        en.nPortNumber = (uint16_t)port_mask;
        en.nType = MV_IO_ENABLE_START;
        ret = g_sdk.MV_IO_SetOutputEnable(g_serial_handle, &en);
        if (ret != MV_OK) {
            plugin_logger_warn(&g_logger, "MV_IO_SetOutputEnable(DO%d, START) failed: 0x%08X", channel, (unsigned)ret);
            return false;
        }
    } else {
        MV_IO_OUTPUT_ENABLE en;
        memset(&en, 0, sizeof(en));
        en.nPortNumber = (uint16_t)port_mask;
        en.nType = MV_IO_ENABLE_END;
        int ret = g_sdk.MV_IO_SetOutputEnable(g_serial_handle, &en);
        if (ret != MV_OK) {
            plugin_logger_warn(&g_logger, "MV_IO_SetOutputEnable(DO%d, END) failed: 0x%08X", channel, (unsigned)ret);
            return false;
        }
    }
    return true;
}

static void apply_light_channel(const vc3000_light_cfg_t *ch)
{
    if (!g_serial_connected || !g_serial_handle) return;
    MV_IO_LIGHT_PARAM param;
    memset(&param, 0, sizeof(param));
    param.nPortNumber = (uint8_t)(ch->channel - 1);
    param.nLightValue = (uint16_t)ch->brightness;
    param.nLightState = ch->state;
    param.nLightEdge = ch->edge;
    param.nDurationTime = ch->duration_ms;

    int ret = g_sdk.MV_IO_SetLightParam(g_serial_handle, &param);
    if (ret != MV_OK) {
        plugin_logger_warn(&g_logger, "MV_IO_SetLightParam(CH%d) failed: 0x%08X", ch->channel, (unsigned)ret);
    }
}

static bool try_open_com_port(const char *com_name)
{
    void *h = NULL;
    if (g_sdk.MV_IO_CreateHandle(&h) != MV_OK || !h) {
        return false;
    }

    MV_IO_SERIAL ser;
    memset(&ser, 0, sizeof(ser));
    snprintf(ser.strComName, sizeof(ser.strComName), "%s", com_name);

    if (g_sdk.MV_IO_Open(h, &ser) != MV_OK) {
        g_sdk.MV_IO_DestroyHandle(h);
        return false;
    }

    MV_IO_VERSION fw;
    memset(&fw, 0, sizeof(fw));
    if (g_sdk.MV_IO_GetFirmwareVersion(h, &fw) != MV_OK) {
        g_sdk.MV_IO_Close(h);
        g_sdk.MV_IO_DestroyHandle(h);
        return false;
    }

    g_serial_handle = h;
    g_serial_connected = true;
    plugin_logger_info(&g_logger, "Connected VC3000 on %s (FW %u.%u.%u %04u-%02u-%02u)",
                       com_name, fw.nMainVersion, fw.nSubVersion, fw.nModifyVersion,
                       fw.nYear, fw.nMonth, fw.nDay);
    return true;
}

static void *poll_thread_fn(void *arg)
{
    (void)arg;
    while (g_running) {
        /* 1. Hardware Inputs -> PLC Journal */
        if (g_serial_connected && g_serial_handle && g_args.journal_write_bool) {
            MV_IO_INPUT_LEVEL lvl;
            memset(&lvl, 0, sizeof(lvl));
            lvl.nPortNumber = 0xFF;
            if (g_sdk.MV_IO_GetInputLevel(g_serial_handle, &lvl) == MV_OK) {
                uint8_t levels[VC3000_DI_COUNT] = {
                    lvl.nLevel0, lvl.nLevel1, lvl.nLevel2, lvl.nLevel3,
                    lvl.nLevel4, lvl.nLevel5, lvl.nLevel6, lvl.nLevel7
                };
                for (int i = 0; i < VC3000_DI_COUNT; ++i) {
                    bool raw_high = (levels[i] != 0);
                    bool val = g_cfg.di_npn ? !raw_high : raw_high;
                    g_args.journal_write_bool(0 /* BOOL_INPUT */, 0, i, val ? 1 : 0);
                }
            }
        }

        if (g_gpio_connected && g_args.journal_write_bool) {
            uint8_t mask = 0;
            if (g_sdk.MV_IO_GetMainInputLevel(&mask) == MV_OK) {
                for (int i = 0; i < VC3000_GPI_COUNT; ++i) {
                    bool raw_high = ((mask & (1u << i)) != 0);
                    bool val = g_cfg.di_npn ? !raw_high : raw_high;
                    g_args.journal_write_bool(0 /* BOOL_INPUT */, 1, i, val ? 1 : 0);
                }
            }
        }

        /* 2. Snapshot PLC Outputs under image_lock */
        bool next_do[VC3000_DO_COUNT];
        bool next_gpo[VC3000_GPO_COUNT];
        int next_light[VC3000_LIGHT_COUNT];
        memcpy(next_do, g_cached_do, sizeof(next_do));
        memcpy(next_gpo, g_cached_gpo, sizeof(next_gpo));
        memcpy(next_light, g_cached_light, sizeof(next_light));

        if (g_args.image_lock && g_args.image_unlock) {
            g_args.image_lock();
            if (g_args.bool_output && g_args.buffer_size >= 3) {
                for (int i = 0; i < 8; ++i) {
                    if (g_args.bool_output[0][i]) next_do[i] = (*g_args.bool_output[0][i] != 0);
                    if (g_args.bool_output[1][i]) next_do[8 + i] = (*g_args.bool_output[1][i] != 0);
                    if (g_args.bool_output[2][i]) next_gpo[i] = (*g_args.bool_output[2][i] != 0);
                }
            }
            if (g_args.int_output && g_args.buffer_size >= 14) {
                for (int i = 0; i < VC3000_LIGHT_COUNT; ++i) {
                    if (g_args.int_output[10 + i]) {
                        int v = (int)(*g_args.int_output[10 + i]);
                        if (v < 0) v = 0;
                        if (v > 100) v = 100;
                        next_light[i] = v;
                    }
                }
            }
            g_args.image_unlock();
        }

        /* 3. Diff-checked hardware writes outside lock */
        if (g_serial_connected && g_serial_handle) {
            for (int i = 0; i < VC3000_DO_COUNT; ++i) {
                if (next_do[i] != g_cached_do[i]) {
                    g_cached_do[i] = next_do[i];
                    write_serial_do(i + 1, next_do[i]);
                }
            }
            for (int i = 0; i < VC3000_LIGHT_COUNT; ++i) {
                if (next_light[i] != g_cached_light[i]) {
                    g_cached_light[i] = next_light[i];
                    g_cfg.light[i].brightness = next_light[i];
                    apply_light_channel(&g_cfg.light[i]);
                }
            }
        }

        if (g_gpio_connected) {
            for (int i = 0; i < VC3000_GPO_COUNT; ++i) {
                if (next_gpo[i] != g_cached_gpo[i]) {
                    g_cached_gpo[i] = next_gpo[i];
                    g_sdk.MV_IO_SetMainOutputLevel(1u << i, next_gpo[i] ? MV_GIO_HIGH : MV_GIO_LOW);
                }
            }
        }

        usleep((useconds_t)g_cfg.poll_interval_ms * 1000u);
    }
    return NULL;
}

int init(void *args)
{
    plugin_logger_init(&g_logger, "VC3000", args);
    if (!args) {
        plugin_logger_error(&g_logger, "init called with NULL args");
        return -1;
    }

    memcpy(&g_args, args, sizeof(plugin_runtime_args_t));
    memset(g_cached_do, 0, sizeof(g_cached_do));
    memset(g_cached_gpo, 0, sizeof(g_cached_gpo));
    memset(g_cached_light, 0, sizeof(g_cached_light));

    load_config_file(g_args.plugin_specific_config_file_path, &g_cfg);

#if !defined(_WIN32) && !defined(__CYGWIN__) && !defined(__MSYS__)
    plugin_logger_warn(&g_logger, "VC3000 plugin is Windows-only; running as no-op on this platform");
    g_initialized = true;
    return 0;
#else
    if (!vc3000_sdk_load(&g_sdk, g_cfg.dll_dir)) {
        plugin_logger_error(&g_logger, "Failed to load MvIOInterfaceBox.dll from '%s'", g_cfg.dll_dir);
        return -1;
    }

    MV_IO_VERSION sdk_ver;
    memset(&sdk_ver, 0, sizeof(sdk_ver));
    if (g_sdk.MV_IO_GetSDKVersion(&sdk_ver) == MV_OK) {
        plugin_logger_info(&g_logger, "VC3000 SDK %u.%u.%u",
                           sdk_ver.nMainVersion, sdk_ver.nSubVersion, sdk_ver.nModifyVersion);
    }

    if (ci_eq(g_cfg.com_port, "AUTO") || g_cfg.com_port[0] == '\0') {
        for (int p = 1; p <= 16; ++p) {
            char port_name[16];
            snprintf(port_name, sizeof(port_name), "COM%d", p);
            if (try_open_com_port(port_name)) {
                break;
            }
        }
        if (!g_serial_connected) {
            plugin_logger_warn(&g_logger, "No VC3000 serial IO board detected on COM1..COM16");
        }
    } else {
        if (!try_open_com_port(g_cfg.com_port)) {
            plugin_logger_error(&g_logger, "Failed to open VC3000 on %s", g_cfg.com_port);
        }
    }

    if (g_serial_connected && g_serial_handle) {
        g_sdk.MV_IO_ExcutePNPEnable(g_serial_handle, g_cfg.do_npn ? MV_IO_ENABLE_NPN : MV_IO_ENABLE_PNP);
        for (int i = 0; i < VC3000_LIGHT_COUNT; ++i) {
            g_cached_light[i] = g_cfg.light[i].brightness;
            apply_light_channel(&g_cfg.light[i]);
        }
    }

    if (g_cfg.enable_gpio) {
        if (g_sdk.MV_IO_WinIO_Init() == MV_OK && g_sdk.MV_IO_MainIOInit() == MV_OK) {
            g_sdk.MV_IO_SetMainGPO_NPN(g_cfg.do_npn ? 2u : 1u);
            g_gpio_connected = true;
            plugin_logger_info(&g_logger, "VC3000 mainboard GPIO initialized");
        } else {
            plugin_logger_warn(&g_logger, "Failed to initialize VC3000 mainboard GPIO (admin privileges required)");
        }
    }

    g_initialized = true;
    return 0;
#endif
}

int start_loop(void)
{
    if (!g_initialized) {
        plugin_logger_error(&g_logger, "start_loop called before init");
        return -1;
    }
    if (g_thread_started) {
        return 0;
    }
    g_running = true;
    if (pthread_create(&g_poll_thread, NULL, poll_thread_fn, NULL) != 0) {
        g_running = false;
        plugin_logger_error(&g_logger, "Failed to start VC3000 poll thread");
        return -1;
    }
    g_thread_started = true;
    plugin_logger_info(&g_logger, "VC3000 polling loop started (%d ms)", g_cfg.poll_interval_ms);
    return 0;
}

void stop_loop(void)
{
    if (!g_thread_started) return;
    g_running = false;
    pthread_join(g_poll_thread, NULL);
    g_thread_started = false;
    plugin_logger_info(&g_logger, "VC3000 polling loop stopped");
}

void cleanup(void)
{
    stop_loop();

    if (g_serial_connected && g_serial_handle) {
        MV_IO_OUTPUT_ENABLE en;
        memset(&en, 0, sizeof(en));
        en.nPortNumber = 0xFFFF;
        en.nType = MV_IO_ENABLE_END;
        g_sdk.MV_IO_SetOutputEnable(g_serial_handle, &en);
        g_sdk.MV_IO_Close(g_serial_handle);
        g_sdk.MV_IO_DestroyHandle(g_serial_handle);
        g_serial_handle = NULL;
        g_serial_connected = false;
    }

    if (g_gpio_connected) {
        for (int i = 0; i < VC3000_GPO_COUNT; ++i) {
            g_sdk.MV_IO_SetMainOutputLevel(1u << i, MV_GIO_LOW);
        }
        g_sdk.MV_IO_WinIO_DeInit();
        g_gpio_connected = false;
    }

    vc3000_sdk_unload(&g_sdk);
    g_initialized = false;
}

void cycle_start(void)
{
    /* Handled asynchronously by poll_thread_fn via journal_write_bool */
}

void cycle_end(void)
{
    /* Handled asynchronously by poll_thread_fn via image_lock diff-check */
}
