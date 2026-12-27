#include <ninecraft/AppPlatform_linux.h>
#include <stdlib.h>
#include <errno.h>
#include <stdio.h>
#include <ninecraft/android/android_alloc.h>
#include <ninecraft/version_ids.h>
#include <ninecraft/audio/sound_repository.h>
#include <ninecraft/audio/audio_engine.h>
#include <ninecraft/utils.h>
#include <stb_image.h>
#include <ninecraft/gfx/gles_compat.h>
#include <SDL.h>
#ifdef _WIN32
#include <direct.h>
#define popen _popen
#define pclose	_pclose
#else
#include <unistd.h>
#endif
#include <ninecraft/game_parameters.h>
#include <ancmp/android_dlfcn.h>

int current_dialog_id = -1;

extern struct SDL_Window *_window;
int status = -1;
ninecraft_options_t platform_options = {
    .options = NULL,
    .length = 0,
    .capasity = 0
};
bool is_keyboard_visible = false;

void *app_platform_vtable_0_1_0[] = {
    (void *)AppPlatform_linux$saveScreenshot,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$loadTextureOld),
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getOptionStrings),
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish
};

void *app_platform_vtable_0_1_0_touch[] = {
    (void *)AppPlatform_linux$saveScreenshot,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$loadTextureOld),
    (void *)AppPlatform_linux$playSound,
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getOptionStrings),
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish,
    (void *)AppPlatform_linux$isTouchscreen,
    (void *)AppPlatform_linux$vibrate
};

void *app_platform_vtable_0_1_1[] = {
    (void *)AppPlatform_linux$saveScreenshot,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$loadTextureOld),
    (void *)AppPlatform_linux$playSound,
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getOptionStrings),
    (void *)AppPlatform_linux$isPowerVR,
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish,
    (void *)AppPlatform_linux$isTouchscreen,
    (void *)AppPlatform_linux$vibrate
};

void *app_platform_vtable_0_1_3[] = {
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$saveScreenshot,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$loadTexture),
    (void *)AppPlatform_linux$playSound,
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)AppPlatform_linux$getPixelsPerMillimeter,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getOptionStrings),
    (void *)AppPlatform_linux$isPowerVR,
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish,
    (void *)AppPlatform_linux$isTouchscreen,
    (void *)AppPlatform_linux$vibrate
};

void *app_platform_vtable_0_3_0[] = {
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$saveScreenshot,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$loadTexture),
    (void *)AppPlatform_linux$playSound,
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$readAssetFile),
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)AppPlatform_linux$getPixelsPerMillimeter,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getOptionStrings),
    (void *)AppPlatform_linux$isPowerVR,
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish,
    (void *)AppPlatform_linux$isTouchscreen,
    (void *)AppPlatform_linux$vibrate
};

void *app_platform_vtable_0_3_2[] = {
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$saveScreenshot,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$loadTexture),
    (void *)AppPlatform_linux$playSound,
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$readAssetFile),
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)AppPlatform_linux$getPixelsPerMillimeter,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getOptionStrings),
    (void *)AppPlatform_linux$isPowerVR,
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish,
    (void *)AppPlatform_linux$isTouchscreen,
    (void *)AppPlatform_linux$vibrate,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getPlatformStringVar)
};

void *app_platform_vtable_0_4_0[] = {
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$saveScreenshot,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$loadTexture),
    (void *)AppPlatform_linux$playSound,
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$readAssetFile),
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)AppPlatform_linux$getPixelsPerMillimeter,
    (void *)AppPlatform_linux$isNetworkEnabled,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getOptionStrings),
    (void *)AppPlatform_linux$isPowerVR,
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish,
    (void *)AppPlatform_linux$isTouchscreen,
    (void *)AppPlatform_linux$vibrate,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getPlatformStringVar)
};

void *app_platform_vtable_0_6_0[] = {
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$saveScreenshot,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$loadTexture),
    (void *)AppPlatform_linux$playSound,
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$readAssetFile),
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)AppPlatform_linux$getPixelsPerMillimeter,
    (void *)AppPlatform_linux$isNetworkEnabled,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getOptionStrings),
    (void *)AppPlatform_linux$isPowerVR,
    (void *)AppPlatform_linux$getKeyFromKeyCode,
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish,
    (void *)AppPlatform_linux$isTouchscreen,
    (void *)AppPlatform_linux$vibrate,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getPlatformStringVar),
    (void *)AppPlatform_linux$showKeyboard,
    (void *)AppPlatform_linux$hideKeyboard,
    (void *)AppPlatform_linux$isKeyboardVisible,
    (void *)AppPlatform_linux$showKeyboard2
};

void *app_platform_vtable_0_7_0[] = {
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$saveScreenshot,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$loadTexture),
    (void *)AppPlatform_linux$playSound,
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$readAssetFile),
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)AppPlatform_linux$getPixelsPerMillimeter,
    (void *)AppPlatform_linux$isNetworkEnabled,
    (void *)AppPlatform_linux$openLoginWindow,
    (void *)AppPlatform_linux$isPowerVR,
    (void *)AppPlatform_linux$getKeyFromKeyCode,
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish,
    (void *)AppPlatform_linux$supportsTouchscreen,
    (void *)AppPlatform_linux$supportsVibration,
    (void *)AppPlatform_linux$vibrate,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getPlatformStringVar),
    (void *)AppPlatform_linux$showKeyboard,
    (void *)AppPlatform_linux$hideKeyboard,
    (void *)AppPlatform_linux$isKeyboardVisible,
    (void *)AppPlatform_linux$getSessionIDAndRefreshToken,
    (void *)AppPlatform_linux$setSessionIDAndRefreshToken,
    (void *)AppPlatform_linux$clearSessionIDAndRefreshToken,
    (void *)AppPlatform_linux$showKeyboard2,
    (void *)AppPlatform_linux$webRequest,
    (void *)AppPlatform_linux$getWebRequestStatus,
    (void *)AppPlatform_linux$getWebRequestContent,
    (void *)AppPlatform_linux$abortWebRequest
};

void *app_platform_vtable_0_7_2[] = {
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$saveScreenshot,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$loadTexture),
    (void *)AppPlatform_linux$playSound,
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$readAssetFile),
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)AppPlatform_linux$getPixelsPerMillimeter,
    (void *)AppPlatform_linux$isNetworkEnabled,
    (void *)AppPlatform_linux$openLoginWindow,
    (void *)AppPlatform_linux$isPowerVR,
    (void *)AppPlatform_linux$getKeyFromKeyCode,
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish,
    (void *)AppPlatform_linux$supportsTouchscreen,
    (void *)AppPlatform_linux$supportsVibration,
    (void *)AppPlatform_linux$vibrate,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getPlatformStringVar),
    (void *)AppPlatform_linux$showKeyboard,
    (void *)AppPlatform_linux$hideKeyboard,
    (void *)AppPlatform_linux$isKeyboardVisible,
    (void *)AppPlatform_linux$getSessionIDAndRefreshToken,
    (void *)AppPlatform_linux$setSessionIDAndRefreshToken,
    (void *)AppPlatform_linux$clearSessionIDAndRefreshToken,
    (void *)AppPlatform_linux$initWithActivity,
    (void *)AppPlatform_linux$showKeyboard2,
    (void *)AppPlatform_linux$webRequest,
    (void *)AppPlatform_linux$getWebRequestStatus,
    (void *)AppPlatform_linux$getWebRequestContent,
    (void *)AppPlatform_linux$abortWebRequest
};

void *app_platform_vtable_0_7_3[] = {
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$saveScreenshot,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$loadTexture),
    (void *)AppPlatform_linux$playSound,
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$readAssetFile),
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)AppPlatform_linux$getPixelsPerMillimeter,
    (void *)AppPlatform_linux$isNetworkEnabled,
    (void *)AppPlatform_linux$openLoginWindow,
    (void *)AppPlatform_linux$isPowerVR,
    (void *)AppPlatform_linux$getKeyFromKeyCode,
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish,
    (void *)AppPlatform_linux$supportsTouchscreen,
    (void *)AppPlatform_linux$supportsVibration,
    (void *)AppPlatform_linux$vibrate,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getPlatformStringVar),
    (void *)AppPlatform_linux$showKeyboard,
    (void *)AppPlatform_linux$hideKeyboard,
    (void *)AppPlatform_linux$isKeyboardVisible,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getLoginInformation),
    (void *)AppPlatform_linux$setLoginInformation,
    (void *)AppPlatform_linux$clearSessionIDAndRefreshToken,
    (void *)AppPlatform_linux$statsTrackData,
    (void *)AppPlatform_linux$updateStatsUserData,
    (void *)AppPlatform_linux$initWithActivity,
    (void *)AppPlatform_linux$showKeyboard2,
    (void *)AppPlatform_linux$webRequest,
    (void *)AppPlatform_linux$getWebRequestStatus,
    (void *)AppPlatform_linux$getWebRequestContent,
    (void *)AppPlatform_linux$abortWebRequest
};

