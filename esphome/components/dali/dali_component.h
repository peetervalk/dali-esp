#pragma once

#include "esphome/core/component.h"
#include "esphome/core/entity_base.h"
#include "esphome/core/hal.h"
#include "esphome/core/preferences.h"
#include "esphome/core/version.h"
#include "../../../components/dali/dali_refresh_cursor.h"

extern "C" {
#include "../../../components/dali/dali_frame.h"  // DaliError
#include "../../../components/dali/dali_cli.h"    // DaliCliTokens
#include "../../../components/dali/dali_discovery.h"
#include "../../../components/dali/dali_lights.h"    // DaliLightList
#include "../../../components/dali/dali_rules.h"     // DaliRuleSet
#include "../../../components/dali/dali_snapshot.h"  // DALI_SNAPSHOT_BLOB_MAX
}

#include <atomic>
#include <cstdint>

// Forward declarations — full includes are in the .cpp files.
namespace esphome { namespace text_sensor { class TextSensor; } }

namespace esphome {
namespace dali {

/*
 * The `shell:` sub-block, which DaliShellServer owns rather than
 * DaliComponent. Passed in at export time so the component does not need a
 * back-reference to a front end it otherwise knows nothing about.
 */
struct DaliShellConfigInfo {
  uint16_t port;       // 0 when the TCP binding is off
  bool     encrypted;  // `encryption:` is set; the key itself is not passed
  uint32_t idle_timeout_s;
  bool     allow_commissioning;
  // The `web:` sub-block. web_port is 0 when there is none.
  uint16_t           web_port;
  const char *const *web_allowed_hosts;
  uint8_t            web_allowed_host_count;
};

/*
 * The shell's per-instance input-device lookup, as `export config` receives
 * it. Declared here rather than pulled in from dali_shell.h for the same
 * reason DaliShellConfigInfo is: that header is the diagnostic shell's whole
 * interface, and this component needs two names out of it. The definition
 * there is canonical; a drift between them is a compile error at the one
 * place both headers are in scope, DaliShellServer::export_config_cb.
 */
using DaliShellInputLookupFn = bool (*)(uint8_t addr,
                                        DaliDiscoveryInputDevice *out);

/*
 * An entity's name as a C string that lives as long as the program does.
 * DaliLightConfig and DaliSensorConfig need that, because they carry the
 * pointer out of describe_config().
 *
 * ESPHome 2026.11.0 deprecates get_name() and removes it in 2027.5.0. The
 * replacement it suggests, get_name_to(), may return a pointer into the
 * caller's buffer, which would not outlive describe_config().
 *
 * This component builds only for the ESP32, where flash is memory-mapped. On
 * 2026.11 there, get_name_progmem().progmem_ptr() is the same pointer
 * get_name().c_str() returns, so neither branch changes what is printed.
 *
 * None of the new accessors exists before 2026.11.0. Delete the second branch
 * when manifest.json's floor reaches that version.
 */
inline const char *entity_name(const EntityBase *entity) {
  if (entity == nullptr) return "";
#if ESPHOME_VERSION_CODE >= VERSION_CODE(2026, 11, 0)
  return entity->get_name_progmem().progmem_ptr();
#else
  return entity->get_name().c_str();
#endif
}

/*
 * What a light entity was configured with, as `export config` needs to print
 * it back. Every field is the value the YAML set, not the value in force: a
 * scan may have supplied a query address the config did not, and printing the
 * derived one would turn a discovered fact into a hand-written line the
 * operator never wrote and cannot re-derive.
 */
struct DaliLightConfig {
  const char *name;             // entity name; never null
  uint8_t     target_type;      // DaliAddressType
  uint8_t     target_address;
  uint8_t     query_address;    // 0xFF when the YAML set none
  uint16_t    member_groups;    // bit N = member of group N
  bool        has_min_level;
  uint8_t     min_level;
  bool        has_max_level;
  uint8_t     max_level;
  bool        has_dimming_curve;
  uint8_t     dimming_curve;    // DaliDimCurve
};

/* As above, for an input sensor entity. */
struct DaliSensorConfig {
  const char *name;             // entity name; never null
  uint8_t     address;
  uint8_t     instance;
  uint32_t    poll_interval_s;
  bool        poll_on_event;
  uint8_t     value_bytes;
  float       scale;
  float       offset;
};

/*
 * Minimal interface used by DaliComponent to update light entity state from
 * the DALI bus (dispatch snooping and QUERY_ACTUAL_LEVEL replies).
 * DaliLightOutput implements this; dali_component.cpp never needs to include
 * the light output header.
 */
class DaliBusLight {
 public:
  virtual ~DaliBusLight() = default;
  // Report the configuration this entity was built from. Read-only, loop task.
  virtual void describe_config(DaliLightConfig *out) const = 0;
  virtual void    mark_state_from_bus(bool is_on, uint8_t level) = 0;
  virtual void    apply_bus_state() = 0;
  // Collect the scheduler completion for any in-flight command, then admit at
  // most one pending write. Called every loop, scan or not; the implementation
  // gates its own transmission on the scan.
  virtual void    flush_pending_write() = 0;
  virtual uint8_t get_query_address() const = 0;
  // Loop task only. Logical intent remains owned by the entity while a new
  // profile is acquired; raw levels from older generations cannot be sent.
  virtual void begin_level_profile_update(uint32_t generation) = 0;
  virtual void set_level_profile(const DaliLevelProfile &profile,
                                 uint32_t generation) = 0;
};

/*
 * Minimal interface used by DaliComponent to poll input device instances and
 * transfer values to ESPHome sensor entities (DALI task → loop task mailbox).
 * DaliInputSensor implements this; dali_component.cpp never needs to include
 * the sensor/ subdirectory header.
 */
class DaliBusSensor {
 public:
  virtual ~DaliBusSensor() = default;
  // Report the configuration this entity was built from. Read-only, loop task.
  virtual void     describe_config(DaliSensorConfig *out) const = 0;
  virtual uint8_t  get_address()         const = 0;
  virtual uint8_t  get_instance()        const = 0;
  virtual uint32_t get_poll_interval_s() const = 0;
  virtual bool     get_poll_on_event()   const = 0;
  virtual uint8_t  get_value_bytes()     const = 0;
  virtual uint32_t get_last_poll_ms()    const = 0;
  virtual void     set_last_poll_ms(uint32_t ms) = 0;
  virtual void     mark_raw_value(uint16_t raw)  = 0;
  virtual void     apply_value()                 = 0;
};

/*
 * Lights set up on the device, as the shell reaches them. DaliSpareLights
 * implements this in light/, which is in a build only when a light is; without
 * `spares:` there is none. DaliShellHooks in dali_shell.h says what each of these
 * promises.
 */
class DaliLightStore {
 public:
  virtual ~DaliLightStore() = default;
  virtual DaliLightList *lights_edit(DaliLightsState *state) = 0;
  virtual const char    *light_taken(const DaliLightDef &def) = 0;
  virtual bool           light_yaml_at(uint8_t index, DaliLightYaml *out) = 0;
  virtual bool           lights_keep(DaliLightsKeep what) = 0;
};

class DaliComponent : public Component {
 public:
  void set_pins(uint8_t tx_pin, uint8_t rx_pin) {
    tx_pin_ = tx_pin;
    rx_pin_ = rx_pin;
  }

