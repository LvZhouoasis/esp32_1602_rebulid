#include "config_store.h"

#include "logger.h"
#include "nvs.h"
#include "nvs_flash.h"

namespace {

constexpr const char* kNvsNamespace = "cfg";
constexpr const char* kKeySoundEffects = "snd_en";

bool s_initialized = false;

} // namespace

bool configStoreInit()
{
    if (s_initialized) return true;

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        LOG_CONFIG_WARN("NVS partition unusable (%s), erasing...", esp_err_to_name(err));
        err = nvs_flash_erase();
        if (err == ESP_OK) err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        LOG_CONFIG_ERROR("NVS init failed: %s", esp_err_to_name(err));
        return false;
    }

    s_initialized = true;
    LOG_CONFIG_INFO("NVS initialized");
    return true;
}

bool configStoreSaveSoundEffects(bool enabled)
{
    if (!s_initialized && !configStoreInit()) return false;

    nvs_handle_t handle;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        LOG_CONFIG_ERROR("nvs_open failed: %s", esp_err_to_name(err));
        return false;
    }

    err = nvs_set_u8(handle, kKeySoundEffects, enabled ? 1 : 0);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);

    if (err != ESP_OK) {
        LOG_CONFIG_ERROR("Save sound effects failed: %s", esp_err_to_name(err));
        return false;
    }
    LOG_CONFIG_INFO("Sound effects config saved: enabled=%d", (int)enabled);
    return true;
}

bool configStoreLoadSoundEffects(bool& enabled)
{
    if (!s_initialized && !configStoreInit()) return false;

    nvs_handle_t handle;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        LOG_CONFIG_INFO("No config namespace yet, keep default");
        return false;
    }

    uint8_t value = 0;
    err = nvs_get_u8(handle, kKeySoundEffects, &value);
    nvs_close(handle);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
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