void *app_platform_vtable_0_8_0[] = {
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$saveScreenshot,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getImagePath),
    (void *)AppPlatform_linux$loadPNG,
    (void *)AppPlatform_linux$loadTGA,
    (void *)AppPlatform_linux$playSound,
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$readAssetFile),
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)AppPlatform_linux$getPixelsPerMillimeter,
    (void *)AppPlatform_linux$isNetworkEnabled,
    (void *)AppPlatform_linux$openLoginWindow,
    (void *)AppPlatform_linux$isPowerVR,
    (void *)AppPlatform_linux$getKeyFromKeyCode,
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish,
    (void *)AppPlatform_linux$supportsTouchscreen,
    (void *)AppPlatform_linux$hasIDEProfiler,
    (void *)AppPlatform_linux$supportsVibration,
    (void *)AppPlatform_linux$vibrate,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getPlatformStringVar),
    (void *)AppPlatform_linux$showKeyboard,
    (void *)AppPlatform_linux$hideKeyboard,
    (void *)AppPlatform_linux$updateTextBoxText,
    (void *)AppPlatform_linux$isKeyboardVisible,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getLoginInformation),
    (void *)AppPlatform_linux$setLoginInformation,
    (void *)AppPlatform_linux$clearSessionIDAndRefreshToken,
    (void *)AppPlatform_linux$statsTrackData,
    (void *)AppPlatform_linux$updateStatsUserData,
    (void *)AppPlatform_linux$initWithActivity,
    (void *)AppPlatform_linux$webRequest,
    (void *)AppPlatform_linux$getWebRequestStatus,
    (void *)AppPlatform_linux$getWebRequestContent,
    (void *)AppPlatform_linux$abortWebRequest
};

void *app_platform_vtable_0_9_0[] = {
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$saveScreenshot,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getImagePath),
    (void *)AppPlatform_linux$loadPNG_0_9_0,
    (void *)AppPlatform_linux$loadTGA_0_9_0,
    (void *)AppPlatform_linux$playSound,
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$readAssetFile_0_9_0),
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)AppPlatform_linux$getPixelsPerMillimeter,
    (void *)AppPlatform_linux$isNetworkEnabled,
    (void *)AppPlatform_linux$openLoginWindow,
    (void *)AppPlatform_linux$isPowerVR,
    (void *)AppPlatform_linux$getKeyFromKeyCode,
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish,
    (void *)AppPlatform_linux$supportsTouchscreen,
    (void *)AppPlatform_linux$hasIDEProfiler,
    (void *)AppPlatform_linux$supportsVibration,
    (void *)AppPlatform_linux$vibrate,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getPlatformStringVar),
    (void *)AppPlatform_linux$showKeyboard,
    (void *)AppPlatform_linux$hideKeyboard,
    (void *)AppPlatform_linux$updateTextBoxText,
    (void *)AppPlatform_linux$isKeyboardVisible,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getLoginInformation),
    (void *)AppPlatform_linux$setLoginInformation,
    (void *)AppPlatform_linux$clearSessionIDAndRefreshToken,
    (void *)AppPlatform_linux$statsTrackData,
    (void *)AppPlatform_linux$updateStatsUserData,
    (void *)AppPlatform_linux$getAvailableMemory,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getBroadcastAddresses),
    (void *)AppPlatform_linux$initWithActivity,
    (void *)AppPlatform_linux$shareOpenGLContext,
    (void *)AppPlatform_linux$webRequest,
    (void *)AppPlatform_linux$getWebRequestStatus,
    (void *)AppPlatform_linux$getWebRequestContent,
    (void *)AppPlatform_linux$abortWebRequest,
    (void *)AppPlatform_linux$getTotalMemory
};

void *app_platform_vtable_0_10_0[] = {
    (void *)AppPlatform_linux$destroy,
    (void *)AppPlatform_linux$destroy,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getImagePath),
    (void *)AppPlatform_linux$loadPNG_0_9_0,
    (void *)AppPlatform_linux$loadTGA_0_9_0,
    (void *)AppPlatform_linux$playSound,
    (void *)AppPlatform_linux$showDialog,
    (void *)AppPlatform_linux$createUserInput,
    (void *)AppPlatform_linux$getUserInputStatus,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getUserInput),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString),
    (void *)AppPlatform_linux$checkLicense,
    (void *)AppPlatform_linux$hasBuyButtonWhenInvalidLicense,
    (void *)AppPlatform_linux$saveImage,
    (void *)AppPlatform_linux$uploadPlatformDependentData,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$readAssetFile_0_9_0),
    (void *)AppPlatform_linux$_tick,
    (void *)AppPlatform_linux$getScreenWidth,
    (void *)AppPlatform_linux$getScreenHeight,
    (void *)AppPlatform_linux$getPixelsPerMillimeter,
    (void *)AppPlatform_linux$isNetworkEnabled,
    (void *)AppPlatform_linux$openLoginWindow,
    (void *)AppPlatform_linux$isPowerVR,
    (void *)AppPlatform_linux$getKeyFromKeyCode,
    (void *)AppPlatform_linux$buyGame,
    (void *)AppPlatform_linux$finish,
    (void *)AppPlatform_linux$swapBuffers,
    (void *)AppPlatform_linux$supportsTouchscreen,
    (void *)AppPlatform_linux$hasIDEProfiler,
    (void *)AppPlatform_linux$supportsVibration,
    (void *)AppPlatform_linux$vibrate,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getPlatformStringVar),
    (void *)AppPlatform_linux$showKeyboard,
    (void *)AppPlatform_linux$hideKeyboard,
    (void *)AppPlatform_linux$updateTextBoxText,
    (void *)AppPlatform_linux$isKeyboardVisible,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getLoginInformation),
    (void *)AppPlatform_linux$setLoginInformation,
    (void *)AppPlatform_linux$clearSessionIDAndRefreshToken,
    (void *)AppPlatform_linux$statsTrackData,
    (void *)AppPlatform_linux$captureScreen,
    (void *)AppPlatform_linux$getAvailableMemory,
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getBroadcastAddresses),
    (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getModelName),
    (void *)AppPlatform_linux$initWithActivity,
    (void *)AppPlatform_linux$webRequest,
    (void *)AppPlatform_linux$getWebRequestStatus,
    (void *)AppPlatform_linux$getWebRequestContent,
    (void *)AppPlatform_linux$abortWebRequest,
    (void *)AppPlatform_linux$updateStatsUserData,
};

void AppPlatform_linux$saveImage(AppPlatform_linux *app_platform, android_string_t *resource_path, android_string_t *pixels, int width, int height) {
    //puts("debug: AppPlatform_linux::saveImage");
}

void AppPlatform_linux$swapBuffers(AppPlatform_linux *app_platform) {
    /* liveness probe: a version that reaches its render loop bumps this */
    static unsigned frames;
    (void)app_platform;
    if (getenv("NINE_TICK") && (++frames % 60u) == 0u) {
        printf("tick: swap %u\n", frames);
        fflush(stdout);
    }
}

SYSV_WRAPPER(AppPlatform_linux$getModelName, 2)
void AppPlatform_linux$getModelName(android_string_t *ret, AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getModelName");
    android_string_cstr(ret, "Linux");
}

void AppPlatform_linux$captureScreen(AppPlatform_linux *app_platform, int width, int height, bool do_capture) {
    //puts("debug: AppPlatform_linux::captureScreen");
}

int AppPlatform_linux$shareOpenGLContext(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::shareOpenGLContext");
    return 1;
}

SYSV_WRAPPER(AppPlatform_linux$getBroadcastAddresses, 2)
void AppPlatform_linux$getBroadcastAddresses(android_vector_t *ret, AppPlatform_linux *app_platform) {
    android_vector_t out;
    out._M_start = 0;
    out._M_finish = 0;
    out._M_end_of_storage = 0;
    /* "0.0.0.0:19132" is an address nothing can be sent to (sendto fails once
       a second) and it also hands the engine a std::string it then owns, which
       is a needless ownership edge on the level load path.  Report "no LAN
       interfaces" instead; single player does not need any.  NINE_LAN=1 puts
       the old single fake entry back for debugging. */
    if (getenv("NINE_LAN")) {
        android_string_t str;
        android_string_cstr(&str, "0.0.0.0:19132");
        android_vector_push_back(&out, &str, android_string_tsize());
    }
    *ret = out;
}

uint64_t AppPlatform_linux$getAvailableMemory(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getAvailableMemory");
    return 120586240 * 5;
}

uint64_t AppPlatform_linux$getTotalMemory(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getTotalMemory");
    return 1024 * 1024 * 1024;
}

void AppPlatform_linux$updateTextBoxText(AppPlatform_linux *app_platform, android_string_t *text) {
    //puts("debug: AppPlatform_linux::updateTextBoxText");
}

bool AppPlatform_linux$hasIDEProfiler(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::hasIDEProfiler");
    return false;
}

void AppPlatform_linux$loadTGA(AppPlatform_linux *app_platform, image_data_t *image, android_string_t *resource_path, bool alpha) {
    //puts("debug: AppPlatform_linux::loadTGA");
    int channels;
    image->pixels = stbi_load(android_string_to_str(resource_path), &image->width, &image->height, &channels, 0);
}

/* 0.14.0/0.14.1 hand the texture loaders a bare asset name ("terrain-atlas.tga")
   instead of the absolute path the newer builds pass, so the open has to be
   resolved against the asset tree, the same order AppPlatform::readAssetFile
   uses.  Returns `name` unchanged when it already opens. */
static const char *nc_asset_path(const char *name, char *buf, int cap) {
    FILE *f;
    if (!name || !name[0]) return name;
    f = fopen(name, "rb");
    if (f) { fclose(f); return name; }
    {
        /* 0.14.0/0.14.1 name textures by bare file name and expect the platform
           to know they live under images/, so try that root first. */
        static const char *const roots[] = {
            "/assets/images/", "/assets/",
            "/overrides/assets/images/", "/overrides/assets/",
            "/global_overrides/assets/images/", "/global_overrides/assets/"
        };
        int i;
        for (i = 0; i < (int)(sizeof(roots) / sizeof(roots[0])); i++) {
            snprintf(buf, (size_t)cap, "%s%s%s", game_parameters.game_path, roots[i], name);
            f = fopen(buf, "rb");
            if (f) { fclose(f); return buf; }
            snprintf(buf, (size_t)cap, "%s%s%s", game_parameters.home_path, roots[i], name);
            f = fopen(buf, "rb");
            if (f) { fclose(f); return buf; }
        }
    }
    return name;
}