  void set_poll_interval(uint32_t seconds) { poll_interval_s_ = seconds; }

  void setup() override;
  void loop() override;
  void dump_config() override;

  float get_setup_priority() const override { return setup_priority::HARDWARE; }

  // ── Core actions (callable from loop-task press handlers) ───────────────

  void start_scan();
  void start_refresh();
  // Cold-start group seed: ask the bus which addresses are in the groups the
  // configured group lights target, so `query_address` does not have to be
  // written into the YAML. Armed by setup() only when no membership snapshot
  // was restored from flash, and only for groups an explicit query_address did
  // not already answer for. Pumped from loop(); disarms itself.
  void arm_group_seed_sweep();
  void pump_group_seed_sweep();
  bool is_scan_running() const {
    return scan_running_.load(std::memory_order_acquire);
  }

  // Exclusive bus access for a long-running workflow started outside this
  // component — currently a shell session's scan or commissioning walk. Reuses
  // the scan gate rather than adding a second one, so a shell scan pauses the
  // light refresh pump and the diagnostic buttons exactly as a button-initiated
  // scan does, and the two cannot run at once.
  //
  // A true return also means the scheduler has drained: nothing the component
  // queued before the claim is still ahead of the caller's first frame. Blocks
  // for up to a few seconds while that happens, so it must not be called from
  // the loop task.
  //
  // Returns false when the bus is already claimed, or when queued traffic does
  // not drain in time. Every true must be matched by one release_bus().
  // Callable from a worker task.
  bool try_claim_bus(const char *what);
  void release_bus();
  // Blink diag_address_ between max and min for 10 s to identify a fixture,
  // then put back the level it read before the first half-blink.
  void start_identify();
  // Record unsolicited bus frames for 30 s; publish result to couplers_result_.
  void start_find_couplers();
  // Direct control using the current diag_address_ (short address).
  void send_diag_on();
  void send_diag_off();
  void send_diag_max();
  void send_diag_min();
  // Query ACTUAL_LEVEL for diag_address_ and publish result to scan_status_.
  void send_diag_refresh();

