#define _GNU_SOURCE
#include "../../patch/pilot.h"

#include <dlfcn.h>
#include <link.h>
#include <stdint.h>
#include <string.h>

PILOT_DECLARE_MODULE_MODEL();

#define PILOT_GROUP_ID 0x535u
#define PILOT_LIST_SCREEN_ID 0x277u
#define PILOT_RID_MENU_LABEL 0x02FFFF00u

/* Sony ILME-FX30 appFw.so offsets (menu-entry-only pre-release) */
#define APPFW_GOT_MENU_TABLE 0x4759AD0ull
#define APPFW_MENU_TABLE_OFF 0x3D27E88ull
#define APPFW_MENU_TABLE_SIZE 0xE000ull
#define APPFW_CUSTOM_GROUP_OFF 0xC628ull
#define APPFW_CUSTOM_SLOT10_OFF 0xC728ull
#define APPFW_CUSTOM_STOCK_COUNT 10u

#define APPFW_STOCK_DESC_277_OFF 0x43A8180ull
#define APPFW_DESC_SIZE 0x60ull
#define APPFW_VISIBILITY_OK_OFF 0x1E34708ull
#define APPFW_GOT_NONSETTING_ARRAY 0x47543B0ull
#define APPFW_NONSETTING_ARRAY_OFF 0x48123D0ull
#define APPFW_NONSETTING_ARRAY_COUNT 0x4F6u
#define APPFW_GOT_SET_STRING_RID 0x47D0D48ull

typedef void (*text_set_rid_fn)(void *self, uint32_t rid);
typedef void (*text_set_cstr_fn)(void *self, const char *str);

struct menu_row_entry {
    uint32_t group_id;
    uint32_t pad;
    uintptr_t setting_desc;
    uintptr_t non_setting_desc;
};

static const PilotApi *g_api = NULL;
static uintptr_t g_appfw_base = 0;
static text_set_rid_fn g_orig_set_string_rid = NULL;
static text_set_cstr_fn g_orig_set_string_cstr = NULL;

static uint8_t g_desc[APPFW_DESC_SIZE] __attribute__((aligned(16)));
static uint8_t g_menu_table[APPFW_MENU_TABLE_SIZE] __attribute__((aligned(16)));
static uintptr_t g_nonsetting_array[0x600] __attribute__((aligned(16)));

static void ui_log(const char *msg)
{
    if (g_api && g_api->mlog && g_api->mlog->print)
        g_api->mlog->print(g_api->mlog, msg);
}

static int find_appfw_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    if (!info || !info->dlpi_name || !info->dlpi_addr)
        return 0;
    if (strstr(info->dlpi_name, "appFw.so")) {
        *(uintptr_t *)data = (uintptr_t)info->dlpi_addr;
        return 1;
    }
    return 0;
}

static PilotStatus read_appfw_bytes(uintptr_t addr, void *buf, size_t len)
{
    uint8_t *dst = (uint8_t *)buf;
    for (size_t off = 0; off < len; off += 4096u) {
        size_t chunk = len - off;
        if (chunk > 4096u)
            chunk = 4096u;
        PilotStatus st = g_api->memory_read(addr + off, dst + off, chunk);
        if (st != PILOT_STATUS_OK)
            return st;
    }
    return PILOT_STATUS_OK;
}

static PilotStatus patch_got_ptr(uintptr_t got_addr, uintptr_t expected,
                                 uintptr_t replacement)
{
    return g_api->memory_patch(got_addr, &expected, &replacement,
                               sizeof(uintptr_t));
}

static void pilot_set_string_rid_hook(void *self, uint32_t rid)
{
    if (rid == PILOT_RID_MENU_LABEL && g_orig_set_string_cstr) {
        g_orig_set_string_cstr(self, "Pilot");
        return;
    }
    if (g_orig_set_string_rid)
        g_orig_set_string_rid(self, rid);
}

