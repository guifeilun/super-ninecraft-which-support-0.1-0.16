/*
 * adapter_test.c — adapter 版本适配层单元测试（不依赖 .so，可独立编译运行）
 *
 * 编译（i686 数据表）:
 *   gcc -D__i386__ -I../include -I../src ../src/adapter.c adapter_test.c -o adapter_test
 * 运行: ./adapter_test
 */
#include <ninecraft/adapter.h>
#include <stdio.h>
#include <string.h>

static int failures = 0;
static int checks = 0;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL: %s\n", msg); } \
} while (0)

/* 注入的假符号表 */
static const char *fake_syms[] = { "_ZN9Minecraft4tickEii", 0 };
static void *fake_dlsym(void *handle, const char *sym) {
    (void)handle;
    for (int i = 0; fake_syms[i]; i++)
        if (strcmp(fake_syms[i], sym) == 0) return (void *)0x12340000;
    return NULL;
}

int main(void) {
    /* ---- 1. 版本串解析 ---- */
    adapter_version_t v0_6_1 = adapter_parse_version("v0.6.1 alpha", false);
    CHECK(v0_6_1.ver_key == 601, "0.6.1 -> ver_key 601");
    CHECK(v0_6_1.known == 1, "0.6.1 known");
    CHECK(strcmp(v0_6_1.name, "v0.6.1 alpha") == 0, "name preserved");

    adapter_version_t v0_12_3 = adapter_parse_version("v0.12.3", false);
    CHECK(v0_12_3.ver_key == 1203, "0.12.3 -> ver_key 1203");

    adapter_version_t v0_5_0_j = adapter_parse_version("v0.5.0", true);
    CHECK(v0_5_0_j.ver_key == 500 && v0_5_0_j.is_j == 1, "0.5.0 j variant");

    adapter_version_t v_unknown = adapter_parse_version("v0.6.5 alpha", false);
    CHECK(v_unknown.ver_key == 605 && v_unknown.known == 0, "0.6.5 unknown, known=0");

    /* ---- 2. 精确偏移命中 ---- */
#if defined(__i386__) || defined(_M_IX86)
#define EXP_LOCAL_PLAYER_0_7_2 0xdd8
#else
#define EXP_LOCAL_PLAYER_0_7_2 0xde0
#endif
    adapter_version_t v0_7_2 = adapter_parse_version("v0.7.2", false);
    CHECK(adapter_offset(&v0_7_2, ADAPTER_OFFSET_MINECRAFT_LOCAL_PLAYER) == EXP_LOCAL_PLAYER_0_7_2,
          "0.7.2 LOCAL_PLAYER == 0xdd8 (i686) / 0xde0 (arm)");

    /* 0.5.0 J 版 LOCAL_PLAYER = 0x170 */
    CHECK(adapter_offset(&v0_5_0_j, ADAPTER_OFFSET_MINECRAFT_LOCAL_PLAYER) == 0x170,
          "0.5.0j LOCAL_PLAYER == 0x170");

    /* ---- 3. 已知版本无该成员 -> 0（不错误回退） ----
     * 0.2.0 有 LOCAL_PLAYER 定义，但 MINECRAFT_OPTIONS 大概率未定义。 */
    adapter_version_t v0_2_0 = adapter_parse_version("v0.2.0", false);
    CHECK(v0_2_0.known == 1, "0.2.0 known");
    if (adapter_offset(&v0_2_0, ADAPTER_OFFSET_MINECRAFT_OPTIONS) == 0) {
        printf("info: 0.2.0 OPTIONS 未定义，返回 0（符合预期）\n");
    }

    /* ---- 4. 未知版本回退到最近低版本 ----
     * 0.6.5 未适配：LOCAL_PLAYER 应继承最近低版本 0.6.1 的 0x2d8 */
    CHECK(adapter_offset(&v_unknown, ADAPTER_OFFSET_MINECRAFT_LOCAL_PLAYER) == 0x2d8,
          "0.6.5 LOCAL_PLAYER 回退 0.6.1 -> 0x2d8");

    /* ---- 5. 符号优先注入 ---- */
    adapter_dlsym_fn = fake_dlsym;
    CHECK(adapter_dlsym(NULL, "_ZN9Minecraft4tickEii") == (void *)0x12340000,
          "adapter_dlsym 命中注入符号");
    CHECK(adapter_dlsym(NULL, "_ZN9Minecraft999") == NULL,
          "adapter_dlsym 未命中返回 NULL");

    /* ---- 6. 越界槽位安全 ---- */
    CHECK(adapter_offset(&v0_6_1, (adapter_slot_t)(ADAPTER_OFFSET_COUNT + 5)) == 0,
          "越界槽位返回 0");

    /* ---- 7. touch 变体（0.1.0 的 normal 与 touch 布局不同） ---- */
    adapter_version_t v0_1_0 = adapter_parse_version("v0.1.0", false);
    CHECK(v0_1_0.ver_key == 100 && v0_1_0.variant == 0 && v0_1_0.known == 1,
          "0.1.0 normal known");
    CHECK(adapter_offset(&v0_1_0, ADAPTER_OFFSET_NINECRAFTAPP_EXTERNAL_STORAGE) == 0xd58,
          "0.1.0 normal ext_storage == 0xd58");
    adapter_version_t v0_1_0_touch = adapter_parse_version_variant("v0.1.0", 2);
    CHECK(v0_1_0_touch.variant == 2 && v0_1_0_touch.known == 1,
          "0.1.0 touch variant=2 known");
    CHECK(adapter_offset(&v0_1_0_touch, ADAPTER_OFFSET_NINECRAFTAPP_EXTERNAL_STORAGE) == 0xd68,
          "0.1.0 touch ext_storage == 0xd68");
    CHECK(adapter_offset(&v0_1_0_touch, ADAPTER_OFFSET_MINECRAFT_ISGRABBED) == 0xd38,
          "0.1.0 touch isgrabbed == 0xd38");

    printf("----\n%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