void AppPlatform_linux$loadTGA_0_9_0(AppPlatform_linux *app_platform, image_data_0_9_0_t *image, android_string_t *resource_path, bool alpha) {
    //puts("debug: AppPlatform_linux::loadTGA");
    int channels;
    int width = 0;
    int height = 0;
    const char *path_c = android_string_to_str(resource_path);
    char resolved[1024];
    path_c = nc_asset_path(path_c, resolved, (int)sizeof(resolved));
    stbi_uc *pixels = stbi_load(path_c ? path_c : "", &width, &height, &channels, 0);
    if (!pixels || width <= 0 || height <= 0) {
        if (getenv("NINE_ASSETDBG")) {
            printf("loadTGA: failed [%s]\n", path_c ? path_c : "(null)");
            fflush(stdout);
        }
        image->width = 0;
        image->height = 0;
        android_string_cstrl((android_string_t *)&image->pixels, "", 0);
        if (pixels) stbi_image_free(pixels);
        return;
    }
    image->width = width;
    image->height = height;
    if (getenv("NINE_ASSETDBG")) {
        printf("loadPNG: ok [%s] %dx%d bytes=%d\n", path_c ? path_c : "(null)", width, height,
               4 * width * height);
        fflush(stdout);
    }
    android_string_cstrl((android_string_t *)&image->pixels, (char *)pixels, 4 * width * height);
    stbi_image_free(pixels);
}
/* 0.12 - 0.13.2 declare AppPlatform_android::loadTGA as (ImageData&, string
   const&): no trailing bool/TextureLocation.  Left unhooked, the engine's JNI
   body answered with an empty ImageData and the block texture atlas was then
   registered with width 0 - BlockTextureTessellator::registerUVs indexed the
   4-byte pixel buffer with tile-sized offsets (0.13.2 fault at so+0x6ca41b,
   bad = atlas pixels + 0x6cf).  The 0.13 terrain atlas ships as a .tga, so this
   path is the one that matters for blocks. */
void AppPlatform_linux$loadTGA_0_13_0(AppPlatform_linux *app_platform, image_data_0_9_0_t *image, android_string_t *resource_path) {
    int channels = 0;
    int width = 0;
    int height = 0;
    const char *path_c = android_string_to_str(resource_path);
    char tga_resolved[1024];
    path_c = nc_asset_path(path_c, tga_resolved, (int)sizeof(tga_resolved));
    stbi_uc *pixels = stbi_load(path_c ? path_c : "", &width, &height, &channels, STBI_rgb_alpha);
    if (!pixels || width <= 0 || height <= 0) {
        static unsigned char nc_blank_tga[4] = { 0, 0, 0, 0 };
        if (getenv("NINE_ASSETDBG")) {
            printf("loadTGA: failed [%s]\n", path_c ? path_c : "(null)");
            fflush(stdout);
        }
        image->width = 1;
        image->height = 1;
        android_string_cstrl((android_string_t *)&image->pixels, (char *)nc_blank_tga, 4);
        if (pixels) stbi_image_free(pixels);
        return;
    }
    image->width = width;
    image->height = height;
    if (getenv("NINE_ASSETDBG")) {
        printf("loadTGA: ok [%s] %dx%d\n", path_c ? path_c : "(null)", width, height);
        fflush(stdout);
    }
    android_string_cstrl((android_string_t *)&image->pixels, (char *)pixels, 4 * width * height);
    stbi_image_free(pixels);
}
/* ---- 0.15+ texture loads -------------------------------------------------
   0.15 dropped ImageData for the engine's own TextureData, which owns its
   pixels and is filled by ImageUtils::loadImageFromMemory(TextureData&, char*,
   int).  Its AppPlatform_android::loadPNG/loadTGA just read the asset through
   JNI and hand the bytes to that function, so the file is read here and the
   same function does the rest.  The memory loader takes its three arguments in
   stack slots and returns with a plain `ret` (caller cleans), matching C. */
typedef void (*nc_texloadmem_t)(void *texture, char *data, int length);
static nc_texloadmem_t nc_texloadmem;

static void nc_tex_ensure_loader(void) {
    void *h;
    if (nc_texloadmem) return;
    h = android_dlopen("libminecraftpe.so", ANDROID_RTLD_LAZY);
    if (h) {
        nc_texloadmem = (nc_texloadmem_t)android_dlsym(h, "_ZN10ImageUtils19loadImageFromMemoryER11TextureDataPai");
    }
    if (!nc_texloadmem) puts("tex: ImageUtils::loadImageFromMemory not found");
}

/* 0.16 addresses textures by ResourceLocation ("font/default8") and expects the
   platform to know that a pack ships them under
   assets/resourcepacks/<pack>/client/<...>.png.  Try every layout we have seen,
   plus the extensionless -> .png/.tga promotion the engine relies on. */
static const char *nc_asset_path_layered(const char *name, char *buf, int cap) {
    static const char *const prefixes[] = {
        "assets/resourcepacks/vanilla/client/",
        "assets/resourcepacks/vanilla/client/textures/",
        "assets/resourcepacks/vanilla/",
        "assets/",
        "assets/images/",
        "overrides/assets/resourcepacks/vanilla/client/",
        "overrides/assets/",
        "global_overrides/assets/resourcepacks/vanilla/client/",
        "global_overrides/assets/"
    };
    static const char *const exts[] = { "", ".png", ".tga" };
    char base[1024];
    char candidate[1024];
    FILE *f;
    int i, j, k;
    int has_ext = 0;

    if (!name || !name[0]) return name;
    f = fopen(name, "rb");
    if (f) { fclose(f); return name; }
    for (k = (int)strlen(name) - 1; k >= 0 && name[k] != '/' && name[k] != '\\'; --k) {
        if (name[k] == '.') { has_ext = 1; break; }
    }
    for (i = 0; i < (int)(sizeof(prefixes) / sizeof(prefixes[0])); i++) {
        for (j = 0; j < (has_ext ? 1 : 3); j++) {
            snprintf(base, sizeof(base), "%s%s%s", prefixes[i], name, exts[j]);
            snprintf(candidate, (size_t)cap, "%s/%s", game_parameters.game_path, base);
            f = fopen(candidate, "rb");
            if (f) { fclose(f); snprintf(buf, (size_t)cap, "%s", candidate); return buf; }
            snprintf(candidate, (size_t)cap, "%s/%s", game_parameters.home_path, base);
            f = fopen(candidate, "rb");
            if (f) { fclose(f); snprintf(buf, (size_t)cap, "%s", candidate); return buf; }
        }
    }
    return nc_asset_path(name, buf, cap);
}

/* A handful of pack PNGs (e.g. textures/gui/newgui/newOffersIcon) are written by
   tools whose IDAT stream the engine's decoder answers with an all-black frame.
   Decode them here with stb and hand the engine a canonical re-encode of the very
   same pixels; only small images take this path so the atlas-sized sheets keep
   their original bytes (and the startup cost stays where it was). */
#define NC_PNG_NORMALISE_MAX 65536
typedef struct { unsigned char *data; size_t len; } nc_pngbuf_t;
static void nc_write_png_grow(void *ctx, void *data, int size) {
    nc_pngbuf_t *b = (nc_pngbuf_t *)ctx;
    unsigned char *grown;
    if (!b || size <= 0) return;
    grown = (unsigned char *)realloc(b->data, b->len + (size_t)size);
    if (!grown) return;
    memcpy(grown + b->len, data, (size_t)size);
    b->data = grown;
    b->len += (size_t)size;
}
static unsigned char *nc_png_sanitize(const unsigned char *data, long size, long *out_size) {
    static const unsigned char sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
    nc_pngbuf_t buf;
    int w = 0, h = 0, ch = 0;
    stbi_uc *px;
    *out_size = size;
    if (size <= 0 || size > NC_PNG_NORMALISE_MAX) return (unsigned char *)data;
    if (memcmp(data, sig, 8) != 0) return (unsigned char *)data;
    px = stbi_load_from_memory(data, (int)size, &w, &h, &ch, 4);
    if (!px || w <= 0 || h <= 0 || ch <= 0) { if (px) stbi_image_free(px); return (unsigned char *)data; }
    buf.data = NULL;
    buf.len = 0;
    if (!stbi_write_png_to_func(nc_write_png_grow, &buf, w, h, 4, px, w * 4) || !buf.data || buf.len == 0) {
        stbi_image_free(px);
        free(buf.data);
        return (unsigned char *)data;
    }
    stbi_image_free(px);
    *out_size = (long)buf.len;
    return buf.data;
}

/* The single choke point every 0.16 texture load goes through:
   ImageUtils::loadImageFromFile(TextureData&, std::string const&).  The engine
   hands it a bare ResourceLocation ("font/default8"), which is not a path, so
   resolve it against the pack tree and hand the bytes to the library's own
   decoder (ImageUtils::loadImageFromMemory). */
