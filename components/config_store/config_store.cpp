#include "config_store.h"

#include "logger.h"
#include "nvs.h"
#include "nvs_flash.h"

namespace {

// NVS 的"地址标签"——存取数据用的两层定位
constexpr const char* kNvsNamespace = "cfg";        // 值
constexpr const char* kKeySoundEffects = "snd_en";  // 键名

bool s_initialized = false;  // 初始化成功标志

} // namespace

bool configStoreInit()
{
    if (s_initialized) return true;

    esp_err_t err = nvs_flash_init();  // NVS 初始化
    // Flash 上的 NVS 分区满了/脏了（老数据残留）或者 NVS 格式版本不对（之前写过旧版格式）都擦掉重来
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        LOG_CONFIG_WARN("NVS partition unusable (%s), erasing...", esp_err_to_name(err));
        err = nvs_flash_erase();  // 擦除NVS
        if (err == ESP_OK) err = nvs_flash_init(); // 再次初始化NVS
    }
    if (err != ESP_OK) {
        LOG_CONFIG_ERROR("NVS init failed: %s", esp_err_to_name(err));  // 初始化失败就打印日志并返回
        return false;
    }

    s_initialized = true;  // 初始化成功标志
    LOG_CONFIG_INFO("NVS initialized");
    return true;
}

// 音效开关存进flush函数
bool configStoreSaveSoundEffects(bool enabled)  // 用户设的音效开关是开还是关
{
    if (!s_initialized && !configStoreInit()) return false;

    nvs_handle_t handle;  // 存放NVS句柄的变量
    // 打开 "cfg" 命名空间，可读可写模式，拿到句柄
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        LOG_CONFIG_ERROR("nvs_open failed: %s", esp_err_to_name(err));
        return false;
    }
    // 写 "snd_en" = 1 或 0
    err = nvs_set_u8(handle, kKeySoundEffects, enabled ? 1 : 0);  // enable翻译成0或者1的u8字节
    if (err == ESP_OK) err = nvs_commit(handle); // 提交到 Flash
    nvs_close(handle);   // 关抽屉

    if (err != ESP_OK) {
        LOG_CONFIG_ERROR("Save sound effects failed: %s", esp_err_to_name(err));
        return false;
    }
    LOG_CONFIG_INFO("Sound effects config saved: enabled=%d", (int)enabled);
    return true;
}

// Flash 读回音效开关
bool configStoreLoadSoundEffects(bool& enabled)
{
    if (!s_initialized && !configStoreInit()) return false;

    nvs_handle_t handle;
    // 只读打开抽屉
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        LOG_CONFIG_INFO("No config namespace yet, keep default");
        return false;
    }

    uint8_t value = 0; // 存放"snd_en" 的值的变量
    err = nvs_get_u8(handle, kKeySoundEffects, &value); // 读 "snd_en" 的值
    nvs_close(handle);  // 关掉

    if (err == ESP_ERR_NVS_NOT_FOUND) {  // 键不存在（NOT_FOUND，第一次开机没存过）
        LOG_CONFIG_INFO("Sound effects config not found, keep current default");
        return false;
    }
    if (err != ESP_OK) {
        LOG_CONFIG_ERROR("Load sound effects failed: %s", esp_err_to_name(err));
        return false;
    }

    enabled = (value != 0);
    LOG_CONFIG_INFO("Sound effects config loaded: enabled=%d", (int)enabled);
    return true;
}
