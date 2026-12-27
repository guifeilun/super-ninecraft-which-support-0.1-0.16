#include <ninecraft/minecraft.h>
#include <ancmp/android_dlfcn.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <ninecraft/version_ids.h>
#include <ninecraft/adapter.h>

/* 数据驱动的版本适配对象（由 main.c 的 detect_version 填充） */
extern adapter_version_t g_adapter_version;

minecraft_level_generated_t minecraft_level_generated = NULL;
minecraft_tick_t minecraft_tick = NULL;
minecraft_is_level_generated_t minecraft_is_level_generated = NULL;
command_server_deconstruct_t command_server_deconstruct = NULL;
command_server_construct_t command_server_construct = NULL;
command_server_init_t command_server_init = NULL;
start_menu_screen_construct_t start_menu_screen_construct = NULL;
player_renderer_render_name_t player_renderer_render_name = NULL;
textures_load_and_bind_texture_t textures_load_and_bind_texture = NULL;
gui_component_blit_t gui_component_blit = NULL;
screen_render_dirt_background_t screen_render_dirt_background = NULL;
ninecraft_app_construct_t ninecraft_app_construct = NULL;
ninecraft_app_construct_2_t ninecraft_app_construct_2 = NULL;
ninecraft_app_init_t ninecraft_app_init = NULL;
app_init_t app_init = NULL;
minecraft_set_size_t minecraft_set_size = NULL;
ninecraft_app_update_t ninecraft_app_update = NULL;
ninecraft_app_handle_back_t ninecraft_app_handle_back = NULL;
minecraft_client_set_size_t minecraft_client_set_size = NULL;
minecraft_client_handle_back_t minecraft_client_handle_back = NULL;
minecraft_update_t minecraft_update = NULL;
minecraftclient_update_t minecraftclient_update = NULL;
minecraft_client_construct_t minecraft_client_construct = NULL;
minecraft_client_init_t minecraft_client_init = NULL;
app_platform_construct_t app_platform_construct = NULL;
screen_construct_t screen_construct = NULL;
minecraft_set_screen_t minecraft_set_screen = NULL;
raknet_instance_send_packet_t raknet_instance_send_packet = NULL;
raknet_rakstring_assign_t raknet_rakstring_assign = NULL;
minecraft_packets_create_packet_t minecraft_packets_create_packet = NULL;
server_side_network_handler_get_player_t server_side_network_handler_get_player = NULL;
server_side_network_handler_redistribute_packet_t server_side_network_handler_redistribute_packet = NULL;
chat_packet_deconstruct_t chat_packet_deconstruct = NULL;
message_packet_deconstruct_t message_packet_deconstruct = NULL;
raknet_instance_is_server_t raknet_instance_is_server = NULL;
gui_add_message_t gui_add_message = NULL;
options_set_key_t options_set_key = NULL;
minecraft_client_get_options_t minecraft_client_get_options = NULL;
minecraft_client_get_local_player_t minecraft_client_get_local_player = NULL;
gui_component_fill_t gui_component_fill = NULL;

void gui_component_draw_rect(void *gui_component, int x1, int y1, int x2, int y2, int color, int thickness) {
    if (gui_component_fill) {
        gui_component_fill(gui_component, x1, y1, x2, y1 + thickness, color);
        gui_component_fill(gui_component, x1, y2 - thickness, x2, y2, color);
        gui_component_fill(gui_component, x1, y1, x1 + thickness, y2, color);
        gui_component_fill(gui_component, x2 - thickness, y1, x2, y2, color);
    }
}

void *minecraft_get_options(void *minecraft, int version_id) {
    uintptr_t off;
    (void)version_id;

    /* 0.10.0+：Options 对象改用 MinecraftClient::getOptions() 符号获取 */
    if (g_adapter_version.ver_key >= 1000) {
        return minecraft_client_get_options
            ? (void *)minecraft_client_get_options(minecraft) : NULL;
    }
    /* 0.5.0-0.9.5：Options 是 Minecraft 类内的结构体成员，按数据表偏移取 */
    off = adapter_offset(&g_adapter_version, ADAPTER_OFFSET_MINECRAFT_OPTIONS);
    return off ? (void *)((char *)minecraft + off) : NULL;
}

uintptr_t get_ninecraftapp_external_storage_offset(int version_id) {
    adapter_slot_t slot;
    (void)version_id;
    /* 0.10.0+ 结构体换成 MinecraftClient，槽位随之切换（数据驱动） */
    slot = (g_adapter_version.ver_key >= 1000)
        ? ADAPTER_OFFSET_MINECRAFTCLIENT_EXTERNAL_STORAGE
        : ADAPTER_OFFSET_NINECRAFTAPP_EXTERNAL_STORAGE;
    return adapter_offset(&g_adapter_version, slot);
}

uintptr_t get_ninecraftapp_internal_storage_offset(int version_id) {
    adapter_slot_t slot;
    (void)version_id;
    slot = (g_adapter_version.ver_key >= 1000)
        ? ADAPTER_OFFSET_MINECRAFTCLIENT_INTERNAL_STORAGE
        : ADAPTER_OFFSET_NINECRAFTAPP_INTERNAL_STORAGE;
    return adapter_offset(&g_adapter_version, slot);
}