void AppPlatform_linux$loadImageFromFile(void *texture, android_string_t *resource_path) {
    const char *path_c;
    char resolved[1024];
    FILE *f;
    long size;
    char *data;

    nc_tex_ensure_loader();
    path_c = android_string_to_str(resource_path);
    if (getenv("NINE_ASSETDBG")) { printf("imgl: ask [%s]\n", path_c ? path_c : "(null)"); fflush(stdout); }
    path_c = nc_asset_path_layered(path_c, resolved, (int)sizeof(resolved));
    if (!path_c || !path_c[0]) return;
    f = fopen(path_c, "rb");
    if (!f) {
        if (getenv("NINE_ASSETDBG")) printf("imgl: failed [%s]\n", path_c);
        return;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) { fclose(f); return; }
    data = (char *)malloc((size_t)size);
    if (!data) { fclose(f); return; }
    if (fread(data, 1, (size_t)size, f) != (size_t)size) { free(data); fclose(f); return; }
    fclose(f);
    if (getenv("NINE_ASSETDBG")) printf("imgl: ok [%s] %ld bytes\n", path_c, size);
    if (nc_texloadmem) {
        long sane_size = size;
        unsigned char *sane = nc_png_sanitize((const unsigned char *)data, size, &sane_size);
        nc_texloadmem(texture, (char *)sane, (int)sane_size);
        if (sane != (unsigned char *)data) free(sane);
    }
    free(data);
}

/* Text/JSON resources go through Resource::load(ResourceLocation const&,
   std::string&) on 0.16+, whose pack lookup cannot see a Windows directory.
   Resolve the location against the pack tree ourselves and fill the caller's
   std::string with the bytes (empty when the file is absent, so the engine's
   optional-resource paths stay happy). */
static void gnustl_string_set(char *out, const char *data, size_t len);
void nc_string_set(void *out, const char *data, size_t len) {
    gnustl_string_set((char *)out, data ? data : "", data ? len : 0);
}

/* AppPlatform's first virtual after the destructor pair: 0.16 asks it for the
   dataset root and feeds the answer straight into ResourcePackManager. */
void AppPlatform_linux$getAssetRoot(char *ret) {
    if (getenv("NINE_SLOT2")) { printf("slot2: asked\n"); fflush(stdout); }
    nc_string_set(ret, "file:///android_asset/", 22);
}

int nc_resource_read_text(void *out_string, const char *name) {
    char resolved[1024];
    const char *path_c;
    FILE *f;
    long size;
    char *buf;

    if (!name || !name[0]) {
        gnustl_string_set((char *)out_string, "", 0);
        return 0;
    }
    path_c = nc_asset_path_layered(name, resolved, (int)sizeof(resolved));
    if (!path_c || !path_c[0]) {
        gnustl_string_set((char *)out_string, "", 0);
        return 0;
    }
    f = fopen(path_c, "rb");
    if (!f) {
        if (getenv("NINE_ASSETDBG")) printf("res: missing [%s]\n", path_c);
        gnustl_string_set((char *)out_string, "", 0);
        return 0;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) {
        fclose(f);
        gnustl_string_set((char *)out_string, "", 0);
        return 0;
    }
    buf = (char *)malloc((size_t)size + 1);
    if (!buf) { fclose(f); return 0; }
    if (fread(buf, 1, (size_t)size, f) != (size_t)size) {
        fclose(f); free(buf); return 0;
    }
    buf[size] = '\0';
    fclose(f);
    if (getenv("NINE_ASSETDBG")) printf("res: ok [%s] %ld bytes\n", path_c, size);
    gnustl_string_set((char *)out_string, buf, (size_t)size);
    free(buf);
    return 1;
}

void AppPlatform_linux$loadTextureFile(AppPlatform_linux *app_platform, void *texture, android_string_t *resource_path) {    const char *path_c;
    char resolved[1024];
    FILE *f;
    long size;
    char *data;
    (void)app_platform;
    nc_tex_ensure_loader();
    path_c = android_string_to_str(resource_path);
    path_c = nc_asset_path_layered(path_c, resolved, (int)sizeof(resolved));
    if (!path_c || !path_c[0] || !nc_texloadmem) return;
    f = fopen(path_c, "rb");
    if (!f) {
        if (getenv("NINE_ASSETDBG")) printf("texload: failed [%s]\n", path_c);
        return;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) { fclose(f); return; }
    data = (char *)malloc((size_t)size);
    if (!data) { fclose(f); return; }
    if (fread(data, 1, (size_t)size, f) != (size_t)size) {
        free(data); fclose(f); return;
    }
    fclose(f);
    if (getenv("NINE_ASSETDBG")) {
        printf("texload: ok [%s] %ld bytes\n", path_c, size);
        fflush(stdout);
    }
    {
        long sane_size = size;
        unsigned char *sane = nc_png_sanitize((const unsigned char *)data, size, &sane_size);
        nc_texloadmem(texture, (char *)sane, (int)sane_size);
        if (sane != (unsigned char *)data) free(sane);
    }
    free(data);
}

SYSV_WRAPPER(AppPlatform_linux$getImagePath, 4)
void AppPlatform_linux$getImagePath(android_string_t *ret, AppPlatform_linux *app_platform, android_string_t *resource_path, bool is_full) {
    char *resource_path_c = android_string_to_str(resource_path);
    if (is_full) {
        char *str = (char *)malloc(1024);
        str[0] = '\0';
        strcat(str, game_parameters.game_path);
        strcat(str, "/assets/images/");
        strcat(str, resource_path_c);
        android_string_cstr(ret, str);
        free(str);
    } else {
        android_string_cstr(ret, resource_path_c);
    }
}

void AppPlatform_linux$loadPNG(AppPlatform_linux *app_platform, image_data_t *image, android_string_t *resource_path, bool alpha) {
    char *png_path = android_string_to_str(resource_path);
    char png_resolved[1024];
    png_path = (char *)nc_asset_path(png_path, png_resolved, (int)sizeof(png_resolved));
    image->pixels = stbi_load(png_path, &image->width, &image->height, NULL, STBI_rgb_alpha);
}

void AppPlatform_linux$loadPNG_0_9_0(AppPlatform_linux *app_platform, image_data_0_9_0_t *image, android_string_t *resource_path, bool alpha) {
    //puts("debug: AppPlatform_linux::loadPNG");
    const char *path_c = android_string_to_str(resource_path);
    char png9_resolved[1024];
    path_c = nc_asset_path(path_c, png9_resolved, (int)sizeof(png9_resolved));
    int width = 0;
    int height = 0;
    stbi_uc *pixels = stbi_load(path_c ? path_c : "", &width, &height, NULL, STBI_rgb_alpha);
    if (!pixels || width <= 0 || height <= 0) {
        /* A failed load used to hand `4 * width * height` of garbage to the
           string builder, which raised std::length_error inside gnustl and took
           the process down through std::terminate.  Answer with a 1x1 fully
           transparent pixel instead of a 0x0 image: downstream code (block
           texture UV registration) treats an "empty" image as a valid texture
           and indexes into it with nonzero tile sizes. */
        static unsigned char nc_blank_pixel[4] = { 0, 0, 0, 0 };
        if (getenv("NINE_ASSETDBG")) {
            printf("loadPNG: failed [%s]\n", path_c ? path_c : "(null)");
            fflush(stdout);
        }
        image->width = 1;
        image->height = 1;
        android_string_cstrl((android_string_t *)&image->pixels, (char *)nc_blank_pixel, 4);
        if (pixels) stbi_image_free(pixels);
        return;
    }
    image->width = width;
    image->height = height;
    if (getenv("NINE_ASSETDBG")) {
        printf("loadPNG: ok [%s] %dx%d bytes=%d\n", path_c ? path_c : "(null)", width, height,
               4 * width * height);
        fflush(stdout);
    }
    android_string_cstrl((android_string_t *)&image->pixels, (char *)pixels, 4 * width * height);
    stbi_image_free(pixels);
}

SYSV_WRAPPER(AppPlatform_linux$getLoginInformation, 2)
void AppPlatform_linux$getLoginInformation(login_information_t *ret, AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getLoginInformation");
    if (android_string_tsize() == sizeof(android_string_stlp_t)) {
        android_string_cstr((android_string_t *)&ret->stlp.unknown0, "");
        android_string_cstr((android_string_t *)&ret->stlp.unknown1, "");
        android_string_cstr((android_string_t *)&ret->stlp.unknown2, "");
        android_string_cstr((android_string_t *)&ret->stlp.unknown3, "");
    } else {
        android_string_cstr((android_string_t *)&ret->gnu.unknown0, "");
        android_string_cstr((android_string_t *)&ret->gnu.unknown1, "");
        android_string_cstr((android_string_t *)&ret->gnu.unknown2, "");
        android_string_cstr((android_string_t *)&ret->gnu.unknown3, "");
    }
}

void AppPlatform_linux$setLoginInformation(AppPlatform_linux *app_platform, login_information_t *info) {
    //puts("debug: AppPlatform_linux::setLoginInformation");
}

void AppPlatform_linux$statsTrackData(AppPlatform_linux *app_platform, android_string_t *unknown0, android_string_t *unknown1) {
    //puts("debug: AppPlatform_linux::statsTrackData");
}

void AppPlatform_linux$updateStatsUserData(AppPlatform_linux *app_platform, android_string_t *unknown0, android_string_t *unknown1) {
    //puts("debug: AppPlatform_linux::updateStatsUserData");
}

void AppPlatform_linux$initWithActivity(AppPlatform_linux *app_platform, void *activity) {
    //puts("debug: AppPlatform_linux::initWithActivity");
}

void AppPlatform_linux$openLoginWindow(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::openLoginWindow");
}

bool AppPlatform_linux$supportsTouchscreen(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::supportsTouchscreen");
    return false;
}

bool AppPlatform_linux$supportsVibration(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::supportsVibration");
    return false;
}