  // ── Diagnostic target address (set by DaliAddressNumber, loop task) ─────

  void    set_diag_address(uint8_t a) { diag_address_ = a; }
  uint8_t get_diag_address() const    { return diag_address_; }

  // ── Optional text sensors ────────────────────────────────────────────────

  void set_scan_status_sensor(text_sensor::TextSensor *s)     { scan_status_     = s; }
  void set_scan_result_sensor(text_sensor::TextSensor *s)     { scan_result_     = s; }
  void set_yaml_result_sensor(text_sensor::TextSensor *s)     { yaml_result_     = s; }
  void set_couplers_result_sensor(text_sensor::TextSensor *s) { couplers_result_ = s; }
  void set_bus_monitor_sensor(text_sensor::TextSensor *s)     { bus_monitor_     = s; }
  void set_command_result_sensor(text_sensor::TextSensor *s)  { command_result_  = s; }
  void set_bus_fault_sensor(text_sensor::TextSensor *s)       { bus_fault_       = s; }

  // ── Text command interface ──────────────────────────────────────────────────

  // Parse and execute a DALI command line (called from the loop task).
  //
  // Verbs, argument forms, and the named command tables are shared with the
  // native CLI via dali_cli.h; see s_console_commands in the .cpp for the
  // subset this surface implements. Argument counts are checked against that
  // table before a handler runs, so a trailing token is rejected rather than
  // ignored.
  void execute_command(const std::string &cmd);

  // ── Callbacks (called from the worker tasks) ─────────────────────────────

  // Called from the scan task before scan_done_ gate fires.
  void set_scan_result_pending(const char *summary);
  void set_scan_yaml_pending(const char *yaml);
  // Called from scan task when finished.
  void on_scan_complete(uint8_t count, bool success, bool data_complete);
  // Returns bitmask of DALI groups that had frames observed during last coupler scan.
  uint16_t get_coupler_group_mask() const;
  // Called from the scan task after a successful scan — replaces the
  // runtime group-membership table (masks[g] = bitmask of short addresses
  // currently in group g) used to auto-select query_address in start_refresh().
  // Rejects partial/unverified observations so they cannot overwrite and
  // persist the previous known-good group map.
  bool set_group_membership_snapshot(const uint64_t masks[16], uint16_t verified,
                                     uint64_t observed_gear);
  // Rebuild the group-membership table from a completed inventory. Called by
  // the scan task and by a shell session after `discover` or `commission` —
  // both produce the same inventory, so both are entitled to publish it, and a
  // shell walk that changed which addresses exist no longer leaves the table
  // asserting the previous bus. Returns false, changing nothing, when the
  // inventory's group data is incomplete or does not cover what is already
  // known; see set_group_membership_snapshot(). Callable from a worker task.
  bool apply_inventory_snapshot(const DaliDiscoveryInventory *inventory);
  // One addressed configuration command was accepted for transmission. Applies
  // whatever it invalidated: group membership, a cached level profile, or —
  // for a short address that moved — a warning that only a scan can resolve.
  // Both command surfaces route through this, so neither can update a cache
  // the other forgets. Callable from a worker task; writes to caches the loop
  // task owns are deferred to loop().
  void on_config_applied(DaliTarget target, DaliCommandId id, uint8_t param);
  void on_short_address_moved(uint8_t from, uint8_t to);
  void on_short_address_cleared(uint8_t addr);
  // An instance configuration write went to the control device at `addr`
  // (`instance` is the instance byte as sent). Re-reads the source profile of
  // every sensor there. Callable from a worker task.
  void on_instance_config_applied(uint8_t addr, uint8_t instance);
  // Called by the scan task before on_scan_complete(). Copies only control-gear
  // profile metadata; scan_done_'s release/acquire handoff publishes the copy.
  void set_scan_level_profile_snapshot(const DaliDiscoveryInventory *inventory);
  // Called by DaliLightOutput during codegen init (setup phase, loop task).
  void register_light(uint8_t target_type, uint8_t target_address,
                      uint16_t member_groups, DaliBusLight *light);
  // Called by DaliInputSensor during codegen init (setup phase, loop task).
  void register_input_sensor(DaliBusSensor *sensor);
  // Called once per headless_dispatch entry during codegen init (setup phase).
  // group_kind is a DaliDispatchGroupKind; instance_type 0xFF matches any type.
  void add_dispatch_entry(uint8_t frame_kind, uint8_t address_kind, uint8_t address,
                          uint16_t event_information, uint8_t instance,
                          uint8_t output_type, uint8_t output_address,
                          uint8_t action, uint8_t scene,
                          uint8_t group_kind = 0u, uint8_t instance_type = 0xFFu);

