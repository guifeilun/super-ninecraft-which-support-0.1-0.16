#ifndef NINECRAFT_ADAPTER_H
#define NINECRAFT_ADAPTER_H

/*
 * adapter.h — 数据驱动的动态版本适配层
 *
 * 目的：把 Ninecraft 对"MCPE 内部结构体成员偏移"的逐版本硬编码
 * （minecraft.h 里成百上千个 MINECRAFT_*_OFFSET_0_x_y 宏 + if-else 链），
 * 收敛为一张"按版本 + 按槽位"的运行时数据表，并把版本识别改为
 * "运行时自动解析 v0.x.y 版本串 → 自动注册"。
 *
 * 这样新增/适配一个版本，不需要改任何挂钩逻辑代码、不需要重新手标几百个
 * 地址：只要在数据源里给出该版本各结构体成员的偏移，运行时即自动生效；
 * 结构体偏移沿用相邻版本时（老版引擎里非常常见）甚至无需提供新值，
 * 查询会自动回退到"最近的已知低版本"。
 *
 * 版本识别优先走 ELF 动态符号（android_dlsym），符号缺失（老版本把 C++
 * 方法内联/静态化）才回退到本表偏移——即"符号优先、偏移表兜底"。
 *
 * 数据表由 tools/adapter_gen.py 从 minecraft.h 的权威偏移定义自动生成，
 * 保证零手搬误差。
 */

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 动态版本对象 ----------------------------------------------------
 * 由任意 "v0.x.y[ alpha][j]" 版本串构造，无需预注册。数据表没有对应行时
 * known 置 false，偏移查询返回 0（=未适配），但版本本身可被识别。 */
typedef struct {
    uint16_t ver_key;   /* major*10000 + minor*100 + patch，用于按序回退 */
    uint8_t  variant;   /* 0=normal, 1=j(日语/中文特化), 2=touch(0.1.0 touch) */
    uint8_t  is_j;      /* 兼容旧字段：= (variant == 1) */
    uint8_t  known;     /* 数据表中是否有该版本的适配行 */
    char     name[32];  /* 原始版本串，如 "v0.6.1 alpha" */
} adapter_version_t;

/* ---- 结构体成员偏移槽位 -------------------------------------------
 * 枚举名 = "ADAPTER_OFFSET_" + minecraft.h 的宏前缀（去掉 _OFFSET）。
 * 脚本 tools/adapter_gen.py 据此直接把宏前缀映射到槽位，无需手工表。 */
typedef enum {
    ADAPTER_OFFSET_MINECRAFT_LOCAL_PLAYER,
    ADAPTER_OFFSET_PLAYER_INVENTORY,
    ADAPTER_OFFSET_PLAYER_USERNAME,
    ADAPTER_OFFSET_MINECRAFT_OPTIONS,
    ADAPTER_OFFSET_OPTIONS_KEYS,
    ADAPTER_OFFSET_MINECRAFT_ISGRABBED,
    ADAPTER_OFFSET_MINECRAFT_GUI,
    ADAPTER_OFFSET_MINECRAFT_RAKNET_INSTANCE,
    ADAPTER_OFFSET_MINECRAFT_SCREENCHOOSER,
    ADAPTER_OFFSET_MINECRAFT_COMMANDSERVER,
    ADAPTER_OFFSET_MINECRAFTCLIENT_EXTERNAL_STORAGE,
    ADAPTER_OFFSET_MINECRAFTCLIENT_INTERNAL_STORAGE,
    ADAPTER_OFFSET_MINECRAFTCLIENT_ISGRABBED,
    ADAPTER_OFFSET_MINECRAFTCLIENT_SCREEN,
    ADAPTER_OFFSET_NINECRAFTAPP_EXTERNAL_STORAGE,
    ADAPTER_OFFSET_NINECRAFTAPP_INTERNAL_STORAGE,
    ADAPTER_OFFSET_NINECRAFTAPP_SCREEN,
    ADAPTER_OFFSET_CHAT_SCREEN_HANDLE_BACK_EVENT_VTABLE,
    ADAPTER_OFFSET_CHAT_SCREEN_KEYBOARD_NEW_CHAR_VTABLE,
    ADAPTER_OFFSET_CHAT_SCREEN_KEY_PRESSED_VTABLE,
    ADAPTER_OFFSET_CHAT_SCREEN_MOUSE_CLICKED_VTABLE,
    ADAPTER_OFFSET_CHAT_SCREEN_MOUSE_RELEASED_VTABLE,
    ADAPTER_OFFSET_CHAT_SCREEN_RENDER_VTABLE,
    ADAPTER_OFFSET_SERVERSIDENETWORKHANDLER_CHAT_PACKET_VTABLE,
    ADAPTER_OFFSET_COUNT
} adapter_slot_t;

/* ---- API ---- */

/* 把任意版本串解析为动态版本对象。verstr 形如 "v0.6.1 alpha"、"v0.2.0"。
 * is_j 表示是否为"j"特化版（结构布局与普通版不同）。 */
adapter_version_t adapter_parse_version(const char *verstr, bool is_j);

/* 同 adapter_parse_version，但直接指定变体码：0=normal,1=j,2=touch。 */
adapter_version_t adapter_parse_version_variant(const char *verstr, uint8_t variant);

/* 查询指定版本、指定结构体成员偏移。若该版本没有显式定义，自动回退到
 * 同一 is_j 语义下最近的已知低版本；数据表无任何可用行时返回 0。 */
uintptr_t adapter_offset(const adapter_version_t *ver, adapter_slot_t slot);

/* 符号解析函数指针类型；adapter 不直接依赖 ancmp 的 android_dlsym，
 * 由宿主在启动时注入（见 main.c），便于解耦与测试。 */
typedef void *(*adapter_dlsym_fn_t)(void *handle, const char *symbol);
extern adapter_dlsym_fn_t adapter_dlsym_fn;

/* 符号优先解析封装：优先用 ELF 动态符号，失败返回 NULL（调用方可回退偏移）。 */
void *adapter_dlsym(void *handle, const char *symbol);

/* 组合：取版本对象内部某成员的指针 = 基址 + 偏移。 */
#define ADAPTER_MEMBER(base, ver, slot) \
    ((void *)((char *)(base) + adapter_offset((ver), (slot))))

#ifdef __cplusplus
}
#endif

#endif