void AppPlatform_linux$getSessionIDAndRefreshToken(AppPlatform_linux *app_platform, android_string_t *session_id, android_string_t *refresh_token) {
    //puts("debug: AppPlatform_linux::getSessionIDAndRefreshToken");
    android_string_equ(session_id, "");
    android_string_equ(refresh_token, "");
}

void AppPlatform_linux$setSessionIDAndRefreshToken(AppPlatform_linux *app_platform, android_string_t *session_id, android_string_t *refresh_token) {
    //puts("debug: AppPlatform_linux::setSessionIDAndRefreshToken");
}

void AppPlatform_linux$clearSessionIDAndRefreshToken(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::clearSessionIDAndRefreshToken");
}

void AppPlatform_linux$webRequest(AppPlatform_linux *app_platform, int unknown0, long long unknown1, android_string_t *unknown2, android_string_t *unknown3, android_string_t *unknown4) {
    //puts("debug: AppPlatform_linux::webRequest");
}

int AppPlatform_linux$getWebRequestStatus(AppPlatform_linux *app_platform, int unknown0) {
    //puts("debug: AppPlatform_linux::getWebRequestStatus");
    return 0;
}

void AppPlatform_linux$getWebRequestContent(AppPlatform_linux *app_platform, int unknown0) {
    //puts("debug: AppPlatform_linux::getWebRequestContent");
}

void AppPlatform_linux$abortWebRequest(AppPlatform_linux *app_platform, int unknown0) {
    //puts("debug: AppPlatform_linux::abortWebRequest");
}

void AppPlatform_linux$AppPlatform_linux(AppPlatform_linux *app_platform, void *handle, int version_id) {
    if (version_id == version_id_0_8_1) {
        app_platform->vtable = app_platform_vtable_0_8_0;
    } else if (version_id == version_id_0_8_0) {
        app_platform->vtable = app_platform_vtable_0_8_0;
    } else if (version_id == version_id_0_7_6) {
        app_platform->vtable = app_platform_vtable_0_7_3;
    } else if (version_id == version_id_0_7_5) {
        app_platform->vtable = app_platform_vtable_0_7_3;
    } else if (version_id == version_id_0_7_4) {
        app_platform->vtable = app_platform_vtable_0_7_3;
    } else if (version_id == version_id_0_7_3) {
        app_platform->vtable = app_platform_vtable_0_7_3;
    } else if (version_id == version_id_0_7_2) {
        app_platform->vtable = app_platform_vtable_0_7_2;
    } else if (version_id == version_id_0_7_1) {
        app_platform->vtable = app_platform_vtable_0_7_0;
    } else if (version_id == version_id_0_7_0) {
        app_platform->vtable = app_platform_vtable_0_7_0;
    } else if (version_id == version_id_0_6_1) {
        app_platform->vtable = app_platform_vtable_0_6_0;
    } else if (version_id == version_id_0_6_0) {
        app_platform->vtable = app_platform_vtable_0_6_0;
    } else if (version_id == version_id_0_5_0) {
        app_platform->vtable = app_platform_vtable_0_4_0;
    } else if (version_id == version_id_0_5_0_j) {
        app_platform->vtable = app_platform_vtable_0_4_0;
    } else if (version_id == version_id_0_4_0) {
        app_platform->vtable = app_platform_vtable_0_4_0;
    } else if (version_id == version_id_0_4_0_j) {
        app_platform->vtable = app_platform_vtable_0_4_0;
    } else if (version_id == version_id_0_3_3) {
        app_platform->vtable = app_platform_vtable_0_3_2;
    } else if (version_id == version_id_0_3_3_j) {
        app_platform->vtable = app_platform_vtable_0_3_2;
    } else if (version_id == version_id_0_3_2) {
        app_platform->vtable = app_platform_vtable_0_3_2;
    } else if (version_id == version_id_0_3_2_j) {
        app_platform->vtable = app_platform_vtable_0_3_2;
    } else if (version_id == version_id_0_3_0) {
        app_platform->vtable = app_platform_vtable_0_3_0;
    } else if (version_id == version_id_0_3_0_j) {
        app_platform->vtable = app_platform_vtable_0_3_0;
    } else if (version_id == version_id_0_2_2) {
        app_platform->vtable = app_platform_vtable_0_1_3;
    } else if (version_id == version_id_0_2_1) {
        app_platform->vtable = app_platform_vtable_0_1_3;
    } else if (version_id == version_id_0_2_1_j) {
        app_platform->vtable = app_platform_vtable_0_1_3;
    } else if (version_id == version_id_0_2_0) {
        app_platform->vtable = app_platform_vtable_0_1_3;
    } else if (version_id == version_id_0_2_0_j) {
        app_platform->vtable = app_platform_vtable_0_1_3;
    } else if (version_id == version_id_0_1_3) {
        app_platform->vtable = app_platform_vtable_0_1_3;
    } else if (version_id == version_id_0_1_3_j) {
        app_platform->vtable = app_platform_vtable_0_1_3;
    } else if (version_id == version_id_0_1_2) {
        app_platform->vtable = app_platform_vtable_0_1_1;
    } else if (version_id == version_id_0_1_2_j) {
        app_platform->vtable = app_platform_vtable_0_1_1;
    } else if (version_id == version_id_0_1_1) {
        app_platform->vtable = app_platform_vtable_0_1_1;
    } else if (version_id == version_id_0_1_1_j) {
        app_platform->vtable = app_platform_vtable_0_1_1;
    } else if (version_id == version_id_0_1_0_touch) {
        app_platform->vtable = app_platform_vtable_0_1_0_touch;
    } else if (version_id == version_id_0_1_0) {
        app_platform->vtable = app_platform_vtable_0_1_0;
    }
}

void AppPlatform_linux$_tick(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::_tick");
}

void AppPlatform_linux$buyGame(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::buyGame");
}
 
int AppPlatform_linux$checkLicense(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::checkLicense");
    return 1;
}

void AppPlatform_linux$createUserInput(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::createUserInput");
    status = 1;
    //app_platform->user_input_text = NULL;
}

void AppPlatform_linux$finish(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::finish");
}

SYSV_WRAPPER(AppPlatform_linux$getDateString, 3)
void AppPlatform_linux$getDateString(android_string_t *ret, AppPlatform_linux *app_platform, unsigned int seconds) {
    //puts("debug: AppPlatform_linux::getDateString");
    char date[200];
    date_str(date, seconds);
    android_string_cstr(ret, date);
}

int AppPlatform_linux$getKeyFromKeyCode(AppPlatform_linux *app_platform, unsigned int key_code, unsigned int meta_state, unsigned int device_id) {
    //puts("debug: AppPlatform_linux::getKeyFromKeyCode");
    return 0;
}

SYSV_WRAPPER(AppPlatform_linux$getOptionStrings, 2)
void AppPlatform_linux$getOptionStrings(android_vector_t *ret, AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getOptionsStrings");
    android_vector_t out;
    out._M_start = 0;
    out._M_finish = 0;
    out._M_end_of_storage = 0;
    for (int i = 0; i < platform_options.length; ++i) {
        ninecraft_option_t o = platform_options.options[i];
        android_string_t name;
        android_string_cstr(&name, o.name);
        android_vector_push_back(&out, &name, android_string_tsize());
        android_string_t value;
        android_string_cstr(&value, o.value);
        android_vector_push_back(&out, &value, android_string_tsize());
    }
    *ret = out;
}

FLOAT_ABI_FIX float AppPlatform_linux$getPixelsPerMillimeter(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getPixelsPerMillimeter");
    int cw, ch;
    SDL_GetWindowSize(_window, &cw, &ch);
    return (((float)cw + (float)ch) * 0.5f ) / 25.4f;
}

SYSV_WRAPPER(AppPlatform_linux$getPlatformStringVar, 3)
void AppPlatform_linux$getPlatformStringVar(android_string_t *ret, AppPlatform_linux *app_platform, int zero) {
    //puts("debug: AppPlatform_linux::getPlatformStringVar");
    printf("%p\n", app_platform);
    android_string_cstr(ret, "Linux");
}

int AppPlatform_linux$getScreenHeight(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getScreenHeight");
    int cw;
    int ch;
    SDL_GetWindowSize(_window, &cw, &ch);
    return ch;
}

int AppPlatform_linux$getScreenWidth(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getScreenWidth");
    {   /* Stack-alignment probe: the engine is compiled assuming a 16-byte
           aligned stack, so a caller whose ESP is 4 or 12 off makes SSE
           instructions with memory operands fault.  Log anything that is not
           the expected entry value (12 mod 16). */
        extern void ninecraft_align_probe(const void *marker);
        ninecraft_align_probe((const void *)__builtin_frame_address(0));
    }
    int cw;
    int ch;
    SDL_GetWindowSize(_window, &cw, &ch);
    return cw;
}

