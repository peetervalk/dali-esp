#pragma once

/*
 * dali_spare_lights.h — lights set up on the device
 *
 * ESPHome creates its entities in generated code and refuses to create one
 * later, by static_assert. So `spares: N` under a `light:` entry has codegen make
 * N DALI lights that belong to nothing, internal and never announced. At each
 * start this gives the ones the operator has set up a name and a target, before
 * anything has looked at them. To the rest of the component such a light is then
 * no different from one in the YAML.
 *
 * ── What this leans on ──────────────────────────────────────────────────────
 *
 * EntityBase::configure_entity_(), which is protected and written for generated
 * code. DaliSpareLightState reaches it by deriving from LightState. It takes a
 * name that outlives the entity, and a key of 0 to have the key worked out from
 * the name at run time, as it has since before 2026.9.0. ESPHome promises
 * neither. If a release takes this away it does so at compile time, for builds
 * with spares only: nothing here is in a build without them.
 *
 * ── When ────────────────────────────────────────────────────────────────────
 *
 * LightState::setup() reads the entity's key, to restore its state, and the API
 * lists the entities once a client connects. DaliComponent::setup() reads the
 * light table. This comes up before all three. An entity cannot be renamed or
 * hidden after that, so an edit waits for the next start.
 */

#include "dali_light_output.h"
#include "../dali_component.h"

#include "esphome/core/component.h"
#include "esphome/core/preferences.h"

extern "C" {
#include "../../../../components/dali/dali_lights.h"
}

#include <atomic>

namespace esphome {
namespace dali {

class DaliSpareLightState : public light::LightState {
 public:
  using LightState::LightState;

  // Announce this entity under `name`, which must outlive it. Before setup().
  void put_to_use(const char *name) { this->configure_entity_(name, 0u, 0u); }

  // A line per spare that is nothing yet would bury the lights that are.
  void dump_config() override {
    if (!this->is_internal()) LightState::dump_config();
  }
};

// One entity codegen made, both halves of it.
struct DaliSpareLight {
  DaliLightOutput     *output;
  DaliSpareLightState *state;
};

class DaliSpareLights : public Component, public DaliLightStore {
 public:
  void set_dali_component(DaliComponent *parent) { parent_ = parent; }
  // Arrays of `max` that codegen sizes to the YAML's `spares:`. `running` holds
  // the lights this start put to use, and their names are the entities' own.
  void set_storage(DaliSpareLight *spares, DaliLightDef *running, DaliLightDef *edited,
                   uint8_t max) {
    spares_ = spares;
    running_ = {running, 0u, max};
    edited_ = {edited, 0u, max};
  }
  void add_spare(DaliLightOutput *output, DaliSpareLightState *state) {
    if (made_ < running_.max) spares_[made_++] = {output, state};
  }

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::HARDWARE + 1.0f; }

  // DaliLightStore, on the shell task.
  DaliLightList *lights_edit(DaliLightsState *state) override;
  const char    *light_taken(const DaliLightDef &def) override;
  bool           light_yaml_at(uint8_t index, DaliLightYaml *out) override;
  bool           lights_keep(DaliLightsKeep what) override;

 protected:
  // The record's size does not follow `spares:`, because ESPHome does not load a
  // preference whose size has changed.
  struct Record {
    uint32_t magic;
    uint32_t len;
    uint8_t  blob[DALI_LIGHTS_BLOB_MAX];
  };
  enum class Job : uint8_t { NONE = 0, SAVE, LOAD };

  bool is_spare_(const light::LightState *state) const;
  // Why an entity of the YAML's stands in the way of `def`, or null.
  const char *in_the_way_(const DaliLightDef &def) const;
  // Read the stored list. False when what is stored cannot be used.
  bool load_(DaliLightList *list, uint8_t *left_over);
  // Have loop() do a job, and wait for it.
  bool hand_over_(Job job);

  DaliComponent *parent_{nullptr};
  DaliSpareLight *spares_{nullptr};
  uint8_t        made_{0};
  // How many lights the YAML itself registered; they come first in the table.
  uint8_t        yaml_count_{0};
  DaliLightList  running_{};
  // Written by the shell task, and by loop() for it while job_ is up.
  DaliLightList  edited_{};
  // dali_lights_sum() of what this start put to use, and of what is stored now.
  uint32_t       running_sum_{0};
  uint32_t       stored_sum_{0};

  ESPPreferenceObject pref_;
  std::atomic<Job>    job_{Job::NONE};
  std::atomic<bool>   job_ok_{false};
};

}  // namespace dali
}  // namespace esphome
