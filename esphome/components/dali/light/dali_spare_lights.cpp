/*
 * dali_spare_lights.cpp — lights set up on the device; see the header
 */

#include "dali_spare_lights.h"

#include "../dali_config_export.h"

#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <cstring>
#include <memory>

namespace esphome {
namespace dali {

static const char *const TAG = "dali.light";

static constexpr uint32_t LIGHTS_MAGIC = 0x444C5431u;  /* "DLT1" */

/* How long the shell waits for loop() to reach a job and do it. */
static constexpr uint32_t LIGHTS_JOB_TIMEOUT_MS = 5000u;

bool DaliSpareLights::is_spare_(const light::LightState *state) const
{
    for (uint8_t i = 0u; i < made_; i++) {
        if (spares_[i].state == state) return true;
    }
    return false;
}

/*
 * Names first, over every light on the device and not only DALI ones: a clash is
 * two entities with one key, and Home Assistant then sees one light.
 */
const char *DaliSpareLights::in_the_way_(const DaliLightDef &def) const
{
    for (const auto *state : App.get_lights()) {
        if (is_spare_(state) || state->is_internal()) continue;
        if (dali_light_names_clash(entity_name(state), def.name)) {
            return "a light in the YAML has that name, or one too like it";
        }
    }
    for (uint8_t i = 0u; i < yaml_count_; i++) {
        const DaliBusLight *light = dali_registry_light_at(i);
        if (light == nullptr) continue;
        DaliLightConfig cfg{};
        light->describe_config(&cfg);
        if (cfg.target_type == def.target_type && cfg.target_address == def.target_address) {
            return "a light in the YAML drives that already";
        }
    }
    return nullptr;
}

bool DaliSpareLights::load_(DaliLightList *list, uint8_t *left_over)
{
    /* 1.3 kB, on the heap for the moment it is needed. */
    auto record = std::unique_ptr<Record>(new (std::nothrow) Record());
    list->count = 0u;
    *left_over = 0u;
    if (!record) return false;
    if (!pref_.load(record.get()) || record->magic != LIGHTS_MAGIC || record->len == 0u) {
        return true;  /* nothing stored */
    }
    return record->len <= sizeof(record->blob) &&
           dali_lights_decode(record->blob, record->len, list, left_over) == DALI_OK;
}

void DaliSpareLights::setup()
{
    parent_->set_light_store(this);
    yaml_count_ = dali_registry_light_count();
    pref_ = global_preferences->make_preference<Record>(LIGHTS_MAGIC);

    uint8_t left_over = 0u;
    if (!load_(&running_, &left_over)) {
        ESP_LOGE(TAG, "The lights stored on this device could not be read; none of them is "
                      "announced");
    }
    if (left_over > 0u) {
        ESP_LOGE(TAG, "%u lights stored on this device have no spare in this build; raise "
                      "'spares:' in the YAML, and do not save before that",
                 (unsigned) left_over);
    }
    for (uint8_t i = 0u; i < running_.count; i++) edited_.def[i] = running_.def[i];
    edited_.count = running_.count;
    running_sum_ = stored_sum_ = dali_lights_sum(&running_);

    for (uint8_t i = 0u; i < running_.count && i < made_; i++) {
        const DaliLightDef &def = running_.def[i];
        const char *why = in_the_way_(def);
        if (why != nullptr) {
            /* The YAML has gained a light since this one was saved. */
            ESP_LOGE(TAG, "'%s', set up on this device, is not announced: %s", def.name, why);
            continue;
        }
        DaliLightOutput *output = spares_[i].output;
        output->set_target(def.target_type, def.target_address);
        if (def.min_level != 0u) output->set_min_level_override(def.min_level);
        if (def.max_level != 0u) output->set_max_level_override(def.max_level);
        if (def.curve != DALI_LIGHT_CURVE_AUTO) output->set_dimming_curve_override(def.curve);
        output->set_member_groups(def.member_groups);
        output->set_dali_component(parent_);
        if (def.query_address != DALI_LIGHT_NO_QUERY) output->set_query_address(def.query_address);
        spares_[i].state->put_to_use(def.name);
    }
}

void DaliSpareLights::dump_config()
{
    ESP_LOGCONFIG(TAG, "Lights set up on this device: %u of %u spares in use",
                  (unsigned) running_.count, (unsigned) running_.max);
}

/* The preferences API is this task's; the shell waits for it in hand_over_(). */
void DaliSpareLights::loop()
{
    const Job job = job_.load(std::memory_order_acquire);
    if (job == Job::NONE) return;

    bool ok = false;
    if (job == Job::SAVE) {
        auto record = std::unique_ptr<Record>(new (std::nothrow) Record());
        if (record) {
            record->magic = LIGHTS_MAGIC;
            record->len = dali_lights_encode(&edited_, record->blob, sizeof(record->blob));
            ok = record->len > 0u && pref_.save(record.get()) && global_preferences->sync();
        }
    } else {
        uint8_t left_over;
        ok = load_(&edited_, &left_over);
    }
    job_ok_.store(ok, std::memory_order_relaxed);
    job_.store(Job::NONE, std::memory_order_release);
}

bool DaliSpareLights::hand_over_(Job job)
{
    const uint32_t start = millis();
    job_.store(job, std::memory_order_release);
    while (job_.load(std::memory_order_acquire) != Job::NONE) {
        if (millis() - start >= LIGHTS_JOB_TIMEOUT_MS) return false;
        vTaskDelay(1);
    }
    return job_ok_.load(std::memory_order_relaxed);
}

/* ── The shell's side ────────────────────────────────────────────────────── */

DaliLightList *DaliSpareLights::lights_edit(DaliLightsState *state)
{
    /* A job that timed out may still be reading the list. */
    if (job_.load(std::memory_order_acquire) != Job::NONE) return nullptr;
    state->unsaved = dali_lights_sum(&edited_) != stored_sum_;
    state->needs_restart = stored_sum_ != running_sum_;
    return &edited_;
}

const char *DaliSpareLights::light_taken(const DaliLightDef &def) { return in_the_way_(def); }

bool DaliSpareLights::light_yaml_at(uint8_t index, DaliLightYaml *out)
{
    if (index >= yaml_count_) return false;
    const DaliBusLight *light = dali_registry_light_at(index);
    if (light == nullptr) return false;
    DaliLightConfig cfg{};
    light->describe_config(&cfg);
    out->name = cfg.name;
    out->target = {static_cast<DaliAddressType>(cfg.target_type), cfg.target_address};
    return true;
}

bool DaliSpareLights::lights_keep(DaliLightsKeep what)
{
    if (!hand_over_(what == DALI_LIGHTS_SAVE ? Job::SAVE : Job::LOAD)) return false;
    stored_sum_ = dali_lights_sum(&edited_);
    if (what == DALI_LIGHTS_SAVE) {
        ESP_LOGI(TAG, "%u lights stored on this device%s", (unsigned) edited_.count,
                 stored_sum_ != running_sum_ ? "; the next start announces them" : "");
    }
    return true;
}

}  // namespace dali
}  // namespace esphome