SYSV_WRAPPER(AppPlatform_linux$getUserInput, 2)
void AppPlatform_linux$getUserInput(android_vector_t *ret, AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getUserInput");
    FILE *fp;
    android_vector_t out;
    out._M_start = 0;
    out._M_finish = 0;
    out._M_end_of_storage = 0;
    if (current_dialog_id == did_new_world) {
        android_string_t name;
        android_string_t seed;
        android_string_t gamemode;
        fp = popen("zenity --entry --title=\"Create New World\" --text=\"Enter World Name:\"", "r");
        if (fp == NULL) {
            android_string_cstr(&name, "random world");
        } else {
            char input_value[100];
            for (int i = 0; i < 100; ++i) {
                char c = fgetc(fp);
                if (c == '\n' || c == '\0' || c == EOF) {
                    input_value[i] = '\0';
                    break;
                }
                input_value[i] = c;
            }
            input_value[99] = '\0';
            printf("%s\n", input_value);
            android_string_cstr(&name, input_value);
            pclose(fp);
        }

        fp = popen("zenity --entry --title=\"Create New World\" --text=\"Enter World Seed:\"", "r");
        if (fp == NULL) {
            android_string_cstr(&seed, "1234567890");
        } else {
            char input_value[100];
            for (int i = 0; i < 100; ++i) {
                char c = fgetc(fp);
                if (c == '\n' || c == '\0' || c == EOF) {
                    input_value[i] = '\0';
                    break;
                }
                input_value[i] = c;
            }
            input_value[99] = '\0';
            printf("%s\n", input_value);
            android_string_cstr(&seed, input_value);
            pclose(fp);
        }

        fp = popen("zenity --list --title=\"Create New World\" --text=\"Enter World Gamemode:\" --column=\"gamemode\" \"creative\" \"survival\"", "r");
        if (fp == NULL) {
            android_string_cstr(&gamemode, "creative");
        } else {
            char input_value[100];
            for (int i = 0; i < 100; ++i) {
                char c = fgetc(fp);
                if (c == '\n' || c == '\0' || c == EOF) {
                    input_value[i] = '\0';
                    break;
                }
                input_value[i] = c;
            }
            input_value[99] = '\0';
            printf("%s\n", input_value);
            android_string_cstr(&gamemode, input_value);
            pclose(fp);
        }

        status = 1;

        android_vector_push_back(&out, &name, android_string_tsize());
        android_vector_push_back(&out, &seed, android_string_tsize());
        android_vector_push_back(&out, &gamemode, android_string_tsize());
    } else if (current_dialog_id == did_chat) {
        android_string_t message;

        fp = popen("zenity --entry --title=\"Chat\" --text=\"Enter message:\"", "r");
        if (fp) {
            char input_value[100];
            for (int i = 0; i < 100; ++i) {
                char c = fgetc(fp);
                if (c == '\n' || c == '\0' || c == EOF) {
                    input_value[i] = '\0';
                    break;
                }
                input_value[i] = c;
            }
            input_value[99] = '\0';

            android_string_cstr(&message, input_value);
            pclose(fp);

            android_vector_push_back(&out, &message, android_string_tsize());
            status = 1;
        } else {
            status = 0;
        }
    } else if (current_dialog_id == did_rename_world) {
        android_string_t name;

        fp = popen("zenity --entry --title=\"Rename world\" --text=\"Enter a new name:\"", "r");
        if (fp) {
            char input_value[100];
            for (int i = 0; i < 100; ++i) {
                char c = fgetc(fp);
                if (c == '\n' || c == '\0' || c == EOF) {
                    input_value[i] = '\0';
                    break;
                }
                input_value[i] = c;
            }
            input_value[99] = '\0';

            android_string_cstr(&name, input_value);
            pclose(fp);

            android_vector_push_back(&out, &name, android_string_tsize());
            status = 1;
        } else {
            status = 0;
        }
    } else {
        status = 0;
    }
    current_dialog_id = -1;
    *ret = out;
}

int AppPlatform_linux$getUserInputStatus(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getUserInputStatus");
    return status;
}

bool AppPlatform_linux$hasBuyButtonWhenInvalidLicense(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::hasBuyButtonWhenInvalidLicense");
    return true;
}

void AppPlatform_linux$hideKeyboard(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::hideKeyboard");
    is_keyboard_visible = false;
}

bool AppPlatform_linux$isKeyboardVisible(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::isKeyboardVisible");
    return false;
}

bool AppPlatform_linux$isNetworkEnabled(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::isNetworkEnabled");
    return true;
}

bool AppPlatform_linux$isPowerVR(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::isPowerVR");
    return false;
}

bool AppPlatform_linux$isTouchscreen(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::isTouchscreen");
    for (size_t i = 0; i < platform_options.length; ++i) {
        if (strcmp(platform_options.options[i].name, "ctrl_usetouchscreen") == 0) {
            if (strcmp(platform_options.options[i].value, "true") == 0) {
                return true;
            } else {
                return false;
            }
        }
    }
    return false;
}

SYSV_WRAPPER(AppPlatform_linux$loadTexture, 4)
void AppPlatform_linux$loadTexture(texture_data_t *ret, AppPlatform_linux *app_platform, android_string_t *path_str, bool alpha) {
    //puts("debug: AppPlatform_linux::loadTexture");
    char *resource = android_string_to_str(path_str);
    char *path = (char *)malloc(1024);
    path[0] = '\0';
    strcat(path, game_parameters.game_path);
    strcat(path, "/overrides/assets/");
    strcat(path, resource);
    if (access(path, 0) != 0) {
        path[0] = '\0';
        strcat(path, game_parameters.home_path);
        strcat(path, "/global_overrides/assets/");
        strcat(path, resource);
        if (access(path, 0) != 0) {
            path[0] = '\0';
            strcat(path, game_parameters.game_path);
            strcat(path, "/assets/");
            strcat(path, resource);
        }
    }
    printf("%p %s\n", app_platform, path);
    texture_data_t texture_data = {
        .unknown = 0,
        .alpha = 1,
        .keep_buffer_data = 0,
        .texture_type = texture_type_ub,
        .unknown2 = 0xffffffff
    };
    texture_data.pixels = stbi_load(path, &texture_data.width, &texture_data.height, NULL, STBI_rgb_alpha);
    free(path);
    *ret = texture_data;
}

SYSV_WRAPPER(AppPlatform_linux$loadTextureOld, 4)
void AppPlatform_linux$loadTextureOld(texture_data_old_t *ret, AppPlatform_linux *app_platform, android_string_t *path_str, bool alpha) {
    //puts("debug: AppPlatform_linux::loadTexture");
    char *resource = android_string_to_str(path_str);
    char *path = (char *)malloc(1024);
    path[0] = '\0';
    strcat(path, game_parameters.game_path);
    strcat(path, "/overrides/assets/");
    strcat(path, resource);
    if (access(path, 0) != 0) {
        path[0] = '\0';
        strcat(path, game_parameters.home_path);
        strcat(path, "/global_overrides/assets/");
        strcat(path, resource);
        if (access(path, 0) != 0) {
            path[0] = '\0';
            strcat(path, game_parameters.game_path);
            strcat(path, "/assets/");
            strcat(path, resource);
        }
    }
    texture_data_old_t texture_data = {
        .alpha = 1,
        .keep_buffer_data = 0
    };
    texture_data.pixels = stbi_load(path, &texture_data.width, &texture_data.height, NULL, STBI_rgb_alpha);
    free(path);
    *ret = texture_data;
}

FLOAT_ABI_FIX void AppPlatform_linux$playSound(AppPlatform_linux *app_platform, android_string_t *sound_name, float volume, float pitch) {
    //puts("debug: AppPlatform_linux::playSound");
    ninecraft_sound_resource_t *res = ninecraft_get_sound_buffer(android_string_to_str(sound_name));
    if (res) {
        audio_engine_play(res->buffer, res->buffer_size, res->num_channels, 16, res->freq, 1, 2, volume, pitch);
    }
}

/* 0.13+ AppPlatform_android::readAssetFile returns a std::string by sret
   (gnustl COW ABI). Fabricating the rep by hand is only correct as long as the
   layout assumption holds and as long as everything downstream treats it as a
   COW string. The safe route is to let the engine's own gnustl build the
   object: default ctor + assign(ptr, len). Both symbols live in libgnustl
   (either the shared lib we load or statically inside the engine so). */
static void *(*g_gnustl_str_ctor)(void *self, const void *alloc);
static void *(*g_gnustl_str_cctor)(void *self, const char *text, const void *alloc);
static void *(*g_gnustl_str_assign)(void *self, const char *s, unsigned n);
static int g_gnustl_str_probed = 0;

static void gnustl_string_probe(void) {
    if (g_gnustl_str_probed) return;
    g_gnustl_str_probed = 1;
    g_gnustl_str_ctor = (void *(*)(void *, const void *))android_dlsym(ANDROID_RTLD_DEFAULT, "_ZNSsC1Ev");
    /* assign(const char*, unsigned int) - the 'm' (unsigned long) spelling does
       not exist and used to resolve to NULL. */
    g_gnustl_str_assign = (void *(*)(void *, const char *, unsigned))android_dlsym(ANDROID_RTLD_DEFAULT, "_ZNSs6assignEPKcj");
    /* string(const char*, const allocator&) - builds a real COW string with
       gnustl's own allocator. */
    g_gnustl_str_cctor = (void *(*)(void *, const char *, const void *))android_dlsym(ANDROID_RTLD_DEFAULT, "_ZNSsC1EPKcRKSaIcE");
    printf("probe: gnustl string ctor=%p cctor=%p assign=%p\n",
           (void *)g_gnustl_str_ctor, (void *)g_gnustl_str_cctor, (void *)g_gnustl_str_assign);
}

/* Point the generic string layer at gnustl as well: everything android_string_*
   builds for the engine then lives on gnustl's heap and is released by
   gnustl's destructor, which is the only way to avoid cross-heap frees. */
