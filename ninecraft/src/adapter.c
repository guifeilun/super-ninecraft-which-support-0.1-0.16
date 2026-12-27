#include <ninecraft/adapter.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

/* ---- 数据表条目 ------------------------------------------------------ */
typedef struct {
    adapter_slot_t slot;
    uint16_t       ver_key; /* major*10000 + minor*100 + patch */
    uint8_t        variant; /* 0=normal, 1=j, 2=touch */
    uintptr_t      offset;
} adapter_entry_t;

/* adapter_data.inc 由 tools/adapter_gen.py 从 minecraft.h 自动生成。
 * 每个版本只列出其"显式定义"的偏移；查询自动回退到最近的低版本。 */
#define ADAPTER_ENTRY(slot, vk, j, off) \
    { (adapter_slot_t)(slot), (uint16_t)(vk), (uint8_t)(j), (uintptr_t)(off) },
static const adapter_entry_t adapter_entries[] = {
#include "adapter_data.inc"
};
#undef ADAPTER_ENTRY

#define ADAPTER_ENTRY_COUNT \
    (sizeof(adapter_entries) / sizeof(adapter_entries[0]))

/* ---- 可注入的符号解析函数指针（默认 NULL，由宿主注入 android_dlsym） */
adapter_dlsym_fn_t adapter_dlsym_fn = NULL;

void *adapter_dlsym(void *handle, const char *symbol) {
    return adapter_dlsym_fn ? adapter_dlsym_fn(handle, symbol) : NULL;
}

/* ---- 版本串解析 ------------------------------------------------------ */
adapter_version_t adapter_parse_version_variant(const char *verstr, uint8_t variant) {
    adapter_version_t ver;
    int major = 0, minor = 0, patch = 0;
    size_t i;

    memset(&ver, 0, sizeof(ver));
    if (verstr && *verstr == 'v') {
        sscanf(verstr, "v%d.%d.%d", &major, &minor, &patch);
    }
    ver.ver_key = (uint16_t)(major * 10000 + minor * 100 + patch);
    ver.variant = variant;
    ver.is_j = (variant == 1) ? 1 : 0;
    if (verstr) {
        strncpy(ver.name, verstr, sizeof(ver.name) - 1);
        ver.name[sizeof(ver.name) - 1] = '\0';
    }

    /* known：数据表中是否存在该 (ver_key, variant) 的任意适配行 */
    for (i = 0; i < ADAPTER_ENTRY_COUNT; i++) {
        if (adapter_entries[i].ver_key == ver.ver_key &&
            adapter_entries[i].variant == ver.variant) {
            ver.known = 1;
            break;
        }
    }
    return ver;
}

adapter_version_t adapter_parse_version(const char *verstr, bool is_j) {
    return adapter_parse_version_variant(verstr, is_j ? 1 : 0);
}

/* ---- 偏移查询 ---------------------------------------------------------
 * 语义（保证不破坏已知版本行为）：
 *   1) 若数据表有该 (slot, ver_key, variant) 的显式行 -> 精确返回；
 *   2) 否则若该版本是"已被明确适配的已知版本"（数据表有它的其它槽位）
 *      -> 该成员在该版本中不存在，返回 0；
 *   3) 否则（未知版本，known == false）-> 回退到同一 variant 语义下最近的
 *      已知低版本，实现"新版本自动继承旧布局"。
 */
uintptr_t adapter_offset(const adapter_version_t *ver, adapter_slot_t slot) {
    uint16_t best_key = 0;
    uintptr_t best = 0;
    size_t i;

    if (!ver || (int)slot < 0 || slot >= ADAPTER_OFFSET_COUNT) {
        return 0;
    }
    for (i = 0; i < ADAPTER_ENTRY_COUNT; i++) {
        const adapter_entry_t *e = &adapter_entries[i];
        if (e->slot != slot || e->variant != ver->variant) {
            continue;
        }
        if (e->ver_key == ver->ver_key) {
            return e->offset;               /* 精确命中 */
        }
        if (!ver->known && e->ver_key < ver->ver_key && e->ver_key >= best_key) {
            best_key = e->ver_key;          /* 未知版本：最近低版本回退 */
            best = e->offset;
        }
    }
    return best;                            /* 已知版本无该成员 -> 0 */
}