void minecraft_setup_hooks(void *handle) {
    minecraft_level_generated = (minecraft_level_generated_t)android_dlsym(handle, "_ZN9Minecraft15_levelGeneratedEv");
    minecraft_tick = (minecraft_tick_t)android_dlsym(handle, "_ZN9Minecraft4tickEii");
    minecraft_is_level_generated = (minecraft_is_level_generated_t)android_dlsym(handle, "_ZN9Minecraft16isLevelGeneratedEv");
    command_server_deconstruct = (command_server_deconstruct_t)android_dlsym(handle, "_ZN13CommandServerD2Ev");
    command_server_construct = (command_server_construct_t)android_dlsym(handle, "_ZN13CommandServerC2EP9Minecraft");
    command_server_init = (command_server_init_t)android_dlsym(handle, "_ZN13CommandServer4initEs");
    start_menu_screen_construct = (start_menu_screen_construct_t)android_dlsym(handle, "_ZN15StartMenuScreenC1Ev");
    player_renderer_render_name = (player_renderer_render_name_t)android_dlsym(handle, "_ZN14PlayerRenderer10renderNameEP3Mobfff");
    textures_load_and_bind_texture = (textures_load_and_bind_texture_t)android_dlsym(handle, "_ZN8Textures18loadAndBindTextureERKSs");
    gui_component_blit = (gui_component_blit_t)android_dlsym(handle, "_ZN12GuiComponent4blitEiiiiiiii");
    screen_render_dirt_background = (screen_render_dirt_background_t)android_dlsym(handle, "_ZN6Screen20renderDirtBackgroundEi");
    ninecraft_app_construct = (ninecraft_app_construct_t)android_dlsym(handle, "_ZN12NinecraftAppC2Ev");
    ninecraft_app_construct_2 = (ninecraft_app_construct_2_t)android_dlsym(handle, "_ZN12NinecraftAppC2EiPPc");
    ninecraft_app_init = (ninecraft_app_init_t)android_dlsym(handle, "_ZN12NinecraftApp4initEv");
    app_init = (app_init_t)android_dlsym(handle, "_ZN3App4initER10AppContext");
    minecraft_set_size = (minecraft_set_size_t)android_dlsym(handle, "_ZN9Minecraft7setSizeEii");
    ninecraft_app_update = (ninecraft_app_update_t)android_dlsym(handle, "_ZN12NinecraftApp6updateEv");
    ninecraft_app_handle_back = (ninecraft_app_handle_back_t)android_dlsym(handle, "_ZN12NinecraftApp10handleBackEb");
    minecraft_client_set_size = (minecraft_client_set_size_t)android_dlsym(handle, "_ZN15MinecraftClient7setSizeEiif");
    minecraft_client_handle_back = (minecraft_client_handle_back_t)android_dlsym(handle, "_ZN15MinecraftClient10handleBackEb");
    minecraft_update = (minecraft_update_t)android_dlsym(handle, "_ZN9Minecraft6updateEv");
    minecraftclient_update = (minecraftclient_update_t)android_dlsym(handle, "_ZN15MinecraftClient6updateEv");
    minecraft_client_construct = (minecraft_client_construct_t)android_dlsym(handle, "_ZN15MinecraftClientC2EiPPc");
    minecraft_client_init = (minecraft_client_init_t)android_dlsym(handle, "_ZN15MinecraftClient4initEv");
    app_platform_construct = (app_platform_construct_t)android_dlsym(handle, "_ZN11AppPlatformC2Ev");
    screen_construct = (screen_construct_t)android_dlsym(handle, "_ZN6ScreenC2Ev");
    minecraft_set_screen = (minecraft_set_screen_t)android_dlsym(handle, "_ZN9Minecraft9setScreenEP6Screen");
    raknet_instance_send_packet = (raknet_instance_send_packet_t)android_dlsym(handle, "_ZN14RakNetInstance4sendEP6Packet");
    raknet_rakstring_assign = (raknet_rakstring_assign_t)android_dlsym(handle, "_ZN6RakNet9RakString6AssignEPKc");
    minecraft_packets_create_packet = (minecraft_packets_create_packet_t)android_dlsym(handle, "_ZN16MinecraftPackets12createPacketEi");
    server_side_network_handler_get_player = (server_side_network_handler_get_player_t)android_dlsym(handle, "_ZN24ServerSideNetworkHandler9getPlayerERKN6RakNet10RakNetGUIDE");
    server_side_network_handler_redistribute_packet = (server_side_network_handler_redistribute_packet_t)android_dlsym(handle, "_ZN24ServerSideNetworkHandler18redistributePacketEP6PacketRKN6RakNet10RakNetGUIDE");
    chat_packet_deconstruct = (chat_packet_deconstruct_t)android_dlsym(handle, "_ZN10ChatPacketD0Ev");
    message_packet_deconstruct = (message_packet_deconstruct_t)android_dlsym(handle, "_ZN13MessagePacketD0Ev");
    raknet_instance_is_server = (raknet_instance_is_server_t)android_dlsym(handle, "_ZN14RakNetInstance8isServerEv");
    gui_add_message = (gui_add_message_t)android_dlsym(handle, "_ZN3Gui10addMessageERKSs");
    options_set_key = (options_set_key_t)android_dlsym(handle, "_ZN7Options6setKeyEii");
    minecraft_client_get_options = (minecraft_client_get_options_t)android_dlsym(handle, "_ZN15MinecraftClient10getOptionsEv");
    minecraft_client_get_local_player = (minecraft_client_get_local_player_t)android_dlsym(handle, "_ZN15MinecraftClient14getLocalPlayerEv");
    gui_component_fill = (gui_component_fill_t)android_dlsym(handle, "_ZN12GuiComponent4fillEiiiii");
    if (getenv("NINE_SYMPROBE")) {
        printf("hooks: client_ctor=%p app_init=%p client_init=%p app_upd=%p\n",
               (void *)minecraft_client_construct, (void *)app_init,
               (void *)minecraft_client_init, (void *)minecraft_update);
        fflush(stdout);
    }
}