void gnustl_strings_init(void) {
    gnustl_string_probe();
    android_string_real_ctor = g_gnustl_str_ctor;
    android_string_real_assign = g_gnustl_str_assign;
    android_string_real_dtor = (void (*)(void *))android_dlsym(ANDROID_RTLD_DEFAULT, "_ZNSsD1Ev");
    android_string_real_append = (void (*)(void *, const char *, unsigned))android_dlsym(ANDROID_RTLD_DEFAULT, "_ZNSs6appendEPKcj");
    if (!android_string_real_dtor) {
        android_string_real_dtor = (void (*)(void *))android_dlsym(ANDROID_RTLD_DEFAULT, "_ZNSsD2Ev");
    }
    android_string_real_enabled = (android_string_real_ctor && android_string_real_assign && android_string_real_dtor) ? 1 : 0;
    printf("probe: gnustl strings init enabled=%d dtor=%p append=%p\n",
           android_string_real_enabled, (void *)android_string_real_dtor,
           (void *)android_string_real_append);
}

static void gnustl_string_set(char *out, const char *data, size_t len) {
    gnustl_string_probe();
    if (!data) data = "";
    /* 0.16 keeps its string implementation file-local (no `_ZNSs` symbols are
       exported at all), so the hand-built COW header below is the only way to
       produce a std::string there -- and it is not compatible: the engine
       copies the object word-for-word, bumps the refcount at data-0x4 and reads
       the length at data-0xc.  Call the library's own const-char* constructor
       by offset instead, which is exact for every text payload we hand over. */
    {
        extern int g_engine_has_glad_table;
        extern unsigned int g_so_load_base;
        if (g_engine_has_glad_table && g_so_load_base) {
            void (*ctor)(char *, const char *) =
                (void (*)(char *, const char *))(uintptr_t)(g_so_load_base + 0x1c02210);
            char *tmp = (char *)malloc(len + 1);
            if (tmp) {
                if (len) memcpy(tmp, data, len);
                tmp[len] = '\0';
                ctor(out, tmp);
                free(tmp);
                return;
            }
        }
    }
    /* Prefer default-construct + assign(data, len): the pixel buffers handed to
       this function are binary and full of NUL bytes, so any length derived
       from strlen (i.e. the const char* constructor) truncates the image. */
    if (g_gnustl_str_ctor && g_gnustl_str_assign) {
        static char empty_alloc[8];
        g_gnustl_str_ctor(out, empty_alloc);
        g_gnustl_str_assign(out, data, (unsigned)len);
        return;
    }
    if (g_gnustl_str_cctor) {
        /* A hand-built COW header is allocated by the host CRT, but the engine
           releases the string with gnustl's operator delete -> bogus free ->
           heap corruption a few hundred frames later.  Always go through
           gnustl's own constructor. */
        static char empty_alloc2[8];
        char buf[512];
        if (len && len < sizeof(buf)) {
            memcpy(buf, data, len);
            buf[len] = '\0';
            data = buf;
        }
        g_gnustl_str_cctor(out, data, empty_alloc2);
        return;
    }
    {
        char *rep = (char *)malloc(12 + len + 1);
        *(unsigned int *)(rep) = (unsigned int)len;
        *(unsigned int *)(rep + 4) = (unsigned int)len;
        *(int *)(rep + 8) = 0x3fffffff;
        if (len) {
            memcpy(rep + 12, data, len);
        }
        rep[12 + len] = '\0';
        *(char **)out = rep + 12;
    }
}

SYSV_WRAPPER(AppPlatform_linux$readAssetFileString, 3)
void AppPlatform_linux$readAssetFileString(char *ret, AppPlatform_linux *app_platform, android_string_t *path_str) {
    char *resource = android_string_to_str(path_str);
    if (!resource || !*resource) {
        /* The engine sometimes asks for a nameless asset; report who asked so
           the call site can be identified by its offset inside the library. */
        extern unsigned int g_so_load_base;
        static int budget = 3;
        if (budget-- > 0) {
            unsigned frame;
            const unsigned *sw = (const unsigned *)path_str;
            extern unsigned g_nc_last_caller;
            unsigned c = g_nc_last_caller;
            unsigned coff = c - g_so_load_base;
            printf("assetempty: caller=%08x so+%06x\n", c, coff);
            __asm__ volatile("mov %%ebp, %0" : "=r"(frame));
            printf("assetempty: str=%p words=%08x %08x %08x %08x res=%p\n",
                   (void *)path_str,
                   sw ? sw[0] : 0, sw ? sw[1] : 0, sw ? sw[2] : 0, sw ? sw[3] : 0,
                   (void *)resource);
            printf("assetempty: caller chain:");
            for (int i = 0; i < 8 && frame; i++) {
                unsigned *fp = (unsigned *)frame;
                unsigned ret = fp[1];
                unsigned off = ret - g_so_load_base;
                if (off < 0x4000000u) {
                    printf(" so+%06x", off);
                } else {
                    printf(" %08x", ret);
                }
                frame = fp[0];
            }
            printf("\n");
            fflush(stdout);
        }
    }
    if (getenv("NINE_ASSETDBG")) {
        const unsigned *w = (const unsigned *)path_str;
        printf("assetdbg: str=%p words=%08x %08x %08x %08x res=%p [%.40s]\n", (void *)path_str,
               w ? w[0] : 0, w ? w[1] : 0, w ? w[2] : 0, w ? w[3] : 0, (void *)resource,
               resource ? resource : "(null)");
        fflush(stdout);
    }
    char path[1024];
    path[0] = '\0';
    strcpy(path, game_parameters.game_path);
    strcat(path, "/overrides/assets/");
    strcat(path, resource);
    if (access(path, 0) != 0) {
        path[0] = '\0';
        strcpy(path, game_parameters.home_path);
        strcat(path, "/global_overrides/assets/");
        strcat(path, resource);
        if (access(path, 0) != 0) {
            path[0] = '\0';
            strcpy(path, game_parameters.game_path);
            strcat(path, "/assets/");
            strcat(path, resource);
        }
    }
    FILE *file = fopen(path, "rb");
    if (!file) {
        printf("Error[%d] failed to read %s\n", errno, path);
        gnustl_string_set(ret, "", 0);
        return;
    }
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *buf = (char *)malloc(size + 1);
    fread(buf, 1, size, file);
    buf[size] = '\0';
    fclose(file);
    if (getenv("NINE_ASSETDBG")) printf("asset: %s (%ld bytes)\n", resource, size);
    gnustl_string_set(ret, buf, (size_t)size);
    free(buf);
}

/* Minimal TGA decoder (uncompressed / RLE, 24/32-bit true colour and 8-bit grey). */
static unsigned char *ninecraft_load_tga(const char *path, int *out_w, int *out_h) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char hdr[18];
    if (fread(hdr, 1, 18, f) != 18) { fclose(f); return NULL; }
    int idlen = hdr[0];
    int cmaptype = hdr[1];
    int type = hdr[2];
    int cmap_first = hdr[3] | (hdr[4] << 8);
    int cmap_len = hdr[5] | (hdr[6] << 8);
    int cmap_bits = hdr[7];
    int w = hdr[12] | (hdr[13] << 8);
    int h = hdr[14] | (hdr[15] << 8);
    int bpp = hdr[16];
    int desc = hdr[17];
    (void)cmaptype; (void)cmap_len; (void)cmap_bits; (void)cmap_first;
    if (w <= 0 || h <= 0 || (bpp != 8 && bpp != 24 && bpp != 32)) { fclose(f); return NULL; }
    if (idlen) fseek(f, idlen, SEEK_CUR);
    size_t count = (size_t)w * (size_t)h;
    int bytes = bpp / 8;
    unsigned char *raw = (unsigned char *)malloc(count * (size_t)bytes);
    if (!raw) { fclose(f); return NULL; }
    if (type == 2 || type == 3) {
        if (fread(raw, (size_t)bytes, count, f) != count) { free(raw); fclose(f); return NULL; }
    } else if (type == 10 || type == 11) {
        size_t i = 0;
        unsigned char pkt[4];
        while (i < count) {
            unsigned char hbyte = 0;
            if (fread(&hbyte, 1, 1, f) != 1) break;
            int n = (hbyte & 0x7f) + 1;
            if (hbyte & 0x80) {
                if (fread(pkt, (size_t)bytes, 1, f) != 1) break;
                while (n-- > 0 && i < count) { memcpy(raw + i * bytes, pkt, (size_t)bytes); i++; }
            } else {
                if (fread(raw + i * bytes, (size_t)bytes, (size_t)n, f) != (size_t)n) break;
                i += (size_t)n;
            }
        }
    } else { free(raw); fclose(f); return NULL; }
    fclose(f);
    unsigned char *out = (unsigned char *)malloc(count * 4);
    if (!out) { free(raw); return NULL; }
    int top_down = (desc & 0x20) ? 1 : 0;
    for (int y = 0; y < h; y++) {
        int src_row = top_down ? y : (h - 1 - y);
        for (int x = 0; x < w; x++) {
            unsigned char *sp = raw + ((size_t)src_row * w + x) * bytes;
            unsigned char *dp = out + ((size_t)y * w + x) * 4;
            if (bytes == 1) {
                dp[0] = sp[0]; dp[1] = sp[0]; dp[2] = sp[0]; dp[3] = 255;
            } else {
                dp[0] = sp[2]; dp[1] = sp[1]; dp[2] = sp[0];
                dp[3] = (bytes == 4) ? sp[3] : 255;
            }
        }
    }
    free(raw);
    *out_w = w;
    *out_h = h;
    return out;
}

/* 0.13+ AppPlatform::loadImage(ImageData&, const string&, TextureLocation)
   is called directly (not through the vtable) by AppPlatform::loadTexture, so
   the code entry is replaced. ImageData keeps its pixels in a gnustl std::string
   member at +8, so we fabricate a COW rep for it. */