  // ── Configuration export (dali_config_export.cpp) ───────────────────────
  //
  // Print the `dali:` block, and the light/sensor platform entries that name
  // it, as the YAML that would rebuild this device. Everything comes from live
  // state — the source YAML is a host-side artefact that never reaches the
  // ESP32 — so what it prints is what the firmware is actually running, which
  // is the more useful of the two when they disagree.
  //
  // `shell` describes the session's own front end, which is configured on
  // DaliShellServer rather than here; null omits the `shell:` sub-block.
  // `inventory` is the last scan, or null when none has run: gear the bus
  // reported but no entity covers is emitted commented out, so a re-export
  // proposes the additions without silently enabling them.
  // `input_lookup` reaches the caller's per-instance input-device detail, the
  // type and resolution an uncovered instance needs to be drafted rather than
  // merely counted; null falls back to reporting instance counts.
  //
  // Runs on the shell task, not the loop task. It only reads entity
  // configuration, which is written once during setup() and never after.
  void export_config_yaml(const DaliCliOut *out,
                          const DaliShellConfigInfo *shell,
                          const DaliDiscoveryInventory *inventory,
                          DaliShellInputLookupFn input_lookup);

  // Address-backup persistence for the shell's `backup`/`restore` verbs. The
  // shell owns the snapshot and its codec; these store and return the opaque
  // blob. `len` is at most DALI_SNAPSHOT_BLOB_MAX on save, and on load carries
  // the buffer size in and the stored size out. False from load means nothing
  // is stored, which is an ordinary cold start rather than a fault.
  //
  // Both run on the shell task. The preferences API is loop-task only, so the
  // write is handed to loop() the way group membership is rather than being
  // issued from here.
  bool save_address_backup(const uint8_t *buf, uint32_t len);
  bool load_address_backup(uint8_t *buf, uint32_t *len);

  // ── Dispatch rules (the shell's `rule` verb and `export rules`) ─────────
  //
  // `headless_dispatch:` in the YAML is where the rules start. A set stored on
  // the device replaces it whole, so one of the two runs and never a mixture.
  // See DaliShellHooks in dali_shell.h for what each of these promises.
  //
  // All three run on the shell task, and only there: the running set is that
  // task's once setup() is over. The DALI task copies it into the table it
  // dispatches from, and loop() writes the flash; both are waited for.
  void rules_get(DaliRuleSet *out, DaliRulesState *state) const;
  bool rules_apply(const DaliRuleSet *set);
  bool rules_keep(DaliRulesKeep what);

  // ── Lights set up on the device ─────────────────────────────────────────
  void set_light_store(DaliLightStore *store) { light_store_ = store; }
  // Null in a build without spares.
  DaliLightStore *light_store() const { return light_store_; }

  // Restart the device from loop(), once the caller has had time to say so.
  // Callable from any task.
  void restart_soon() { restart_asked_ms_.store(millis() | 1u, std::memory_order_release); }

 protected:
  uint8_t tx_pin_{18};
  uint8_t rx_pin_{19};

  // Text sensors (loop task only).
  text_sensor::TextSensor *scan_status_{nullptr};
  text_sensor::TextSensor *scan_result_{nullptr};
  text_sensor::TextSensor *yaml_result_{nullptr};
  text_sensor::TextSensor *couplers_result_{nullptr};
  text_sensor::TextSensor *bus_monitor_{nullptr};
  text_sensor::TextSensor *command_result_{nullptr};
  text_sensor::TextSensor *bus_fault_{nullptr};

  // Bus fault tracking (loop task only; reads volatile g_dali_stats).
  // last_bus_fault_count_ is the cumulative history already reported;
  // bus_fault_recovered_ plus the tx_frames_ok watermark taken when the fault
  // was seen give current availability, which the cumulative counter cannot.
  uint32_t last_bus_fault_count_{0u};
  uint32_t tx_ok_at_bus_fault_{0u};
  bool     bus_fault_recovered_{true};

  // Scheduler queue drop tracking (loop task only). Cumulative rejections already
  // reported, so only newly dropped work produces a log line.
  uint32_t last_queue_rejected_full_{0u};
  uint32_t last_queue_rejected_busy_{0u};

  // Scan state (the scan task writes, the loop task reads via atomic gate).
  std::atomic<bool>    scan_done_{false};
  std::atomic<bool>    scan_running_{false};
  std::atomic<uint8_t> scan_count_{0};
  std::atomic<bool>    scan_success_{false};
  std::atomic<bool>    scan_data_complete_{false};