static PilotStatus install_pilot_ui_fx30(void)
{
    if (!g_api || !g_api->memory_read || !g_api->memory_patch)
        return PILOT_STATUS_UNSUPPORTED;

    if (!dl_iterate_phdr(find_appfw_cb, &g_appfw_base) || !g_appfw_base) {
        ui_log("PILOT_UI_ERR fx30 appfw not found");
        return PILOT_STATUS_NOT_FOUND;
    }

    uintptr_t got_menu_val = 0, got_arr_val = 0, got_rid_val = 0;
    if (g_api->memory_read(g_appfw_base + APPFW_GOT_MENU_TABLE, &got_menu_val,
                           sizeof(got_menu_val)) != PILOT_STATUS_OK ||
        g_api->memory_read(g_appfw_base + APPFW_GOT_NONSETTING_ARRAY,
                           &got_arr_val, sizeof(got_arr_val)) != PILOT_STATUS_OK ||
        g_api->memory_read(g_appfw_base + APPFW_GOT_SET_STRING_RID,
                           &got_rid_val, sizeof(got_rid_val)) != PILOT_STATUS_OK) {
        ui_log("PILOT_UI_ERR fx30 got read failed");
        return PILOT_STATUS_IO;
    }

    if (got_menu_val != g_appfw_base + APPFW_MENU_TABLE_OFF ||
        got_arr_val != g_appfw_base + APPFW_NONSETTING_ARRAY_OFF) {
        ui_log("PILOT_UI_ERR fx30 unexpected table GOT");
        return PILOT_STATUS_CONFLICT;
    }

    uint8_t stock_desc[APPFW_DESC_SIZE];
    if (g_api->memory_read(g_appfw_base + APPFW_STOCK_DESC_277_OFF,
                           stock_desc, APPFW_DESC_SIZE) != PILOT_STATUS_OK) {
        ui_log("PILOT_UI_ERR fx30 desc read failed");
        return PILOT_STATUS_IO;
    }
    memcpy(g_desc, stock_desc, APPFW_DESC_SIZE);
    *(uint32_t *)(g_desc + 0x00ull) = PILOT_RID_MENU_LABEL;
    *(uint32_t *)(g_desc + 0x0Cull) = PILOT_LIST_SCREEN_ID;
    *(uintptr_t *)(g_desc + 0x20ull) = g_appfw_base + APPFW_VISIBILITY_OK_OFF;
    *(uint32_t *)(g_desc + 0x50ull) = 0u;

    if (read_appfw_bytes(got_menu_val, g_menu_table, APPFW_MENU_TABLE_SIZE) !=
        PILOT_STATUS_OK) {
        ui_log("PILOT_UI_ERR fx30 menu table read failed");
        return PILOT_STATUS_IO;
    }
    uint32_t *row_count = (uint32_t *)(g_menu_table + APPFW_CUSTOM_GROUP_OFF + 8u);
    struct menu_row_entry *slot =
        (struct menu_row_entry *)(g_menu_table + APPFW_CUSTOM_SLOT10_OFF);
    if (*row_count != APPFW_CUSTOM_STOCK_COUNT ||
        slot->group_id != 0 || slot->setting_desc != 0 ||
        slot->non_setting_desc != 0) {
        ui_log("PILOT_UI_ERR fx30 custom group mismatch");
        return PILOT_STATUS_CONFLICT;
    }
    slot->group_id = PILOT_GROUP_ID;
    slot->setting_desc = 0;
    slot->non_setting_desc = (uintptr_t)g_desc;
    *row_count = APPFW_CUSTOM_STOCK_COUNT + 1u;

    memset(g_nonsetting_array, 0, sizeof(g_nonsetting_array));
    if (read_appfw_bytes(got_arr_val, g_nonsetting_array,
                         APPFW_NONSETTING_ARRAY_COUNT * sizeof(uintptr_t)) !=
        PILOT_STATUS_OK) {
        ui_log("PILOT_UI_ERR fx30 nonsetting array read failed");
        return PILOT_STATUS_IO;
    }
    g_nonsetting_array[PILOT_GROUP_ID] = (uintptr_t)g_desc;

    void *sym_rid = dlsym(RTLD_DEFAULT, "_ZN2ux6gfxeng10TextSprite9setStringEj");
    void *sym_cstr =
        dlsym(RTLD_DEFAULT, "_ZN2ux6gfxeng10TextSprite9setStringEPKc");
    if (!sym_rid || !sym_cstr) {
        ui_log("PILOT_UI_ERR fx30 dlsym TextSprite failed");
        return PILOT_STATUS_NOT_FOUND;
    }
    g_orig_set_string_rid = (text_set_rid_fn)sym_rid;
    g_orig_set_string_cstr = (text_set_cstr_fn)sym_cstr;

    PilotStatus st = patch_got_ptr(g_appfw_base + APPFW_GOT_SET_STRING_RID,
                                   got_rid_val,
                                   (uintptr_t)pilot_set_string_rid_hook);
    if (st != PILOT_STATUS_OK) {
        ui_log("PILOT_UI_ERR fx30 setString GOT patch failed");
        return st;
    }
    st = patch_got_ptr(g_appfw_base + APPFW_GOT_NONSETTING_ARRAY, got_arr_val,
                       (uintptr_t)g_nonsetting_array);
    if (st != PILOT_STATUS_OK) {
        ui_log("PILOT_UI_ERR fx30 nonsetting array GOT patch failed");
        return st;
    }
    st = patch_got_ptr(g_appfw_base + APPFW_GOT_MENU_TABLE, got_menu_val,
                       (uintptr_t)g_menu_table);
    if (st != PILOT_STATUS_OK) {
        ui_log("PILOT_UI_ERR fx30 menu GOT patch failed");
        return st;
    }
    ui_log("PILOT_UI_READY fx30-menu-entry-only group=0x535 screen=0x277");
    return PILOT_STATUS_OK;
}

__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api)
{
    if (!api || api->abi_version < PILOT_ABI_VERSION ||
        api->struct_size < sizeof(PilotApi))
        return PILOT_STATUS_INVALID_ARGUMENT;
    g_api = api;
    return install_pilot_ui_fx30();
}