int AppPlatform_linux$loadImage(AppPlatform_linux *app_platform, image_data_0_9_0_t *image, android_string_t *resource_path, int location) {
    char *resource = android_string_to_str(resource_path);
    char path[1024];
    path[0] = 0;
    if (resource) strcpy(path, resource);
    if (!resource || strlen(resource) == 0 || access(path, 0) != 0) {
        path[0] = 0;
        strcpy(path, game_parameters.game_path);
        strcat(path, "/overrides/assets/images/");
        strcat(path, resource ? resource : "");
        if (access(path, 0) != 0) {
            path[0] = 0;
            strcpy(path, game_parameters.home_path);
            strcat(path, "/global_overrides/assets/images/");
            strcat(path, resource ? resource : "");
            if (access(path, 0) != 0) {
                path[0] = 0;
                strcpy(path, game_parameters.game_path);
                strcat(path, "/assets/images/");
                strcat(path, resource ? resource : "");
            }
        }
    }
    int width = 0, height = 0;
    unsigned char *pixels = NULL;
    size_t len = strlen(path);
    if (len > 4 && (strcmp(path + len - 4, ".tga") == 0 || strcmp(path + len - 4, ".TGA") == 0)) {
        pixels = ninecraft_load_tga(path, &width, &height);
    } else {
        pixels = stbi_load(path, &width, &height, NULL, STBI_rgb_alpha);
    }
    if (!pixels) {
        printf("debug: loadImage FAILED %s (rel=%s)\n", path, resource ? resource : "(null)");
        return 0;
    }
    image->width = width;
    image->height = height;
    gnustl_string_set((char *)&image->pixels, (const char *)pixels, (size_t)width * (size_t)height * 4);
    image->unknown0 = (location == 3) ? 1 : 0;
    free(pixels);
    return 1;
}

SYSV_WRAPPER(AppPlatform_linux$readAssetFile, 3)
void AppPlatform_linux$readAssetFile(asset_file *ret, AppPlatform_linux *app_platform, android_string_t *path_str) {
    //puts("debug: AppPlatform_linux::readAssetFile");
    android_string_t str;
    char *resource = android_string_to_str(path_str);
    size_t resourcelen = strlen(resource);
    char *path = (char *)malloc(1024);
    path[0] = '\0';
    strcat(path, game_parameters.game_path);
    strcat(path, "/overrides/assets/");
    strcat(path, resource);
    if (access(path, 0) != 0) {
        path[0] = '\0';
        strcat(path, game_parameters.home_path);
        strcat(path, "/global_overrides/assets/");
        strcat(path, resource);
        if (access(path, 0) != 0) {
            path[0] = '\0';
            strcat(path, game_parameters.game_path);
            strcat(path, "/assets/");
            strcat(path, resource);
        }
    }
    asset_file asset;

    FILE *file = fopen(path, "rb");
    if (!file) {
        printf("Error[%d] failed to read %s\n", errno, path);
        free(path);
        asset.data = NULL;
        asset.size = -1;
        *ret = asset;
        return;
    }
    free(path);
    fseek(file, 0, SEEK_END);
    asset.size = ftell(file);
    /* Android returns a NUL-terminated buffer for assets; the game builds
       std::strings from it with the const char* constructor.  Without the
       terminator jsoncpp parses a truncated document and every metadata
       table comes out empty. */
    asset.data = (char *) malloc(asset.size + 1);
    fseek(file, 0, SEEK_SET);
    fread(asset.data, 1, asset.size, file);
    asset.data[asset.size] = '\0';

    *ret = asset;
}

SYSV_WRAPPER(AppPlatform_linux$readAssetFile_0_9_0, 3)
void AppPlatform_linux$readAssetFile_0_9_0(android_string_t *ret, AppPlatform_linux *app_platform, android_string_t *path_str) {
    asset_file asset;
    AppPlatform_linux$readAssetFile(&asset, app_platform, path_str);
    if (asset.data == NULL && asset.size == -1) {
        android_string_cstr(ret, "");
    } else {
        android_string_cstrl(ret, asset.data, asset.size);
    }
}

void AppPlatform_linux$saveScreenshot(AppPlatform_linux *app_platform, android_string_t *path, int width, int height) {
    //puts("debug: AppPlatform_linux::saveScreenshot");
}

void AppPlatform_linux$showDialog(AppPlatform_linux *app_platform, int dialog_id) {
    //puts("debug: AppPlatform_linux::showDialog");
    current_dialog_id = dialog_id;
    status = -1;
}

void AppPlatform_linux$showKeyboard(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::showKeyboard");
    is_keyboard_visible = true;
}

void AppPlatform_linux$showKeyboard2(AppPlatform_linux *app_platform, bool show) {
    //puts("debug: AppPlatform_linux::showKeyboard2");
    is_keyboard_visible = true;
}

void AppPlatform_linux$uploadPlatformDependentData(AppPlatform_linux *app_platform, int size, void *data) {
    //puts("debug: AppPlatform_linux::uploadPlatformDependentData");
}

void AppPlatform_linux$vibrate(AppPlatform_linux *app_platform, int milliseconds) {
    //puts("debug: AppPlatform_linux::vibrate");
}

void AppPlatform_linux$destroy(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::destroy");
}

android_string_t *AppPlatform_linux$getSystemRegion(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getSystemRegion");
    android_string_t *str = (android_string_t *)malloc(sizeof(android_string_t));
    android_string_cstr(str, "US");
    return str;
}

SYSV_WRAPPER(AppPlatform_linux$getGraphicsVendor, 2)
void AppPlatform_linux$getGraphicsVendor(android_string_t *ret, AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getGraphicsVendor");
    android_string_cstr(ret, (char *)glGetString(GL_VENDOR));
}

SYSV_WRAPPER(AppPlatform_linux$getGraphicsRenderer, 2)
void AppPlatform_linux$getGraphicsRenderer(android_string_t *ret, AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getGraphicsRenderer");
    android_string_cstr(ret, (char *)glGetString(GL_RENDERER));
}

SYSV_WRAPPER(AppPlatform_linux$getGraphicsVersion, 2)
void AppPlatform_linux$getGraphicsVersion(android_string_t *ret, AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getGraphicsVersion");
    android_string_cstr(ret, (char *)glGetString(GL_VERSION));
}

SYSV_WRAPPER(AppPlatform_linux$getGraphicsExtensions, 2)
void AppPlatform_linux$getGraphicsExtensions(android_string_t *ret, AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getGraphicsExtensions");
    android_string_cstr(ret, (char *)glGetString(GL_EXTENSIONS));
}

android_string_t *AppPlatform_linux$getExternalStoragePath(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getExternalStoragePath");
    android_string_t *str = (android_string_t *)malloc(sizeof(android_string_t));
    char *storage_path = (char *)malloc(1024);
    storage_path[0] = '\0';
    strcat(storage_path, game_parameters.home_path);
    strcat(storage_path, "/storage/");
    android_string_cstr(str, storage_path);
    free(storage_path);
    return str;
}

android_string_t *AppPlatform_linux$getInternalStoragePath(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getInternalStoragePath");
    android_string_t *str = (android_string_t *)malloc(sizeof(android_string_t));
    char *storage_path = (char *)malloc(1024);
    storage_path[0] = '\0';
    strcat(storage_path, game_parameters.home_path);
    strcat(storage_path, "/storage/");
    android_string_cstr(str, storage_path);
    free(storage_path);
    return str;
}

/* 0.13+: AppPlatform_android getters return a gnustl std::string via sret.
   The android variants below attach the (absent) JVM, so replace the symbols
   themselves with plain strings. */
void AppPlatform_linux$emptyString(char *ret) {
    gnustl_string_set(ret, "", 0);
}

void AppPlatform_linux$retAppId(char *ret) {
    gnustl_string_set(ret, "com.mojang.minecraftpe", 20);
}

void AppPlatform_linux$retDeviceId(char *ret) {
    gnustl_string_set(ret, "ninecraft-device", 16);
}

SYSV_WRAPPER(AppPlatform_linux$getApplicationId, 2)
void AppPlatform_linux$getApplicationId(android_string_t *ret, AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getApplicationId");
    android_string_cstr(ret, "com.mojang.minecraftpe");
}

SYSV_WRAPPER(AppPlatform_linux$getDeviceId, 2)
void AppPlatform_linux$getDeviceId(android_string_t *ret, AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::getDeviceId");
    android_string_cstr(ret, "Ninecraft");
}

SYSV_WRAPPER(AppPlatform_linux$createUUID, 2)
void AppPlatform_linux$createUUID(android_string_t *ret, AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::createUUID");
    android_string_cstr(ret, "bef07706-f3c5-489d-b251-fb6a297e9b1c");
}

bool AppPlatform_linux$isFirstSnoopLaunch(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::isFirstSnoopLaunch");
    return false;
}

bool AppPlatform_linux$hasHardwareInformationChanged(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::hasHardwareInformationChanged");
    return false;
}

bool AppPlatform_linux$isTablet(AppPlatform_linux *app_platform) {
    //puts("debug: AppPlatform_linux::isTablet");
    return false;
}

void AppPlatform_linux$pickImage(AppPlatform_linux *__this, image_picking_callback_0_11_0_t *callback) {
    android_string_t path;
    FILE *fp = popen("zenity --file-selection", "r");
    if (fp) {
        char input_value[256];
        for (int i = 0; i < 100; ++i) {
            char c = fgetc(fp);
            if (c == '\n' || c == '\0' || c == EOF) {
                input_value[i] = '\0';
                break;
            }
            input_value[i] = c;
        }
        input_value[255] = '\0';
        android_string_cstr(&path, input_value);
        pclose(fp);
        callback->vtable->onImagePickingSuccess(callback, &path);
    } else {
        callback->vtable->onImagePickingCanceled(callback);
    }
}