  // Periodic poll (loop task only).
  uint32_t poll_interval_s_{0};
  uint32_t last_poll_ms_{0};
  bool     boot_query_done_{false};
  DaliRefreshCursor refresh_cursor_{};
  bool     refresh_queue_blocked_{false};
  // Set by release_bus() on a worker task, consumed by loop(), which
  // is what keeps refresh_cursor_ single-owner while still letting a shell
  // workflow ask for a re-read when it puts the bus down.
  std::atomic<bool> external_refresh_request_{false};
  // Short addresses whose cached level profile a config edit invalidated, one
  // bit per address. Set by on_config_applied() from whichever task ran the
  // edit; drained by loop() before pump_refresh(), so the refresh that follows
  // re-reads rather than reusing what the edit just made wrong.
  std::atomic<uint64_t> external_profile_forget_mask_{0};

  // Deferred query after dim/scene (loop task only, signalled via module atomic).
  // The lights waiting for it, one bit per registry entry; zero is none.
  uint32_t deferred_query_lights_{0};
  uint32_t deferred_query_arm_ms_{0};

  // Diagnostic target — written and read exclusively on the loop task.
  uint8_t diag_address_{0};

  // Identify blink (loop task only).
  bool     identify_active_{false};
  uint8_t  identify_address_{0};
  uint32_t identify_start_ms_{0};
  uint32_t identify_last_ms_{0};
  bool     identify_phase_{false};
  bool     identify_level_asked_{false};  // the pre-blink level query is queued
  bool     identify_blinked_{false};      // at least one half-blink was queued
  bool     identify_scan_paused_{false};
  uint32_t identify_scan_pause_ms_{0};

  // Find couplers timer (loop task); active flag is the module-level atomic.
  uint32_t find_couplers_end_ms_{0};
  bool     find_couplers_collect_{false};  // waits for DALI-task stop acknowledgement

  // Input sensor boot query (loop task only).
  bool boot_sensor_query_done_{false};

  // Group-membership persistence (loop task only). Snapshot of s_group_members +
  // verified mask, saved to flash whenever a scan or console group edit dirties
  // the table so it survives reboots. Loaded once in setup().
  ESPPreferenceObject group_pref_;
  // Address backup for `backup`/`restore`. Opaque blob owned by the shell.
  ESPPreferenceObject backup_pref_;
  DaliLightStore *light_store_{nullptr};
  // When restart_soon() was called; 0 when it has not been.
  std::atomic<uint32_t> restart_asked_ms_{0};
  // The dispatch rules set on this device, if any.
  ESPPreferenceObject rules_pref_;
  // Take the YAML's rules as the running set, or the stored ones in their place.
  void load_rules_();
  bool store_rules_(uint32_t len);
  // Load persisted membership into the runtime table; true if valid data applied.
  bool load_group_membership();
  // Write the current runtime table to flash.
  void save_group_membership();
  // Admit at most one eligible light query per loop; queue pressure retains the
  // cursor so that the same entry is retried instead of being dropped.
  void pump_refresh();
  // Apply the scan task's level-profile snapshot on the loop task.
  void apply_scan_level_profile_snapshot_();
  // Surface a rejected diagnostic-button enqueue; no-op on DALI_OK.
  void report_diag_enqueue_(const char *what, DaliError err);
  // Publish current bus availability alongside its cumulative fault count.
  void update_bus_fault_();
  // Queue the frame that ends an identify blink; false to retry next tick.
  bool finish_identify_(uint32_t overdue_ms);

  // Console verb handlers. Split out of execute_command() only for length;
  // each is called with the resolved token list and runs on the loop task.
  void console_queue_(const DaliCliTokens &tokens);
  void console_group_(const DaliCliTokens &tokens);
  void console_raw_(const DaliCliTokens &tokens, bool send_twice, void *ctx);
  void console_special_(const DaliCliTokens &tokens, void *ctx);
  void console_dt6_(const DaliCliTokens &tokens, void *ctx);
  void console_memread_(const DaliCliTokens &tokens, void *ctx);
  void console_devmem_(const DaliCliTokens &tokens, void *ctx);
  void console_iquery_(const DaliCliTokens &tokens, void *ctx);
  void console_iconfig_(const DaliCliTokens &tokens);
  void console_vendor_(const DaliCliTokens &tokens, void *ctx);
  // Log a warning when the scheduler's cumulative rejection counters advance.
  void report_queue_drops_();
};

}  // namespace dali
}  // namespace esphome
