#include "unity.h"
#include "dali_discovery.h"

#include <string.h>

typedef struct {
    bool      present[DALI_SHORT_ADDRESS_COUNT];
    uint8_t   status[DALI_SHORT_ADDRESS_COUNT];
    bool      malformed[DALI_SHORT_ADDRESS_COUNT];
    int       bus_error_addr;
    DaliError bus_error;
    /* How many status queries to bus_error_addr fail; 0 means every one. */
    uint32_t  bus_error_count;
    uint32_t  bus_error_hits;
    uint32_t  tx_count;
    uint32_t  sequence_count;
    uint32_t  query_next_device_type_count;
    uint32_t  gear_memory_read_count;
    uint32_t  found_cb_count;
    uint8_t   found_cb_last_addr;
} MockDiscoveryBus;

typedef struct {
    uint32_t  data;
    uint8_t   bit_length;
    DaliError err;
    uint8_t   reply;
    uint8_t   reply_bits;
    bool      consumed;  /* entries are used once, enabling sequential reads of the same frame */
} MockScriptReply;

static MockDiscoveryBus s_bus;
static MockScriptReply  s_script[160];
static uint8_t          s_script_count;

static bool is_status_query(const DaliFrame *frame, uint8_t *addr_out)
{
    if (frame == NULL || frame->bit_length != DALI_FORWARD_FRAME_BITS) {
        return false;
    }

    uint8_t address_byte = (uint8_t)((frame->data >> 8u) & 0xFFu);
    uint8_t opcode = (uint8_t)(frame->data & 0xFFu);
    if ((address_byte & 0x01u) == 0u || opcode != 0x90u) {
        return false;
    }

    uint8_t addr = (uint8_t)(address_byte >> 1u);
    if (addr >= DALI_SHORT_ADDRESS_COUNT) {
        return false;
    }

    if (addr_out != NULL) {
        *addr_out = addr;
    }
    return true;
}

static void add_reply(uint32_t data,
                      uint8_t bit_length,
                      DaliError err,
                      uint8_t reply,
                      uint8_t reply_bits)
{
    TEST_ASSERT_LESS_THAN_UINT8((uint8_t)(sizeof(s_script) / sizeof(s_script[0])),
                                s_script_count);
    s_script[s_script_count++] = (MockScriptReply){
        .data = data,
        .bit_length = bit_length,
        .err = err,
        .reply = reply,
        .reply_bits = reply_bits,
    };
}

static DaliError mock_transact(const DaliFrame *frame,
                               bool needs_reply,
                               uint8_t retries_left,
                               bool send_twice,
                               DaliFrame *reply_out,
                               void *ctx)
{
    MockDiscoveryBus *bus = (MockDiscoveryBus *)ctx;
    (void)retries_left;
    TEST_ASSERT_NOT_NULL(bus);
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_FALSE(send_twice);
    bus->tx_count++;
    if (frame->bit_length == DALI_FORWARD_FRAME_BITS &&
        (uint8_t)(frame->data & 0xFFu) == 0xA7u) {
        bus->query_next_device_type_count++;
    }
    if (frame->bit_length == DALI_FORWARD_FRAME_BITS &&
        (uint8_t)(frame->data & 0xFFu) == 0xC5u) {
        bus->gear_memory_read_count++;
    }

    /* No-reply frames (e.g. DTR1/DTR0 memory setup) — just accept and return. */
    if (!needs_reply) {
        return DALI_OK;
    }

    TEST_ASSERT_NOT_NULL(reply_out);

    uint8_t addr = 0u;
    if (is_status_query(frame, &addr)) {
        if (bus->bus_error_addr == (int)addr &&
            (bus->bus_error_count == 0u ||
             bus->bus_error_hits < bus->bus_error_count)) {
            bus->bus_error_hits++;
            return bus->bus_error;
        }
        if (bus->malformed[addr]) {
            *reply_out = (DaliFrame){
                .data = bus->status[addr],
                .bit_length = DALI_FORWARD_FRAME_BITS,
            };
            return DALI_OK;
        }
        if (!bus->present[addr]) {
            return DALI_ERR_TIMEOUT;
        }
        *reply_out = (DaliFrame){
            .data = bus->status[addr],
            .bit_length = DALI_BACKWARD_FRAME_BITS,
        };
        return DALI_OK;
    }

    for (uint8_t i = 0u; i < s_script_count; i++) {
        if (!s_script[i].consumed &&
            s_script[i].data == frame->data &&
            s_script[i].bit_length == frame->bit_length) {
            s_script[i].consumed = true;
            if (s_script[i].err == DALI_OK) {
                *reply_out = (DaliFrame){
                    .data = s_script[i].reply,
                    .bit_length = s_script[i].reply_bits,
                };
            }
            return s_script[i].err;
        }
    }

    return DALI_ERR_TIMEOUT;
}

static DaliError mock_transact_sequence(const DaliSequence *seq,
                                        DaliSequenceResult *result_out,
                                        void *ctx)
{
    if (seq == NULL) {
        return DALI_ERR_INVALID;
    }

    MockDiscoveryBus *bus = (MockDiscoveryBus *)ctx;
    TEST_ASSERT_NOT_NULL(bus);
    bus->sequence_count++;

    DaliSequenceResult result = {
        .result = DALI_OK,
        .failed_step = DALI_SEQUENCE_NO_FAILED_STEP,
    };
    for (uint8_t i = 0u; i < seq->step_count; i++) {
        const DaliSequenceStep *step = &seq->steps[i];
        DaliFrame reply = {0u, 0u};
        DaliError err = mock_transact(&step->frame,
                                      step->needs_reply,
                                      step->retries_left,
                                      step->send_twice,
                                      step->needs_reply ? &reply : NULL,
                                      ctx);
        result.steps_run = (uint8_t)(i + 1u);
        if (err != DALI_OK) {
            result.result = err;
            result.failed_step = i;
            if (result_out != NULL) {
                *result_out = result;
            }
            return err;
        }
        if (step->needs_reply) {
            result.replies[i] = reply;
            result.reply_mask |= (uint8_t)(1u << i);
        }
    }

    if (result_out != NULL) {
        *result_out = result;
    }
    return DALI_OK;
}

/*
 * Enrichment detects "multiple device types" with a standalone QUERY DEVICE
 * TYPE, then runs the enumeration as one sequence that re-issues that query as
 * its own first step. Both replies have to be scripted.
 */
static void add_multi_device_type_replies(void)
{
    add_reply(0x0B99u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0xFFu,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B99u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0xFFu,
              DALI_BACKWARD_FRAME_BITS);
}

/*
 * The sequence has a fixed step count, so every QUERY NEXT DEVICE TYPE step is
 * transmitted regardless of where the list ended. Real gear keeps answering
 * 0xFE once it is exhausted; pad the script so the mock does the same and the
 * frame count stays independent of where parsing stopped.
 */
static void add_next_device_type_end_replies(uint8_t already_scripted)
{
    for (uint8_t i = already_scripted;
         i < DALI_DISCOVERY_DEVICE_TYPES_NEXT_STEPS;
         i++) {
        add_reply(0x0BA7u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0xFEu,
                  DALI_BACKWARD_FRAME_BITS);
    }
}

static void found_cb(uint8_t addr,
                     const DaliDiscoveryDeviceInfo *device,
                     void *ctx)
{
    MockDiscoveryBus *bus = (MockDiscoveryBus *)ctx;
    TEST_ASSERT_NOT_NULL(bus);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->present);
    TEST_ASSERT_TRUE(device->has_status);
    bus->found_cb_count++;
    bus->found_cb_last_addr = addr;
}

static DaliDiscoveryTransport transport(void)
{
    return (DaliDiscoveryTransport){
        .transact = mock_transact,
        .transact_sequence = mock_transact_sequence,
        .ctx = &s_bus,
    };
}

/*
 * The quiescence bracket, watched.
 *
 * Note what the plain transport above lacks: no delay_ms and no
 * transact_cleanup. That is not an oversight in the fixture — it is the shape
 * of the integration's own scan transport, the one caller that must never
 * quiesce, so the default fixture doubles as the vector for the refusal.
 */
typedef struct {
    uint32_t  start_count;
    uint32_t  stop_count;
    uint32_t  delay_count;
    uint32_t  last_delay_ms;
    uint32_t  tx_at_start;   /* bus tx_count when START went out */
    uint32_t  tx_at_stop;
    DaliError start_result;
    DaliError stop_result;
} MockQuiescence;

static MockQuiescence s_q;

/*
 * Built with the same builder the code under test uses, so this asserts that
 * the bracket was sent and when — not how the frame is encoded, which is
 * test_protocol's job.
 */
static bool is_device_broadcast(const DaliFrame *frame, DaliCommandId id)
{
    DaliFrame expected;
    if (frame == NULL ||
        dali_build_device_broadcast_command(id, &expected) != DALI_OK) {
        return false;
    }
    return frame->bit_length == expected.bit_length &&
           frame->data == expected.data;
}

static DaliError mock_quiesce_transact(const DaliFrame *frame,
                                       bool needs_reply,
                                       uint8_t retries_left,
                                       bool send_twice,
                                       DaliFrame *reply_out,
                                       void *ctx)
{
    if (is_device_broadcast(frame, DALI_CMD_START_QUIESCENT_MODE)) {
        TEST_ASSERT_TRUE(send_twice);
        TEST_ASSERT_FALSE(needs_reply);
        s_q.start_count++;
        s_q.tx_at_start = s_bus.tx_count;
        return s_q.start_result;
    }
    if (is_device_broadcast(frame, DALI_CMD_STOP_QUIESCENT_MODE)) {
        TEST_ASSERT_TRUE(send_twice);
        TEST_ASSERT_FALSE(needs_reply);
        s_q.stop_count++;
        s_q.tx_at_stop = s_bus.tx_count;
        return s_q.stop_result;
    }
    return mock_transact(frame, needs_reply, retries_left, send_twice,
                         reply_out, ctx);
}

static void mock_delay_ms(uint32_t ms, void *ctx)
{
    (void)ctx;
    s_q.delay_count++;
    s_q.last_delay_ms = ms;
}

static DaliDiscoveryTransport quiescing_transport(void)
{
    return (DaliDiscoveryTransport){
        .transact = mock_quiesce_transact,
        .transact_sequence = mock_transact_sequence,
        .transact_cleanup = mock_quiesce_transact,
        .delay_ms = mock_delay_ms,
        .ctx = &s_bus,
    };
}

static DaliDiscoveryScanOptions quiescing_options(void)
{
    return (DaliDiscoveryScanOptions){
        .quiesce_control_devices = true,
    };
}

void setUp(void)
{
    memset(&s_bus, 0, sizeof(s_bus));
    memset(&s_script, 0, sizeof(s_script));
    memset(&s_q, 0, sizeof(s_q));
    s_q.start_result = DALI_OK;
    s_q.stop_result = DALI_OK;
    s_bus.bus_error_addr = -1;
    s_bus.bus_error = DALI_ERR_BUS_STUCK;
    s_script_count = 0u;
}

void tearDown(void) {}

/* A walk lets other senders go first, for as long as it runs and no longer. */
static bool     s_yield_on;
static uint32_t s_yield_calls;
static uint32_t s_yield_tx_at_on;

static void mock_yield(bool on, void *ctx)
{
    TEST_ASSERT_EQUAL_PTR(&s_bus, ctx);
    TEST_ASSERT_TRUE(on != s_yield_on);
    s_yield_on = on;
    s_yield_calls++;
    if (on) {
        s_yield_tx_at_on = s_bus.tx_count;
    }
}

void test_scan_yields_the_bus_while_it_walks(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_yield_on = false;
    s_yield_calls = 0u;
    s_bus.present[5] = true;

    DaliDiscoveryTransport t = transport();
    t.yield = mock_yield;
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));
    TEST_ASSERT_EQUAL_UINT32(2u, s_yield_calls);
    TEST_ASSERT_FALSE(s_yield_on);
    TEST_ASSERT_EQUAL_UINT32(0u, s_yield_tx_at_on);

    /* A walk the bus ends must not leave it on. */
    s_bus.bus_error_addr = 3;
    s_bus.bus_error = DALI_ERR_BUS_STUCK;
    TEST_ASSERT_NOT_EQUAL(DALI_OK,
                          dali_discovery_scan(&inventory, &t, NULL, NULL, &found));
    TEST_ASSERT_EQUAL_UINT32(4u, s_yield_calls);
    TEST_ASSERT_FALSE(s_yield_on);
}

void test_scan_records_responders_and_callback(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.present[5] = true;
    s_bus.status[5] = 0x80u;
    s_bus.present[12] = true;
    s_bus.status[12] = 0x00u;

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, found_cb, &s_bus, &found));

    TEST_ASSERT_TRUE(inventory.valid);
    TEST_ASSERT_EQUAL_UINT8(2u, found);
    TEST_ASSERT_EQUAL_UINT8(2u, inventory.found_count);
    /* 64 status + per found device (all queries timeout):
     *  groups-0-7(1), device_type(1), version(1), actual_level(1),
     *  profile MIN(1; MAX is skipped after the timeout), num_instances(1),
     *  bank0 identity attempt: DTR1(1)+DTR0(1)+READ(1), then the block read's
     *    byte-at-a-time retry of its first byte: DTR1(1)+DTR0(1)+READ(1),
     *    which times out too and ends the identity read,
     *  scene-levels: QUERY_SCENE_LEVEL 0-15(16)
     * + 62 QUERY_NUMBER_OF_INSTANCES probes for the 62 absent addresses */
    TEST_ASSERT_EQUAL_UINT32(2u * DALI_SHORT_ADDRESS_COUNT + 2u * 28u - 2u,
                             s_bus.tx_count);
    TEST_ASSERT_EQUAL_UINT32(2u, s_bus.found_cb_count);
    TEST_ASSERT_EQUAL_UINT8(12u, s_bus.found_cb_last_addr);

    const DaliDiscoveryDeviceInfo *device =
        dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->present);
    TEST_ASSERT_TRUE(device->has_status);
    TEST_ASSERT_EQUAL_HEX8(0x80u, device->status);
    TEST_ASSERT_FALSE(dali_discovery_inventory_get(&inventory, 6u)->present);
}

void test_scan_ignores_timeouts_and_malformed_slots(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.malformed[2] = true;
    s_bus.status[2] = 0xAAu;
    s_bus.present[3] = true;
    s_bus.status[3] = 0x55u;

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_TRUE(inventory.valid);
    TEST_ASSERT_EQUAL_UINT8(1u, found);
    TEST_ASSERT_FALSE(dali_discovery_inventory_get(&inventory, 2u)->present);
    TEST_ASSERT_TRUE(dali_discovery_inventory_get(&inventory, 3u)->present);
}

void test_scan_aborts_on_bus_error(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 99u;

    s_bus.bus_error_addr = 4;
    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_ERR_BUS_STUCK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_FALSE(inventory.valid);
    TEST_ASSERT_EQUAL_UINT8(99u, found);
    /* 5 status queries (0..4) + 4 instance probes for absent addresses 0..3
     * before the bus-error at address 4 terminates the scan. */
    TEST_ASSERT_EQUAL_UINT32(9u, s_bus.tx_count);
}

void test_scan_records_undecodable_activity_and_keeps_scanning(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 99u;

    /* Address 0 answers with activity that cannot be decoded; address 5 holds a
     * perfectly ordinary device that the walk must still reach. */
    s_bus.bus_error_addr = 0;
    s_bus.bus_error = DALI_ERR_RX_ACTIVITY;
    s_bus.present[5] = true;
    s_bus.status[5] = 0x80u;

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, found_cb, &s_bus, &found));

    TEST_ASSERT_TRUE(inventory.valid);

    /* Undecodable activity is neither a device nor silence. */
    const DaliDiscoveryDeviceInfo *contested =
        dali_discovery_inventory_get(&inventory, 0u);
    TEST_ASSERT_NOT_NULL(contested);
    TEST_ASSERT_TRUE(contested->has_undecodable_activity);
    TEST_ASSERT_FALSE(contested->present);
    TEST_ASSERT_FALSE(contested->has_status);
    TEST_ASSERT_EQUAL_UINT8(1u, inventory.undecodable_count);

    /* It is not published as a discovery result. */
    TEST_ASSERT_EQUAL_UINT8(1u, found);
    TEST_ASSERT_EQUAL_UINT8(1u, inventory.found_count);
    TEST_ASSERT_EQUAL_UINT32(1u, s_bus.found_cb_count);
    TEST_ASSERT_EQUAL_UINT8(5u, s_bus.found_cb_last_addr);

    /* The walk continued past the contested address. */
    TEST_ASSERT_TRUE(dali_discovery_inventory_get(&inventory, 5u)->present);

    /* 64 status queries, 62 instance probes for the absent addresses, and 28
     * enrichment queries for the one device -- 25 plus the three frames of the
     * single-byte retry the failed bank0 block read makes before giving up.
     * Address 0 draws no instance probe: a second query into known-undecodable
     * activity buys nothing. */
    TEST_ASSERT_EQUAL_UINT32(64u + 62u + 28u, s_bus.tx_count);
}

void test_scan_records_undecodable_control_device_activity(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 99u;

    /*
     * Address 7 has no control gear -- QUERY STATUS times out -- and then draws
     * undecodable activity from the Part 103 instance probe. Two control devices
     * sharing a device short address is the expected cause.
     *
     * Before this was recorded, the probe treated anything that was not DALI_OK
     * as "no device", so a contested device address was invisible rather than
     * merely unreadable.
     */
    DaliFrame probe;
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_input_build_query_number_of_instances(7u, &probe));
    add_reply(probe.data, probe.bit_length, DALI_ERR_RX_ACTIVITY, 0u, 0u);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_TRUE(inventory.valid);

    const DaliDiscoveryDeviceInfo *entry =
        dali_discovery_inventory_get(&inventory, 7u);
    TEST_ASSERT_NOT_NULL(entry);
    TEST_ASSERT_TRUE(entry->has_undecodable_device_activity);
    TEST_ASSERT_EQUAL_UINT8(1u, inventory.undecodable_device_count);

    /* Not a device, and not present. */
    TEST_ASSERT_FALSE(entry->present);
    TEST_ASSERT_FALSE(entry->has_input_device);
    TEST_ASSERT_EQUAL_UINT8(0u, found);

    /*
     * And emphatically not a gear-space finding. The two address spaces are
     * independent, so this must not reserve gear address 7 -- commissioning
     * reads the gear flag, and reserving on the device flag would refuse a free
     * address for no reason.
     */
    TEST_ASSERT_FALSE(entry->has_undecodable_activity);
    TEST_ASSERT_EQUAL_UINT8(0u, inventory.undecodable_count);

    /* The walk carried on to the end. */
    TEST_ASSERT_EQUAL_UINT32(64u + 64u, s_bus.tx_count);
}

void test_scan_still_aborts_on_a_real_bus_error(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 99u;

    s_bus.bus_error_addr = 0;
    s_bus.bus_error = DALI_ERR_BUS_STUCK;
    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_ERR_BUS_STUCK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_FALSE(inventory.valid);
    TEST_ASSERT_EQUAL_UINT8(99u, found);
    TEST_ASSERT_EQUAL_UINT32(1u, s_bus.tx_count);
}

/*
 * A coupler press inside one reply window used to end a 45 s walk. A failure
 * that says nothing about the address is asked once more.
 */
void test_scan_asks_again_after_an_intervening_frame(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.present[4] = true;
    s_bus.bus_error_addr = 4;
    s_bus.bus_error = DALI_ERR_INTERVENED;
    s_bus.bus_error_count = 1u;
    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_TRUE(inventory.valid);
    TEST_ASSERT_EQUAL_UINT8(1u, found);
    TEST_ASSERT_TRUE(dali_discovery_inventory_get(&inventory, 4u)->present);
    TEST_ASSERT_EQUAL_UINT32(1u, s_bus.bus_error_hits);
}

/* The same for the RX ring overflowing: a local fault, not a bus fact. */
void test_scan_asks_again_after_an_rx_overflow(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.bus_error_addr = 9;
    s_bus.bus_error = DALI_ERR_OVERFLOW;
    s_bus.bus_error_count = 1u;
    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));
    TEST_ASSERT_TRUE(inventory.valid);
    TEST_ASSERT_FALSE(dali_discovery_inventory_get(&inventory, 9u)->present);
}

/*
 * Twice running still ends the walk: an address it could not read is not one
 * it may report free, and nothing yet records it as unreadable.
 */
void test_scan_stops_when_an_address_is_intervened_twice(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 99u;

    s_bus.present[4] = true;
    s_bus.bus_error_addr = 4;
    s_bus.bus_error = DALI_ERR_INTERVENED;
    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_ERR_INTERVENED,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_FALSE(inventory.valid);
    TEST_ASSERT_EQUAL_UINT8(99u, found);
    TEST_ASSERT_EQUAL_UINT32(2u, s_bus.bus_error_hits);
}

void test_query_status_rejects_bad_reply_width(void)
{
    uint8_t status = 0u;
    s_bus.malformed[7] = true;

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED,
                      dali_discovery_query_status(&t, 7u, &status));
}

void test_query_input_device_clamps_and_keeps_optional_timeouts(void)
{
    DaliDiscoveryInputDevice input;
    DaliDiscoveryTransport t = transport();

    add_reply(0x0BFE35u,
              DALI_EXTENDED_FRAME_BITS,
              DALI_OK,
              DALI_INPUT_MAX_INSTANCES + 2u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0080u,
              DALI_EXTENDED_FRAME_BITS,
              DALI_OK,
              DALI_INPUT_INSTANCE_TYPE_LIGHT,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0086u,
              DALI_EXTENDED_FRAME_BITS,
              DALI_OK,
              DALI_YES_RESPONSE,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0081u,
              DALI_EXTENDED_FRAME_BITS,
              DALI_OK,
              12u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0083u,
              DALI_EXTENDED_FRAME_BITS,
              DALI_OK,
              0x34u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0082u,
              DALI_EXTENDED_FRAME_BITS,
              DALI_OK,
              0u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0180u,
              DALI_EXTENDED_FRAME_BITS,
              DALI_OK,
              DALI_INPUT_INSTANCE_TYPE_OCCUPANCY,
              DALI_BACKWARD_FRAME_BITS);

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_query_input_device(&t, 5u, &input));

    TEST_ASSERT_TRUE(input.device.has_instance_count);
    TEST_ASSERT_EQUAL_UINT8(DALI_INPUT_MAX_INSTANCES + 2u,
                            input.device.instance_count);
    TEST_ASSERT_EQUAL_UINT8(DALI_INPUT_MAX_INSTANCES,
                            dali_discovery_input_visible_instance_count(&input));

    TEST_ASSERT_EQUAL(DALI_OK, input.instance_type_errors[0]);
    TEST_ASSERT_TRUE(input.device.instances[0].has_type);
    TEST_ASSERT_EQUAL(DALI_INPUT_ROLE_LIGHT, input.device.instances[0].role);
    TEST_ASSERT_TRUE(input.device.instances[0].has_enabled);
    TEST_ASSERT_TRUE(input.device.instances[0].enabled);
    TEST_ASSERT_TRUE(input.device.instances[0].has_resolution);
    TEST_ASSERT_EQUAL_UINT8(12u, input.device.instances[0].resolution);
    TEST_ASSERT_TRUE(input.device.instances[0].has_status);
    TEST_ASSERT_EQUAL_HEX8(0x34u, input.device.instances[0].status);
    TEST_ASSERT_TRUE(input.device.instances[0].has_error);
    TEST_ASSERT_EQUAL_UINT8(0u, input.device.instances[0].error);

    TEST_ASSERT_EQUAL(DALI_OK, input.instance_type_errors[1]);
    TEST_ASSERT_EQUAL(DALI_INPUT_ROLE_OCCUPANCY, input.device.instances[1].role);
    TEST_ASSERT_FALSE(input.device.instances[1].has_enabled);
    TEST_ASSERT_FALSE(input.device.instances[1].has_resolution);

    TEST_ASSERT_EQUAL(DALI_ERR_TIMEOUT, input.instance_type_errors[2]);
}

/* Event scheme, priority and the three instance-group slots, as `instances`
 * prints them. The slots are kept only as a full set. */
void test_query_input_device_reads_event_addressing(void)
{
    DaliDiscoveryInputDevice input;
    DaliDiscoveryTransport t = transport();

    add_reply(0x0BFE35u, DALI_EXTENDED_FRAME_BITS, DALI_OK, 2u,
              DALI_BACKWARD_FRAME_BITS);
    /* Instance 0: occupancy on scheme 2, priority 4, primary group 3. */
    add_reply(0x0B0080u, DALI_EXTENDED_FRAME_BITS, DALI_OK,
              DALI_INPUT_INSTANCE_TYPE_OCCUPANCY, DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B008Bu, DALI_EXTENDED_FRAME_BITS, DALI_OK, 2u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0084u, DALI_EXTENDED_FRAME_BITS, DALI_OK, 4u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0088u, DALI_EXTENDED_FRAME_BITS, DALI_OK, 3u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0089u, DALI_EXTENDED_FRAME_BITS, DALI_OK, 0xFFu,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B008Au, DALI_EXTENDED_FRAME_BITS, DALI_OK, 0xFFu,
              DALI_BACKWARD_FRAME_BITS);
    /* Instance 1: answers its primary group and then goes silent. */
    add_reply(0x0B0180u, DALI_EXTENDED_FRAME_BITS, DALI_OK,
              DALI_INPUT_INSTANCE_TYPE_LIGHT, DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0188u, DALI_EXTENDED_FRAME_BITS, DALI_OK, 7u,
              DALI_BACKWARD_FRAME_BITS);

    TEST_ASSERT_EQUAL(DALI_OK, dali_discovery_query_input_device(&t, 5u, &input));

    const DaliInputInstanceInfo *occ = &input.device.instances[0];
    TEST_ASSERT_TRUE(occ->has_event_scheme);
    TEST_ASSERT_EQUAL_UINT8(2u, occ->event_scheme);
    TEST_ASSERT_TRUE(occ->has_event_priority);
    TEST_ASSERT_EQUAL_UINT8(4u, occ->event_priority);
    TEST_ASSERT_TRUE(occ->has_instance_groups);
    TEST_ASSERT_EQUAL_UINT8(3u, occ->instance_groups[0]);
    TEST_ASSERT_EQUAL_HEX8(DALI_INPUT_INSTANCE_GROUP_NONE, occ->instance_groups[1]);
    TEST_ASSERT_EQUAL_HEX8(DALI_INPUT_INSTANCE_GROUP_NONE, occ->instance_groups[2]);

    const DaliInputInstanceInfo *lux = &input.device.instances[1];
    TEST_ASSERT_FALSE(lux->has_event_scheme);
    TEST_ASSERT_FALSE(lux->has_event_priority);
    TEST_ASSERT_FALSE(lux->has_instance_groups);
}

void test_query_input_device_rejects_an_out_of_range_group_slot(void)
{
    DaliDiscoveryInputDevice input;
    DaliDiscoveryTransport t = transport();

    add_reply(0x0BFE35u, DALI_EXTENDED_FRAME_BITS, DALI_OK, 1u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0080u, DALI_EXTENDED_FRAME_BITS, DALI_OK,
              DALI_INPUT_INSTANCE_TYPE_OCCUPANCY, DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0088u, DALI_EXTENDED_FRAME_BITS, DALI_OK, 3u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0089u, DALI_EXTENDED_FRAME_BITS, DALI_OK, 40u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B008Au, DALI_EXTENDED_FRAME_BITS, DALI_OK, 0xFFu,
              DALI_BACKWARD_FRAME_BITS);

    TEST_ASSERT_EQUAL(DALI_OK, dali_discovery_query_input_device(&t, 5u, &input));
    TEST_ASSERT_FALSE(input.device.instances[0].has_instance_groups);
}

void test_query_input_device_records_type_errors(void)
{
    DaliDiscoveryInputDevice input;
    DaliDiscoveryTransport t = transport();

    add_reply(0x0BFE35u,
              DALI_EXTENDED_FRAME_BITS,
              DALI_OK,
              1u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B0080u,
              DALI_EXTENDED_FRAME_BITS,
              DALI_OK,
              DALI_INPUT_INSTANCE_TYPE_LIGHT,
              DALI_FORWARD_FRAME_BITS);

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_query_input_device(&t, 5u, &input));

    TEST_ASSERT_TRUE(input.device.has_instance_count);
    TEST_ASSERT_EQUAL_UINT8(1u, input.device.instance_count);
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED, input.instance_type_errors[0]);
    TEST_ASSERT_FALSE(input.device.instances[0].has_type);
}

void test_inventory_update_input_device_marks_present(void)
{
    DaliDiscoveryInventory inventory;
    DaliDiscoveryInputDevice input;

    TEST_ASSERT_EQUAL(DALI_OK, dali_discovery_inventory_reset(&inventory));
    input = (DaliDiscoveryInputDevice){0};
    input.device.address = 9u;
    input.device.has_instance_count = true;
    input.device.instance_count = 2u;

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_inventory_update_input_device(&inventory,
                                                                  &input));

    const DaliDiscoveryDeviceInfo *device =
        dali_discovery_inventory_get(&inventory, 9u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->present);
    TEST_ASSERT_TRUE(device->has_input_device);
    TEST_ASSERT_TRUE(device->has_instance_count);
    TEST_ASSERT_EQUAL_UINT8(2u, device->instance_count);
    TEST_ASSERT_EQUAL_UINT8(1u, inventory.found_count);
}

void test_query_device_type_returns_value(void)
{
    /* addr 5: address byte = 0x0B, QUERY DEVICE TYPE opcode = 0x99 → frame 0x0B99 */
    add_reply(0x0B99u, DALI_FORWARD_FRAME_BITS, DALI_OK, 8u, DALI_BACKWARD_FRAME_BITS);

    uint8_t type = 0xFFu;
    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK, dali_discovery_query_device_type(&t, 5u, &type));
    TEST_ASSERT_EQUAL_UINT8(8u, type);
    TEST_ASSERT_EQUAL_STRING("colour", dali_discovery_device_type_name(type));
}

void test_query_version_returns_value(void)
{
    /* addr 5: QUERY VERSION NUMBER opcode = 0x97 → frame 0x0B97 */
    add_reply(0x0B97u, DALI_FORWARD_FRAME_BITS, DALI_OK, 4u, DALI_BACKWARD_FRAME_BITS);

    uint8_t version = 0u;
    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK, dali_discovery_query_version(&t, 5u, &version));
    TEST_ASSERT_EQUAL_UINT8(4u, version);
}

void test_query_actual_level_returns_value(void)
{
    /* addr 5: QUERY ACTUAL LEVEL opcode = 0xA0 → frame 0x0BA0 */
    add_reply(0x0BA0u, DALI_FORWARD_FRAME_BITS, DALI_OK, 254u, DALI_BACKWARD_FRAME_BITS);

    uint8_t level = 0u;
    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK, dali_discovery_query_actual_level(&t, 5u, &level));
    TEST_ASSERT_EQUAL_UINT8(254u, level);
}

void test_query_level_limits_validate_replies(void)
{
    add_reply(0x0BA2u, DALI_FORWARD_FRAME_BITS, DALI_OK, 85u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BA1u, DALI_FORWARD_FRAME_BITS, DALI_OK, 200u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BA2u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BA1u, DALI_FORWARD_FRAME_BITS, DALI_OK,
              DALI_DAPC_MASK_LEVEL, DALI_BACKWARD_FRAME_BITS);

    DaliDiscoveryTransport t = transport();
    uint8_t level = 0xAAu;
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_query_min_level(&t, 5u, &level));
    TEST_ASSERT_EQUAL_UINT8(85u, level);
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_query_max_level(&t, 5u, &level));
    TEST_ASSERT_EQUAL_UINT8(200u, level);

    level = 0xAAu;
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED,
                      dali_discovery_query_min_level(&t, 5u, &level));
    TEST_ASSERT_EQUAL_UINT8(0xAAu, level);
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED,
                      dali_discovery_query_max_level(&t, 5u, &level));
    TEST_ASSERT_EQUAL_UINT8(0xAAu, level);
}

void test_query_dt6_dimming_curve_is_atomic_and_typed(void)
{
    add_reply(0x0BEEu, DALI_FORWARD_FRAME_BITS, DALI_OK,
              DALI_DIM_CURVE_LINEAR, DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BEEu, DALI_FORWARD_FRAME_BITS, DALI_OK,
              DALI_DIM_CURVE_STANDARD, DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BEEu, DALI_FORWARD_FRAME_BITS, DALI_OK, 2u,
              DALI_BACKWARD_FRAME_BITS);

    DaliDiscoveryTransport t = transport();
    DaliDimCurve curve = DALI_DIM_CURVE_STANDARD;
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_query_dt6_dimming_curve(&t, 5u, &curve));
    TEST_ASSERT_EQUAL(DALI_DIM_CURVE_LINEAR, curve);
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_query_dt6_dimming_curve(&t, 5u, &curve));
    TEST_ASSERT_EQUAL(DALI_DIM_CURVE_STANDARD, curve);

    curve = DALI_DIM_CURVE_LINEAR;
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED,
                      dali_discovery_query_dt6_dimming_curve(&t, 5u, &curve));
    TEST_ASSERT_EQUAL(DALI_DIM_CURVE_LINEAR, curve);
    TEST_ASSERT_EQUAL_UINT32(3u, s_bus.sequence_count);
    TEST_ASSERT_EQUAL_UINT32(6u, s_bus.tx_count);
}

void test_scan_stores_device_type_version_and_level(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.present[5] = true;
    s_bus.status[5] = 0x00u;

    add_reply(0x0B99u, DALI_FORWARD_FRAME_BITS, DALI_OK, 8u,   DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B97u, DALI_FORWARD_FRAME_BITS, DALI_OK, 4u,   DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BA0u, DALI_FORWARD_FRAME_BITS, DALI_OK, 254u, DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BA2u, DALI_FORWARD_FRAME_BITS, DALI_OK, 85u,  DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BA1u, DALI_FORWARD_FRAME_BITS, DALI_OK, 200u, DALI_BACKWARD_FRAME_BITS);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_EQUAL_UINT8(1u, found);
    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->has_device_type);
    TEST_ASSERT_EQUAL_UINT8(8u, device->device_type);
    TEST_ASSERT_EQUAL_UINT8(1u, device->device_type_count);
    TEST_ASSERT_EQUAL_UINT8(8u, device->device_types[0]);
    TEST_ASSERT_FALSE(device->device_types_truncated);
    TEST_ASSERT_EQUAL_UINT32(0u, s_bus.query_next_device_type_count);
    TEST_ASSERT_TRUE(device->has_version);
    TEST_ASSERT_EQUAL_UINT8(4u, device->version);
    TEST_ASSERT_TRUE(device->has_actual_level);
    TEST_ASSERT_EQUAL_UINT8(254u, device->actual_level);
    TEST_ASSERT_TRUE(device->has_level_limits);
    TEST_ASSERT_EQUAL_UINT8(85u, device->min_level);
    TEST_ASSERT_EQUAL_UINT8(200u, device->max_level);
    TEST_ASSERT_TRUE(device->has_dimming_curve);
    TEST_ASSERT_EQUAL(DALI_DIM_CURVE_STANDARD, device->dimming_curve);
    TEST_ASSERT_FALSE(device->has_input_device);
}

void test_query_groups_returns_bitmask(void)
{
    /* addr 5: address byte = (5<<1)|1 = 0x0B
     * QUERY GROUPS 0-7  frame = 0x0BC0
     * QUERY GROUPS 8-15 frame = 0x0BC1 */
    add_reply(0x0BC0u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0xA3u, DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BC1u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0x01u, DALI_BACKWARD_FRAME_BITS);

    uint16_t groups = 0xFFFFu;
    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK, dali_discovery_query_groups(&t, 5u, &groups));
    TEST_ASSERT_EQUAL_HEX16(0x01A3u, groups);
}

/* ---------------------------------------------------------------------------
 * Sequence builders and result readers
 *
 * Frame expectations are derived from IEC 62386-102 rather than from the
 * builders: ENABLE DEVICE TYPE is special command 0xC1 carrying the type as its
 * data byte; QUERY GROUPS 0-7 / 8-15 are opcodes 0xC0 / 0xC1 on the addressed
 * frame; QUERY DEVICE TYPE / QUERY NEXT DEVICE TYPE are 0x99 / 0xA7.
 * --------------------------------------------------------------------------*/

void test_build_device_type_query_sequence_layout(void)
{
    /* DT6 QUERY FAILURE STATUS for addr 5 = address byte 0x0B, opcode 0xEC. */
    DaliFrame query = { .data = 0x0BECu, .bit_length = DALI_FORWARD_FRAME_BITS };
    DaliSequence seq;

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_build_device_type_query_sequence(6u, &query, &seq));

    TEST_ASSERT_EQUAL_UINT8(DALI_DISCOVERY_DT_SEQUENCE_STEPS, seq.step_count);

    const DaliSequenceStep *enable = &seq.steps[DALI_DISCOVERY_DT_STEP_ENABLE];
    TEST_ASSERT_EQUAL_HEX32(0xC106u, enable->frame.data);
    TEST_ASSERT_EQUAL_UINT8(DALI_FORWARD_FRAME_BITS, enable->frame.bit_length);
    TEST_ASSERT_FALSE(enable->needs_reply);
    TEST_ASSERT_FALSE(enable->send_twice);
    TEST_ASSERT_EQUAL_UINT8(0u, enable->retries_left);

    const DaliSequenceStep *step = &seq.steps[DALI_DISCOVERY_DT_STEP_QUERY];
    TEST_ASSERT_EQUAL_HEX32(0x0BECu, step->frame.data);
    TEST_ASSERT_TRUE(step->needs_reply);
    TEST_ASSERT_FALSE(step->send_twice);
    /* ENABLE DEVICE TYPE is consumed by the next command, so the query must not
     * be retransmitted on its own. */
    TEST_ASSERT_EQUAL_UINT8(0u, step->retries_left);
}

void test_build_device_type_query_sequence_carries_the_requested_type(void)
{
    DaliFrame query = { .data = 0x0BF9u, .bit_length = DALI_FORWARD_FRAME_BITS };
    DaliSequence seq;

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_build_device_type_query_sequence(8u, &query, &seq));
    TEST_ASSERT_EQUAL_HEX32(0xC108u,
                            seq.steps[DALI_DISCOVERY_DT_STEP_ENABLE].frame.data);
}

void test_build_device_type_query_sequence_rejects_bad_arguments(void)
{
    DaliFrame query = { .data = 0x0BECu, .bit_length = DALI_FORWARD_FRAME_BITS };
    DaliFrame backward = { .data = 0x12u, .bit_length = DALI_BACKWARD_FRAME_BITS };
    DaliFrame empty = { .data = 0u, .bit_length = 0u };
    DaliSequence seq;

    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_build_device_type_query_sequence(6u, NULL, &seq));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_build_device_type_query_sequence(6u, &query, NULL));
    /* Only a 16-bit forward frame can be answered under an enabled type. */
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_build_device_type_query_sequence(6u, &backward, &seq));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_build_device_type_query_sequence(6u, &empty, &seq));
}

void test_build_profile_sequence_layout(void)
{
    DaliSequence seq;

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_build_profile_sequence(5u, false, &seq));
    TEST_ASSERT_EQUAL_UINT8(DALI_DISCOVERY_PROFILE_LIMIT_STEPS,
                            seq.step_count);

    const DaliSequenceStep *min_step =
        &seq.steps[DALI_DISCOVERY_PROFILE_STEP_MIN_LEVEL];
    TEST_ASSERT_EQUAL_HEX32(0x0BA2u, min_step->frame.data);
    TEST_ASSERT_EQUAL_UINT8(DALI_FORWARD_FRAME_BITS,
                            min_step->frame.bit_length);
    TEST_ASSERT_TRUE(min_step->needs_reply);
    TEST_ASSERT_GREATER_THAN_UINT8(0u, min_step->retries_left);

    const DaliSequenceStep *max_step =
        &seq.steps[DALI_DISCOVERY_PROFILE_STEP_MAX_LEVEL];
    TEST_ASSERT_EQUAL_HEX32(0x0BA1u, max_step->frame.data);
    TEST_ASSERT_TRUE(max_step->needs_reply);
    TEST_ASSERT_GREATER_THAN_UINT8(0u, max_step->retries_left);

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_build_profile_sequence(5u, true, &seq));
    TEST_ASSERT_EQUAL_UINT8(DALI_DISCOVERY_PROFILE_DT6_STEPS,
                            seq.step_count);

    const DaliSequenceStep *enable =
        &seq.steps[DALI_DISCOVERY_PROFILE_STEP_DT6_ENABLE];
    TEST_ASSERT_EQUAL_HEX32(0xC106u, enable->frame.data);
    TEST_ASSERT_EQUAL_UINT8(DALI_FORWARD_FRAME_BITS,
                            enable->frame.bit_length);
    TEST_ASSERT_FALSE(enable->needs_reply);
    TEST_ASSERT_EQUAL_UINT8(0u, enable->retries_left);

    const DaliSequenceStep *curve =
        &seq.steps[DALI_DISCOVERY_PROFILE_STEP_CURVE];
    TEST_ASSERT_EQUAL_HEX32(0x0BEEu, curve->frame.data);
    TEST_ASSERT_EQUAL_UINT8(DALI_FORWARD_FRAME_BITS,
                            curve->frame.bit_length);
    TEST_ASSERT_TRUE(curve->needs_reply);
    TEST_ASSERT_EQUAL_UINT8(0u, curve->retries_left);
}

void test_build_profile_sequence_rejects_bad_arguments(void)
{
    DaliSequence seq;

    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_build_profile_sequence(0u, false, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_build_profile_sequence(
                          DALI_SHORT_ADDRESS_COUNT, false, &seq));
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_build_profile_sequence(
                          DALI_SHORT_ADDRESS_COUNT - 1u, true, &seq));
}

void test_build_groups_sequence_layout(void)
{
    DaliSequence seq;

    TEST_ASSERT_EQUAL(DALI_OK, dali_discovery_build_groups_sequence(5u, &seq));
    TEST_ASSERT_EQUAL_UINT8(DALI_DISCOVERY_GROUPS_SEQUENCE_STEPS, seq.step_count);

    const DaliSequenceStep *low = &seq.steps[DALI_DISCOVERY_GROUPS_STEP_0_7];
    TEST_ASSERT_EQUAL_HEX32(0x0BC0u, low->frame.data);
    TEST_ASSERT_EQUAL_UINT8(DALI_FORWARD_FRAME_BITS, low->frame.bit_length);
    TEST_ASSERT_TRUE(low->needs_reply);

    const DaliSequenceStep *high = &seq.steps[DALI_DISCOVERY_GROUPS_STEP_8_15];
    TEST_ASSERT_EQUAL_HEX32(0x0BC1u, high->frame.data);
    TEST_ASSERT_TRUE(high->needs_reply);

    /* Both are read-only, so retrying a single step is safe here. */
    TEST_ASSERT_GREATER_THAN_UINT8(0u, low->retries_left);
    TEST_ASSERT_GREATER_THAN_UINT8(0u, high->retries_left);
}

void test_build_groups_sequence_rejects_bad_arguments(void)
{
    DaliSequence seq;

    TEST_ASSERT_EQUAL(DALI_ERR_INVALID, dali_discovery_build_groups_sequence(0u, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_build_groups_sequence(DALI_SHORT_ADDRESS_COUNT, &seq));
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_build_groups_sequence(DALI_SHORT_ADDRESS_COUNT - 1u,
                                                           &seq));
}

void test_build_device_types_sequence_layout(void)
{
    DaliSequence seq;

    TEST_ASSERT_EQUAL(DALI_OK, dali_discovery_build_device_types_sequence(5u, &seq));
    TEST_ASSERT_EQUAL_UINT8(DALI_DISCOVERY_DEVICE_TYPES_SEQUENCE_STEPS,
                            seq.step_count);
    TEST_ASSERT_LESS_OR_EQUAL_UINT8(DALI_SEQUENCE_MAX_STEPS, seq.step_count);

    /* Step 0 restarts the answer sequence inside the atomic block. */
    const DaliSequenceStep *first =
        &seq.steps[DALI_DISCOVERY_DEVICE_TYPES_STEP_FIRST];
    TEST_ASSERT_EQUAL_HEX32(0x0B99u, first->frame.data);
    TEST_ASSERT_TRUE(first->needs_reply);
    TEST_ASSERT_EQUAL_UINT8(0u, first->retries_left);

    for (uint8_t i = 0u; i < DALI_DISCOVERY_DEVICE_TYPES_NEXT_STEPS; i++) {
        const DaliSequenceStep *step = &seq.steps[1u + i];
        TEST_ASSERT_EQUAL_HEX32(0x0BA7u, step->frame.data);
        TEST_ASSERT_EQUAL_UINT8(DALI_FORWARD_FRAME_BITS, step->frame.bit_length);
        TEST_ASSERT_TRUE(step->needs_reply);
        /* QUERY NEXT DEVICE TYPE advances the device's enumeration, so no step
         * may retry on its own. */
        TEST_ASSERT_EQUAL_UINT8(0u, step->retries_left);
    }
}

void test_build_device_types_sequence_rejects_bad_arguments(void)
{
    DaliSequence seq;

    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_build_device_types_sequence(0u, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_build_device_types_sequence(DALI_SHORT_ADDRESS_COUNT,
                                                                  &seq));
}

/* Build a completed result by hand so the readers are tested without a bus. */
static void seed_reply(DaliSequenceResult *result, uint8_t step, uint8_t value,
                       uint8_t bit_length)
{
    result->replies[step] = (DaliFrame){ .data = value, .bit_length = bit_length };
    result->reply_mask |= (uint8_t)(1u << step);
    if (step >= result->steps_run) {
        result->steps_run = (uint8_t)(step + 1u);
    }
}

static void result_reset(DaliSequenceResult *result)
{
    memset(result, 0, sizeof(*result));
    result->result = DALI_OK;
    result->failed_step = DALI_SEQUENCE_NO_FAILED_STEP;
}

void test_profile_from_sequence_distinguishes_standard_and_linear_curves(void)
{
    DaliSequenceResult result;
    DaliDiscoveryGearProfile profile = {0};

    result_reset(&result);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MIN_LEVEL, 85u,
               DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MAX_LEVEL, 200u,
               DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_CURVE,
               DALI_DIM_CURVE_STANDARD, DALI_BACKWARD_FRAME_BITS);

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_profile_from_sequence(&result, true,
                                                           &profile));
    TEST_ASSERT_TRUE(profile.has_level_limits);
    TEST_ASSERT_EQUAL_UINT8(85u, profile.min_level);
    TEST_ASSERT_EQUAL_UINT8(200u, profile.max_level);
    TEST_ASSERT_TRUE(profile.has_dimming_curve);
    TEST_ASSERT_EQUAL(DALI_DIM_CURVE_STANDARD, profile.dimming_curve);

    result_reset(&result);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MIN_LEVEL, 40u,
               DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MAX_LEVEL, 220u,
               DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_CURVE,
               DALI_DIM_CURVE_LINEAR, DALI_BACKWARD_FRAME_BITS);

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_profile_from_sequence(&result, true,
                                                           &profile));
    TEST_ASSERT_EQUAL_UINT8(40u, profile.min_level);
    TEST_ASSERT_EQUAL_UINT8(220u, profile.max_level);
    TEST_ASSERT_EQUAL(DALI_DIM_CURVE_LINEAR, profile.dimming_curve);
}

void test_profile_from_sequence_keeps_limits_when_curve_is_unavailable(void)
{
    DaliSequenceResult result;
    const DaliDiscoveryGearProfile last_good = {
        .has_level_limits = true,
        .min_level = 40u,
        .max_level = 220u,
        .has_dimming_curve = true,
        .dimming_curve = DALI_DIM_CURVE_LINEAR,
    };
    DaliDiscoveryGearProfile profile = last_good;

    /* An unanswered curve step must not cost the gear the MIN/MAX it did
     * answer; the previously read curve carries over. */
    result_reset(&result);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MIN_LEVEL, 85u,
               DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MAX_LEVEL, 200u,
               DALI_BACKWARD_FRAME_BITS);
    result.result = DALI_ERR_TIMEOUT;
    result.failed_step = DALI_DISCOVERY_PROFILE_STEP_CURVE;
    result.steps_run = DALI_DISCOVERY_PROFILE_DT6_STEPS;

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_profile_from_sequence(&result, true,
                                                           &profile));
    TEST_ASSERT_TRUE(profile.has_level_limits);
    TEST_ASSERT_EQUAL_UINT8(85u, profile.min_level);
    TEST_ASSERT_EQUAL_UINT8(200u, profile.max_level);
    TEST_ASSERT_TRUE(profile.has_dimming_curve);
    TEST_ASSERT_EQUAL(DALI_DIM_CURVE_LINEAR, profile.dimming_curve);

    /* Same for a reserved curve code, which is no more readable than silence. */
    result_reset(&result);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MIN_LEVEL, 20u,
               DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MAX_LEVEL, 180u,
               DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_CURVE, 2u,
               DALI_BACKWARD_FRAME_BITS);

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_profile_from_sequence(&result, true,
                                                           &profile));
    TEST_ASSERT_EQUAL_UINT8(20u, profile.min_level);
    TEST_ASSERT_EQUAL_UINT8(180u, profile.max_level);
    TEST_ASSERT_EQUAL(DALI_DIM_CURVE_LINEAR, profile.dimming_curve);

    /* With no curve ever read, the limits still commit and the caller is told
     * the curve is unknown rather than being handed a guess as fact. */
    DaliDiscoveryGearProfile fresh = {0};
    result_reset(&result);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MIN_LEVEL, 30u,
               DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MAX_LEVEL, 150u,
               DALI_BACKWARD_FRAME_BITS);
    result.result = DALI_ERR_TIMEOUT;
    result.failed_step = DALI_DISCOVERY_PROFILE_STEP_CURVE;
    result.steps_run = DALI_DISCOVERY_PROFILE_DT6_STEPS;

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_profile_from_sequence(&result, true,
                                                           &fresh));
    TEST_ASSERT_TRUE(fresh.has_level_limits);
    TEST_ASSERT_EQUAL_UINT8(30u, fresh.min_level);
    TEST_ASSERT_EQUAL_UINT8(150u, fresh.max_level);
    TEST_ASSERT_FALSE(fresh.has_dimming_curve);
    TEST_ASSERT_EQUAL(DALI_DIM_CURVE_STANDARD, fresh.dimming_curve);

    /* A missing MIN/MAX pair is still fatal: those are what the window is. */
    profile = last_good;
    result_reset(&result);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MIN_LEVEL, 85u,
               DALI_BACKWARD_FRAME_BITS);
    result.result = DALI_ERR_TIMEOUT;
    result.failed_step = DALI_DISCOVERY_PROFILE_STEP_MAX_LEVEL;
    result.steps_run = DALI_DISCOVERY_PROFILE_DT6_STEPS;

    TEST_ASSERT_EQUAL(DALI_ERR_TIMEOUT,
                      dali_discovery_profile_from_sequence(&result, true,
                                                           &profile));
    TEST_ASSERT_EQUAL_MEMORY(&last_good, &profile, sizeof(profile));

    /* A non-DT6 profile has no curve query, so the required standard curve is
     * committed along with its complete MIN/MAX pair. */
    profile = last_good;
    result_reset(&result);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MIN_LEVEL, 20u,
               DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MAX_LEVEL, 180u,
               DALI_BACKWARD_FRAME_BITS);
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_profile_from_sequence(&result, false,
                                                           &profile));
    TEST_ASSERT_TRUE(profile.has_dimming_curve);
    TEST_ASSERT_EQUAL(DALI_DIM_CURVE_STANDARD, profile.dimming_curve);
    TEST_ASSERT_EQUAL_UINT8(20u, profile.min_level);
    TEST_ASSERT_EQUAL_UINT8(180u, profile.max_level);
}

void test_profile_from_sequence_preserves_output_on_invalid_or_incomplete_limits(void)
{
    DaliSequenceResult result;
    const DaliDiscoveryGearProfile last_good = {
        .has_level_limits = true,
        .min_level = 40u,
        .max_level = 220u,
        .has_dimming_curve = true,
        .dimming_curve = DALI_DIM_CURVE_LINEAR,
    };
    DaliDiscoveryGearProfile profile = last_good;

    result_reset(&result);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MIN_LEVEL, 80u,
               DALI_BACKWARD_FRAME_BITS);
    result.result = DALI_ERR_TIMEOUT;
    result.failed_step = DALI_DISCOVERY_PROFILE_STEP_MAX_LEVEL;
    result.steps_run = DALI_DISCOVERY_PROFILE_LIMIT_STEPS;
    TEST_ASSERT_EQUAL(DALI_ERR_TIMEOUT,
                      dali_discovery_profile_from_sequence(&result, false,
                                                           &profile));
    TEST_ASSERT_EQUAL_MEMORY(&last_good, &profile, sizeof(profile));

    result_reset(&result);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MIN_LEVEL, 201u,
               DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MAX_LEVEL, 200u,
               DALI_BACKWARD_FRAME_BITS);
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED,
                      dali_discovery_profile_from_sequence(&result, false,
                                                           &profile));
    TEST_ASSERT_EQUAL_MEMORY(&last_good, &profile, sizeof(profile));

    result_reset(&result);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MIN_LEVEL, 0u,
               DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, DALI_DISCOVERY_PROFILE_STEP_MAX_LEVEL,
               DALI_DAPC_MASK_LEVEL, DALI_BACKWARD_FRAME_BITS);
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED,
                      dali_discovery_profile_from_sequence(&result, false,
                                                           &profile));
    TEST_ASSERT_EQUAL_MEMORY(&last_good, &profile, sizeof(profile));

    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_profile_from_sequence(NULL, false,
                                                           &profile));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_profile_from_sequence(&result, false,
                                                           NULL));
}

void test_groups_from_sequence_assembles_low_and_high_bytes(void)
{
    DaliSequenceResult result;
    result_reset(&result);
    seed_reply(&result, DALI_DISCOVERY_GROUPS_STEP_0_7, 0xA3u,
               DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, DALI_DISCOVERY_GROUPS_STEP_8_15, 0x01u,
               DALI_BACKWARD_FRAME_BITS);

    uint16_t groups = 0xFFFFu;
    TEST_ASSERT_EQUAL(DALI_OK, dali_discovery_groups_from_sequence(&result, &groups));
    TEST_ASSERT_EQUAL_HEX16(0x01A3u, groups);
}

void test_groups_from_sequence_reports_failure_and_missing_replies(void)
{
    DaliSequenceResult result;
    uint16_t groups = 0xFFFFu;

    /* A failed sequence surfaces its own error rather than a partial mask. */
    result_reset(&result);
    result.result = DALI_ERR_TIMEOUT;
    result.failed_step = DALI_DISCOVERY_GROUPS_STEP_8_15;
    seed_reply(&result, DALI_DISCOVERY_GROUPS_STEP_0_7, 0xA3u,
               DALI_BACKWARD_FRAME_BITS);
    TEST_ASSERT_EQUAL(DALI_ERR_TIMEOUT,
                      dali_discovery_groups_from_sequence(&result, &groups));

    /* A nominally successful sequence missing the high byte is malformed. */
    result_reset(&result);
    seed_reply(&result, DALI_DISCOVERY_GROUPS_STEP_0_7, 0xA3u,
               DALI_BACKWARD_FRAME_BITS);
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED,
                      dali_discovery_groups_from_sequence(&result, &groups));

    /* So is a reply that came back the wrong width. */
    result_reset(&result);
    seed_reply(&result, DALI_DISCOVERY_GROUPS_STEP_0_7, 0xA3u,
               DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, DALI_DISCOVERY_GROUPS_STEP_8_15, 0x01u,
               DALI_FORWARD_FRAME_BITS);
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED,
                      dali_discovery_groups_from_sequence(&result, &groups));

    TEST_ASSERT_EQUAL_HEX16(0xFFFFu, groups);
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_groups_from_sequence(&result, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_groups_from_sequence(NULL, &groups));
}

void test_device_types_from_sequence_collects_ascending_list(void)
{
    DaliSequenceResult result;
    DaliDiscoveryDeviceInfo device;

    result_reset(&result);
    memset(&device, 0, sizeof(device));
    seed_reply(&result, 0u, 0xFFu, DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, 1u, 6u, DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, 2u, 8u, DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, 3u, 0xFEu, DALI_BACKWARD_FRAME_BITS);

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_device_types_from_sequence(&result, &device));
    TEST_ASSERT_TRUE(device.has_device_type);
    TEST_ASSERT_EQUAL_UINT8(6u, device.device_type);
    TEST_ASSERT_EQUAL_UINT8(2u, device.device_type_count);
    TEST_ASSERT_EQUAL_UINT8(6u, device.device_types[0]);
    TEST_ASSERT_EQUAL_UINT8(8u, device.device_types[1]);
    TEST_ASSERT_FALSE(device.device_types_truncated);
}

void test_device_types_from_sequence_keeps_types_gathered_before_a_failure(void)
{
    DaliSequenceResult result;
    DaliDiscoveryDeviceInfo device;

    /* The sequence aborted at step 3, but steps 0-2 already answered. Those
     * types are still valid and must not be thrown away. */
    result_reset(&result);
    memset(&device, 0, sizeof(device));
    result.result = DALI_ERR_TIMEOUT;
    result.failed_step = 3u;
    seed_reply(&result, 0u, 0xFFu, DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, 1u, 6u, DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, 2u, 8u, DALI_BACKWARD_FRAME_BITS);
    result.steps_run = 4u;

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_device_types_from_sequence(&result, &device));
    TEST_ASSERT_EQUAL_UINT8(2u, device.device_type_count);
    TEST_ASSERT_EQUAL_UINT8(6u, device.device_types[0]);
    TEST_ASSERT_EQUAL_UINT8(8u, device.device_types[1]);
}

void test_device_types_from_sequence_handles_single_type_and_no_types(void)
{
    DaliSequenceResult result;
    DaliDiscoveryDeviceInfo device;

    /* The leading query answered a concrete type this time — take it and stop. */
    result_reset(&result);
    memset(&device, 0, sizeof(device));
    seed_reply(&result, 0u, 6u, DALI_BACKWARD_FRAME_BITS);
    seed_reply(&result, 1u, 8u, DALI_BACKWARD_FRAME_BITS);
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_device_types_from_sequence(&result, &device));
    TEST_ASSERT_EQUAL_UINT8(1u, device.device_type_count);
    TEST_ASSERT_EQUAL_UINT8(6u, device.device_types[0]);

    /* 0xFE from the leading query means the device has no types at all. */
    result_reset(&result);
    memset(&device, 0, sizeof(device));
    seed_reply(&result, 0u, 0xFEu, DALI_BACKWARD_FRAME_BITS);
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED,
                      dali_discovery_device_types_from_sequence(&result, &device));
    TEST_ASSERT_EQUAL_UINT8(0u, device.device_type_count);

    /* No reply at all is equally unusable. */
    result_reset(&result);
    memset(&device, 0, sizeof(device));
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED,
                      dali_discovery_device_types_from_sequence(&result, &device));

    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_device_types_from_sequence(NULL, &device));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_device_types_from_sequence(&result, NULL));
}

void test_device_types_from_sequence_marks_truncation_at_capacity(void)
{
    DaliSequenceResult result;
    DaliDiscoveryDeviceInfo device;

    result_reset(&result);
    memset(&device, 0, sizeof(device));
    seed_reply(&result, 0u, 0xFFu, DALI_BACKWARD_FRAME_BITS);
    for (uint8_t i = 0u; i < DALI_DISCOVERY_DEVICE_TYPES_NEXT_STEPS; i++) {
        seed_reply(&result, (uint8_t)(1u + i), i, DALI_BACKWARD_FRAME_BITS);
    }

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_device_types_from_sequence(&result, &device));
    TEST_ASSERT_EQUAL_UINT8(DALI_DISCOVERY_MAX_DEVICE_TYPES,
                            device.device_type_count);
    TEST_ASSERT_TRUE(device.device_types_truncated);
}

void test_u8_from_sequence_boundaries(void)
{
    DaliSequenceResult result;
    uint8_t value = 0u;

    result_reset(&result);
    seed_reply(&result, 1u, 0x5Au, DALI_BACKWARD_FRAME_BITS);

    TEST_ASSERT_EQUAL(DALI_OK, dali_discovery_u8_from_sequence(&result, 1u, &value));
    TEST_ASSERT_EQUAL_HEX8(0x5Au, value);

    /* A step that produced no reply, and one past the end of the array. */
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED,
                      dali_discovery_u8_from_sequence(&result, 0u, &value));
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED,
                      dali_discovery_u8_from_sequence(&result,
                                                      DALI_SEQUENCE_MAX_STEPS,
                                                      &value));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_u8_from_sequence(&result, 1u, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_u8_from_sequence(NULL, 1u, &value));
}

void test_scan_stores_group_membership(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.present[5] = true;
    s_bus.status[5] = 0x00u;

    /* addr 5 QUERY GROUPS 0-7 → groups 0 and 2 (0x05), 8-15 → group 9 (0x02) */
    add_reply(0x0BC0u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0x05u, DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BC1u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0x02u, DALI_BACKWARD_FRAME_BITS);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_EQUAL_UINT8(1u, found);
    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->has_groups);
    TEST_ASSERT_EQUAL_HEX16(0x0205u, device->groups);
    TEST_ASSERT_TRUE(
        dali_discovery_inventory_has_complete_group_data(&inventory));
}

void test_scan_detects_input_device_by_instance_count(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.present[7] = true;
    s_bus.status[7] = 0x00u;

    /* addr 7: address byte = (7<<1)|1 = 0x0F
     * QUERY NUMBER OF INSTANCES is a 24-bit frame: address_byte=0x0F, instance_byte=0xFE, opcode=0x35
     * data = (0x0F << 16) | (0xFE << 8) | 0x35 = 0x0FFE35, DALI_EXTENDED_FRAME_BITS */
    add_reply(0x0FFE35u, DALI_EXTENDED_FRAME_BITS, DALI_OK, 2u, DALI_BACKWARD_FRAME_BITS);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_EQUAL_UINT8(1u, found);
    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 7u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->has_input_device);
    TEST_ASSERT_TRUE(device->has_instance_count);
    TEST_ASSERT_EQUAL_UINT8(2u, device->instance_count);
}

/* Pure input device: does NOT answer QUERY STATUS (no gear), but does answer
 * QUERY NUMBER OF INSTANCES. Covers the Steinel-style pure control device. */
void test_scan_detects_pure_input_device_without_gear_status(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    /* addr 3 is NOT in s_bus.present[], so QUERY STATUS returns DALI_ERR_TIMEOUT. */

    /* addr 3: address byte = (3<<1)|1 = 0x07
     * QUERY NUMBER OF INSTANCES: data = (0x07 << 16) | (0xFE << 8) | 0x35 = 0x07FE35 */
    add_reply(0x07FE35u, DALI_EXTENDED_FRAME_BITS, DALI_OK, 3u, DALI_BACKWARD_FRAME_BITS);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_EQUAL_UINT8(1u, found);
    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 3u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->present);
    TEST_ASSERT_FALSE(device->has_status);  /* no gear status */
    TEST_ASSERT_TRUE(device->has_input_device);
    TEST_ASSERT_TRUE(device->has_instance_count);
    TEST_ASSERT_EQUAL_UINT8(3u, device->instance_count);
    TEST_ASSERT_EQUAL_UINT32(0u, s_bus.gear_memory_read_count);
    TEST_ASSERT_TRUE(
        dali_discovery_inventory_has_complete_group_data(&inventory));
}

void test_scan_classifies_gear_when_status_reply_is_missed(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    /* QUERY STATUS times out, but the control-device and gear address spaces
     * can both contain address 3. Positive replies from both roles must merge. */
    add_reply(0x07FE35u, DALI_EXTENDED_FRAME_BITS, DALI_OK, 2u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x07C0u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0x04u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x07C1u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0x00u,
              DALI_BACKWARD_FRAME_BITS);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_EQUAL_UINT8(1u, found);
    const DaliDiscoveryDeviceInfo *device =
        dali_discovery_inventory_get(&inventory, 3u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_FALSE(device->has_status);
    TEST_ASSERT_TRUE(device->has_input_device);
    TEST_ASSERT_TRUE(device->has_control_gear);
    TEST_ASSERT_TRUE(device->has_groups);
    TEST_ASSERT_EQUAL_HEX16(0x0004u, device->groups);
    TEST_ASSERT_TRUE(
        dali_discovery_inventory_has_complete_group_data(&inventory));
}

void test_scan_tolerates_group_query_timeout(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.present[3] = true;
    s_bus.status[3] = 0x00u;
    /* no group scripts → group queries timeout; scan should still succeed */

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_EQUAL_UINT8(1u, found);
    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 3u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->present);
    TEST_ASSERT_FALSE(device->has_groups);
    TEST_ASSERT_FALSE(
        dali_discovery_inventory_has_complete_group_data(&inventory));
}

void test_scan_rejects_frame_only_transport_without_traffic(void)
{
    DaliDiscoveryTransport frame_only = {
        .transact = mock_transact,
        .ctx = &s_bus,
    };
    DaliDiscoveryInventory inventory;
    uint8_t found = 0xA5u;

    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_scan(&inventory,
                                          &frame_only,
                                          NULL,
                                          NULL,
                                          &found));
    TEST_ASSERT_EQUAL_UINT32(0u, s_bus.tx_count);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, found);
}

void test_invalid_arguments_are_rejected(void)
{
    DaliDiscoveryInventory inventory;
    DaliDiscoveryInputDevice input;
    DaliDiscoveryTransport t = transport();
    DaliFrame frame = {
        .data = 0x0B90u,
        .bit_length = DALI_FORWARD_FRAME_BITS,
    };
    uint8_t value = 0u;
    uint16_t groups = 0u;
    DaliDimCurve curve = DALI_DIM_CURVE_STANDARD;

    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_inventory_reset(NULL));
    TEST_ASSERT_NULL(dali_discovery_inventory_get(NULL, 0u));
    TEST_ASSERT_NULL(dali_discovery_inventory_get(&inventory,
                                                  DALI_SHORT_ADDRESS_COUNT));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_inventory_store_status(NULL, 0u, 0u));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_inventory_store_groups(NULL, 0u, 0u));
    TEST_ASSERT_FALSE(
        dali_discovery_inventory_has_complete_group_data(NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_u8(NULL, &frame, &value));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_u8(&t, NULL, &value));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_u8(&t, &frame, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_status(&t,
                                                  DALI_SHORT_ADDRESS_COUNT,
                                                  &value));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_groups(NULL, 0u, &groups));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_groups(&t, 0u, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_device_type(NULL, 0u, &value));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_device_type(&t, 0u, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_version(NULL, 0u, &value));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_version(&t, 0u, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_actual_level(NULL, 0u, &value));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_actual_level(&t, 0u, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_min_level(NULL, 0u, &value));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_min_level(&t, 0u, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_min_level(&t,
                                                     DALI_SHORT_ADDRESS_COUNT,
                                                     &value));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_max_level(NULL, 0u, &value));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_max_level(&t, 0u, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_dt6_dimming_curve(NULL, 0u, &curve));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_dt6_dimming_curve(&t, 0u, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_dt6_dimming_curve(
                          &t, DALI_SHORT_ADDRESS_COUNT, &curve));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_scan(NULL, &t, NULL, NULL, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_input_device(&t, 0u, NULL));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_query_input_device(&t,
                                                        DALI_SHORT_ADDRESS_COUNT,
                                                        &input));
    TEST_ASSERT_EQUAL_UINT8(0u,
                            dali_discovery_input_visible_instance_count(NULL));
}

void test_scan_enriches_dt6_device(void)
{
    /* addr 5 responds as device type 6 (LED). Enrichment should query failure
     * status and features via ENABLE DEVICE TYPE 6 + query pairs.
     * The ENABLE frames are no-reply; only the query replies need scripting.
     *
     * Frame data for addr 5 (address byte = (5<<1)|1 = 0x0B):
     *   QUERY DEVICE TYPE:    0x0B99 → 6
     *   QUERY FAILURE STATUS: 0x0BF1 → 0x03 (short + open circuit)
     *   QUERY FEATURES:       0x0BF0 → 0x05
     */
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[5] = true;
    s_bus.status[5] = 0x00u;

    add_reply(0x0B99u, DALI_FORWARD_FRAME_BITS, DALI_OK, 6u,    DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0B97u, DALI_FORWARD_FRAME_BITS, DALI_OK, 2u,    DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BA0u, DALI_FORWARD_FRAME_BITS, DALI_OK, 200u,  DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BA2u, DALI_FORWARD_FRAME_BITS, DALI_OK, 85u,   DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BA1u, DALI_FORWARD_FRAME_BITS, DALI_OK, 220u,  DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BEEu, DALI_FORWARD_FRAME_BITS, DALI_OK,
              DALI_DIM_CURVE_LINEAR, DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BF1u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0x03u, DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BF0u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0x05u, DALI_BACKWARD_FRAME_BITS);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_EQUAL_UINT8(1u, found);
    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->has_device_type);
    TEST_ASSERT_EQUAL_UINT8(6u, device->device_type);
    TEST_ASSERT_TRUE(device->has_level_limits);
    TEST_ASSERT_EQUAL_UINT8(85u, device->min_level);
    TEST_ASSERT_EQUAL_UINT8(220u, device->max_level);
    TEST_ASSERT_TRUE(device->has_dimming_curve);
    TEST_ASSERT_EQUAL(DALI_DIM_CURVE_LINEAR, device->dimming_curve);
    TEST_ASSERT_TRUE(device->has_dt6);
    TEST_ASSERT_EQUAL_HEX8(0x03u, device->dt6_failure_status);
    TEST_ASSERT_EQUAL_HEX8(0x05u, device->dt6_features);
}

void test_scan_skips_dt6_enrichment_for_non_dt6_devices(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[3] = true;
    s_bus.status[3] = 0x00u;

    /* device type 0 (fluorescent) — no DT6 enrichment */
    add_reply(0x0799u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0u, DALI_BACKWARD_FRAME_BITS);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 3u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_FALSE(device->has_dt6);
}

void test_has_device_type_helper(void)
{
    DaliDiscoveryDeviceInfo device = {0};

    TEST_ASSERT_FALSE(dali_discovery_has_device_type(NULL, 6u));
    TEST_ASSERT_FALSE(dali_discovery_has_device_type(&device, 6u));

    device.has_device_type = true;
    device.device_type_count = 1u;
    device.device_types[0] = 6u;
    device.device_type = 6u;
    TEST_ASSERT_TRUE(dali_discovery_has_device_type(&device, 6u));
    TEST_ASSERT_FALSE(dali_discovery_has_device_type(&device, 8u));

    device.device_type_count = 2u;
    device.device_types[1] = 8u;
    TEST_ASSERT_TRUE(dali_discovery_has_device_type(&device, 6u));
    TEST_ASSERT_TRUE(dali_discovery_has_device_type(&device, 8u));
    TEST_ASSERT_FALSE(dali_discovery_has_device_type(&device, 0u));
}

void test_scan_enriches_multi_device_type_gear(void)
{
    /* A QUERY DEVICE TYPE reply of MASK (0xFF) means multiple types. The gear
     * then returns each type through QUERY NEXT DEVICE TYPE and 0xFE at end. */
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[5] = true;
    s_bus.status[5] = 0x00u;

    add_multi_device_type_replies();
    add_reply(0x0BA7u, DALI_FORWARD_FRAME_BITS, DALI_OK, 6u,    DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BA7u, DALI_FORWARD_FRAME_BITS, DALI_OK, 8u,    DALI_BACKWARD_FRAME_BITS);
    add_next_device_type_end_replies(2u);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_EQUAL_UINT8(1u, found);
    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->has_device_type);
    TEST_ASSERT_EQUAL_UINT8(6u, device->device_type);
    TEST_ASSERT_EQUAL_UINT8(2u, device->device_type_count);
    TEST_ASSERT_EQUAL_UINT8(6u, device->device_types[0]);
    TEST_ASSERT_EQUAL_UINT8(8u, device->device_types[1]);
    TEST_ASSERT_FALSE(device->device_types_truncated);
    TEST_ASSERT_EQUAL_UINT32(DALI_DISCOVERY_DEVICE_TYPES_NEXT_STEPS,
                             s_bus.query_next_device_type_count);
    TEST_ASSERT_TRUE(dali_discovery_has_device_type(device, 6u));
    TEST_ASSERT_TRUE(dali_discovery_has_device_type(device, 8u));
    TEST_ASSERT_FALSE(dali_discovery_has_device_type(device, 0u));
}

void test_scan_handles_gear_with_no_device_types(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[5] = true;

    /* DALI-2 defines 0xFE from QUERY DEVICE TYPE as "no device types". */
    add_reply(0x0B99u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0xFEu,
              DALI_BACKWARD_FRAME_BITS);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    const DaliDiscoveryDeviceInfo *device =
        dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_FALSE(device->has_device_type);
    TEST_ASSERT_EQUAL_UINT8(0u, device->device_type_count);
    TEST_ASSERT_FALSE(device->device_types_truncated);
    TEST_ASSERT_EQUAL_UINT32(0u, s_bus.query_next_device_type_count);
}

void test_scan_ignores_malformed_device_type_reply(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[5] = true;

    add_reply(0x0B99u, DALI_FORWARD_FRAME_BITS, DALI_OK, 6u,
              DALI_FORWARD_FRAME_BITS);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    const DaliDiscoveryDeviceInfo *device =
        dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_FALSE(device->has_device_type);
    TEST_ASSERT_EQUAL_UINT8(0u, device->device_type_count);
    TEST_ASSERT_EQUAL_UINT32(0u, s_bus.query_next_device_type_count);
}

void test_scan_stops_on_invalid_next_device_type_mask(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[5] = true;

    add_multi_device_type_replies();
    add_reply(0x0BA7u, DALI_FORWARD_FRAME_BITS, DALI_OK, 1u,
              DALI_BACKWARD_FRAME_BITS);
    /* MASK is only valid as the initial "multiple types" result. */
    add_reply(0x0BA7u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0xFFu,
              DALI_BACKWARD_FRAME_BITS);
    /* Later steps still answer, proving MASK ends the list rather than the
     * sequence simply running out of replies. */
    add_next_device_type_end_replies(2u);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    const DaliDiscoveryDeviceInfo *device =
        dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->has_device_type);
    TEST_ASSERT_EQUAL_UINT8(1u, device->device_type_count);
    TEST_ASSERT_EQUAL_UINT8(1u, device->device_type);
    TEST_ASSERT_FALSE(device->device_types_truncated);
    TEST_ASSERT_EQUAL_UINT32(DALI_DISCOVERY_DEVICE_TYPES_NEXT_STEPS,
                             s_bus.query_next_device_type_count);
}

void test_scan_stops_on_malformed_next_device_type_reply(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[5] = true;

    add_multi_device_type_replies();
    add_reply(0x0BA7u, DALI_FORWARD_FRAME_BITS, DALI_OK, 1u,
              DALI_FORWARD_FRAME_BITS);
    /* A well-formed tail must not rescue a list that already went bad. */
    add_next_device_type_end_replies(1u);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    const DaliDiscoveryDeviceInfo *device =
        dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_FALSE(device->has_device_type);
    TEST_ASSERT_EQUAL_UINT8(0u, device->device_type_count);
    TEST_ASSERT_FALSE(device->device_types_truncated);
    TEST_ASSERT_EQUAL_UINT32(DALI_DISCOVERY_DEVICE_TYPES_NEXT_STEPS,
                             s_bus.query_next_device_type_count);
}

void test_scan_stops_on_non_increasing_device_types(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[5] = true;

    add_multi_device_type_replies();
    add_reply(0x0BA7u, DALI_FORWARD_FRAME_BITS, DALI_OK, 3u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BA7u, DALI_FORWARD_FRAME_BITS, DALI_OK, 2u,
              DALI_BACKWARD_FRAME_BITS);
    add_next_device_type_end_replies(2u);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    const DaliDiscoveryDeviceInfo *device =
        dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->has_device_type);
    TEST_ASSERT_EQUAL_UINT8(1u, device->device_type_count);
    TEST_ASSERT_EQUAL_UINT8(3u, device->device_type);
    TEST_ASSERT_FALSE(device->device_types_truncated);
    TEST_ASSERT_EQUAL_UINT32(DALI_DISCOVERY_DEVICE_TYPES_NEXT_STEPS,
                             s_bus.query_next_device_type_count);
}

void test_scan_marks_excess_device_types_truncated(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[5] = true;

    add_multi_device_type_replies();
    for (uint8_t type = 0u; type <= DALI_DISCOVERY_MAX_DEVICE_TYPES; type++) {
        add_reply(0x0BA7u, DALI_FORWARD_FRAME_BITS, DALI_OK, type,
                  DALI_BACKWARD_FRAME_BITS);
    }

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    const DaliDiscoveryDeviceInfo *device =
        dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->has_device_type);
    TEST_ASSERT_EQUAL_UINT8(DALI_DISCOVERY_MAX_DEVICE_TYPES,
                            device->device_type_count);
    for (uint8_t type = 0u; type < DALI_DISCOVERY_MAX_DEVICE_TYPES; type++) {
        TEST_ASSERT_EQUAL_UINT8(type, device->device_types[type]);
    }
    TEST_ASSERT_TRUE(device->device_types_truncated);
    TEST_ASSERT_EQUAL_UINT32(DALI_DISCOVERY_MAX_DEVICE_TYPES + 1u,
                             s_bus.query_next_device_type_count);
}

void test_scan_does_not_mark_exact_device_type_capacity_truncated(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[5] = true;

    add_multi_device_type_replies();
    for (uint8_t type = 0u; type < DALI_DISCOVERY_MAX_DEVICE_TYPES; type++) {
        add_reply(0x0BA7u, DALI_FORWARD_FRAME_BITS, DALI_OK, type,
                  DALI_BACKWARD_FRAME_BITS);
    }
    add_reply(0x0BA7u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0xFEu,
              DALI_BACKWARD_FRAME_BITS);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    const DaliDiscoveryDeviceInfo *device =
        dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_EQUAL_UINT8(DALI_DISCOVERY_MAX_DEVICE_TYPES,
                            device->device_type_count);
    TEST_ASSERT_FALSE(device->device_types_truncated);
    TEST_ASSERT_EQUAL_UINT32(DALI_DISCOVERY_MAX_DEVICE_TYPES + 1u,
                             s_bus.query_next_device_type_count);
}

void test_scan_records_scene_levels(void)
{
    /* addr 5: scenes 0 and 7 are configured; scene 2 is MASK (0xFF).
     * Unscripted scenes time out and stay 0 in the array.
     * QUERY_SCENE_LEVEL opcode base = 0xB0, addr 5 address byte = 0x0B */
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[5] = true;
    s_bus.status[5] = 0x00u;

    add_reply(0x0BB0u, DALI_FORWARD_FRAME_BITS, DALI_OK, 120u,  DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BB2u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0xFFu, DALI_BACKWARD_FRAME_BITS);
    add_reply(0x0BB7u, DALI_FORWARD_FRAME_BITS, DALI_OK, 200u,  DALI_BACKWARD_FRAME_BITS);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->has_scene_levels);
    TEST_ASSERT_EQUAL_UINT8(120u,  device->scene_levels[0]);
    TEST_ASSERT_EQUAL_UINT8(0xFFu, device->scene_levels[2]);
    TEST_ASSERT_EQUAL_UINT8(200u,  device->scene_levels[7]);
}

void test_scan_reads_bank0_identity(void)
{
    /* addr 5 present. Bank 0 identity read: offsets 0x03..0x14 via 0x0BC5.
     * DTR1/DTR0 setup frames are no-reply and handled by the mock without scripting. */
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[5] = true;
    s_bus.status[5] = 0x00u;

    const uint8_t identity_bytes[18] = {
        0x01u, 0x23u, 0x45u, 0x67u, 0x89u, 0xABu,
        0x02u, 0x05u,
        0x10u, 0x32u, 0x54u, 0x76u, 0x98u, 0xBAu, 0xDCu, 0xFEu,
        0x03u, 0x07u,
    };
    const uint8_t expected_gtin[6] = {
        0x01u, 0x23u, 0x45u, 0x67u, 0x89u, 0xABu,
    };
    const uint8_t expected_identification[8] = {
        0x10u, 0x32u, 0x54u, 0x76u, 0x98u, 0xBAu, 0xDCu, 0xFEu,
    };

    /* READ_MEMORY_LOCATION at addr 5: address byte = (5<<1)|1 = 0x0B, opcode = 0xC5 */
    for (uint8_t i = 0u; i < (uint8_t)sizeof(identity_bytes); i++) {
        add_reply(0x0BC5u, DALI_FORWARD_FRAME_BITS, DALI_OK, identity_bytes[i],
                  DALI_BACKWARD_FRAME_BITS);
    }

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_EQUAL_UINT8(1u, found);
    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 5u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->has_identity);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected_gtin, device->identity.gtin, 6u);
    TEST_ASSERT_EQUAL_UINT8(2u, device->identity.fw_major);
    TEST_ASSERT_EQUAL_UINT8(5u, device->identity.fw_minor);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected_identification,
                                  device->identity.serial, 8u);
    TEST_ASSERT_EQUAL_UINT8(3u, device->identity.hw_major);
    TEST_ASSERT_EQUAL_UINT8(7u, device->identity.hw_minor);
    TEST_ASSERT_EQUAL_UINT32(18u, s_bus.gear_memory_read_count);
}

void test_scan_skips_identity_when_bank0_absent(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[3] = true;
    s_bus.status[3] = 0x00u;
    /* No READ_MEMORY_LOCATION replies scripted. The block read of 0x03 times
     * out, its byte-at-a-time retry of 0x03 times out as well, and
     * read_bank0_identity returns early leaving has_identity false. Two READs,
     * not one: a lost reply is worth a second try before an absent bank is
     * concluded. */

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 3u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->present);
    TEST_ASSERT_FALSE(device->has_identity);
    TEST_ASSERT_EQUAL_UINT32(2u, s_bus.gear_memory_read_count);
    /* A bank that does not answer is not a second unit, and silence earns no
     * second attempt: two READs, not four. */
    TEST_ASSERT_FALSE(device->has_identity_collision);
    TEST_ASSERT_EQUAL_UINT8(0u, inventory.identity_collision_count);
}

/*
 * Script one Bank 0 identity read at `address_byte` that meets undecodable
 * activity on byte `collide_index` of the identity block, the way two units
 * with different identification numbers answer it: every byte before that
 * decodes, because the units agree on it. Follows the block read's chunking,
 * and its byte-at-a-time retry of a failed chunk from the chunk's start.
 * Returns the READ frames the attempt transmits.
 */
static uint32_t add_identity_collision(uint8_t address_byte, uint8_t collide_index)
{
    const uint32_t read_frame  = ((uint32_t)address_byte << 8u) | 0xC5u;
    const uint8_t  chunk_size  = (uint8_t)DALI_MEMORY_MAX_SEQUENCE_READ_BYTES;
    const uint8_t  chunk_start = (uint8_t)((collide_index / chunk_size) * chunk_size);
    const uint8_t  remaining   =
        (uint8_t)(DALI_MEMORY_BANK0_IDENTITY_SIZE - chunk_start);
    const uint8_t  chunk_len   = remaining < chunk_size ? remaining : chunk_size;
    /* A one-byte chunk is not retried byte by byte: it already was one. */
    const uint8_t  passes      = (chunk_len == 1u) ? 1u : 2u;
    uint32_t       reads       = 0u;

    for (uint8_t i = 0u; i < chunk_start; i++) {
        add_reply(read_frame, DALI_FORWARD_FRAME_BITS, DALI_OK, 0x5Au,
                  DALI_BACKWARD_FRAME_BITS);
        reads++;
    }
    for (uint8_t pass = 0u; pass < passes; pass++) {
        for (uint8_t i = chunk_start; i < collide_index; i++) {
            add_reply(read_frame, DALI_FORWARD_FRAME_BITS, DALI_OK, 0x5Au,
                      DALI_BACKWARD_FRAME_BITS);
            reads++;
        }
        add_reply(read_frame, DALI_FORWARD_FRAME_BITS, DALI_ERR_RX_ACTIVITY, 0u, 0u);
        reads++;
    }
    return reads;
}

/* Where two lamps of one product usually part: the last identification byte. */
#define LAST_IDENTIFICATION_INDEX                                            \
    ((uint8_t)(DALI_MEMORY_BANK0_OFFSET_IDENTIFICATION +                     \
               DALI_MEMORY_BANK0_IDENTIFICATION_LEN - 1u -                   \
               DALI_MEMORY_BANK0_IDENTITY_FIRST))

void test_scan_marks_an_address_whose_identity_collides_twice(void)
{
    /*
     * The 2k bench: two lamps of one product on a3. They answer QUERY STATUS
     * alike, so the address decodes as one present unit, and they agree on
     * every Bank 0 byte until the identification number's last, where their
     * serials part. Both attempts at the identity collide there.
     */
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[3] = true;
    s_bus.status[3] = 0x00u;

    uint32_t reads = add_identity_collision(0x07u, LAST_IDENTIFICATION_INDEX);
    reads += add_identity_collision(0x07u, LAST_IDENTIFICATION_INDEX);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 3u);
    TEST_ASSERT_NOT_NULL(device);
    /* Still listed: the address does answer, and what it answered is true. */
    TEST_ASSERT_EQUAL_UINT8(1u, found);
    TEST_ASSERT_TRUE(device->present);
    TEST_ASSERT_TRUE(device->has_status);
    TEST_ASSERT_FALSE(device->has_identity);
    TEST_ASSERT_TRUE(device->has_identity_collision);
    TEST_ASSERT_FALSE(device->has_undecodable_activity);
    TEST_ASSERT_TRUE(dali_discovery_gear_address_contested(device));
    TEST_ASSERT_EQUAL_UINT8(1u, inventory.identity_collision_count);
    TEST_ASSERT_EQUAL_UINT8(0u, inventory.undecodable_count);
    /* Exactly two attempts, each read to the colliding byte and no further. */
    TEST_ASSERT_EQUAL_UINT32(reads, s_bus.gear_memory_read_count);
}

void test_scan_takes_an_identity_that_decodes_on_the_second_read(void)
{
    /* One collided attempt, then a clean one: something caught one read, and
     * a single unit answers here. Nothing is flagged. */
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    s_bus.present[3] = true;
    s_bus.status[3] = 0x00u;

    uint32_t reads = add_identity_collision(0x07u, 0u);
    for (uint8_t i = 0u; i < DALI_MEMORY_BANK0_IDENTITY_SIZE; i++) {
        add_reply(0x07C5u, DALI_FORWARD_FRAME_BITS, DALI_OK, (uint8_t)(0x20u + i),
                  DALI_BACKWARD_FRAME_BITS);
        reads++;
    }

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 3u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_TRUE(device->has_identity);
    TEST_ASSERT_EQUAL_UINT8(0x20u + LAST_IDENTIFICATION_INDEX,
                            device->identity.serial[DALI_MEMORY_BANK0_IDENTIFICATION_LEN - 1u]);
    TEST_ASSERT_FALSE(device->has_identity_collision);
    TEST_ASSERT_FALSE(dali_discovery_gear_address_contested(device));
    TEST_ASSERT_EQUAL_UINT8(0u, inventory.identity_collision_count);
    TEST_ASSERT_EQUAL_UINT32(reads, s_bus.gear_memory_read_count);
}

void test_scan_counts_an_identity_collision_found_through_the_device_probe(void)
{
    /*
     * The walk's other route to gear: QUERY STATUS missed, the Part 103 probe
     * answered, and enrichment's decoded QUERY GROUPS showed gear after all.
     * Its Bank 0 is read from there, so a collision must be counted there too.
     */
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;
    add_reply(0x07FE35u, DALI_EXTENDED_FRAME_BITS, DALI_OK, 2u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x07C0u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0x04u,
              DALI_BACKWARD_FRAME_BITS);
    add_reply(0x07C1u, DALI_FORWARD_FRAME_BITS, DALI_OK, 0x00u,
              DALI_BACKWARD_FRAME_BITS);
    (void)add_identity_collision(0x07u, LAST_IDENTIFICATION_INDEX);
    (void)add_identity_collision(0x07u, LAST_IDENTIFICATION_INDEX);

    DaliDiscoveryTransport t = transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    const DaliDiscoveryDeviceInfo *device = dali_discovery_inventory_get(&inventory, 3u);
    TEST_ASSERT_NOT_NULL(device);
    TEST_ASSERT_FALSE(device->has_status);
    TEST_ASSERT_TRUE(device->has_control_gear);
    TEST_ASSERT_TRUE(device->has_identity_collision);
    TEST_ASSERT_TRUE(dali_discovery_gear_address_contested(device));
    TEST_ASSERT_EQUAL_UINT8(1u, inventory.identity_collision_count);
}

void test_store_identity_withdraws_an_identity_collision(void)
{
    DaliDiscoveryInventory inventory;
    TEST_ASSERT_EQUAL(DALI_OK, dali_discovery_inventory_reset(&inventory));
    inventory.devices[3].present                = true;
    inventory.devices[3].has_control_gear       = true;
    inventory.devices[3].has_identity_collision = true;
    inventory.identity_collision_count          = 1u;
    inventory.devices[5].present                = true;
    inventory.devices[5].has_control_gear       = true;

    DaliMemoryBank0Identity identity;
    memset(&identity, 0, sizeof(identity));
    identity.serial[7] = 0x42u;

    /* A decoded read is what one unit looks like: the collision goes. */
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_inventory_store_identity(&inventory, 3u, &identity));
    TEST_ASSERT_TRUE(inventory.devices[3].has_identity);
    TEST_ASSERT_EQUAL_UINT8(0x42u, inventory.devices[3].identity.serial[7]);
    TEST_ASSERT_FALSE(inventory.devices[3].has_identity_collision);
    TEST_ASSERT_FALSE(dali_discovery_gear_address_contested(&inventory.devices[3]));
    TEST_ASSERT_EQUAL_UINT8(0u, inventory.identity_collision_count);

    /* An address that never collided leaves the count alone. */
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_inventory_store_identity(&inventory, 5u, &identity));
    TEST_ASSERT_TRUE(inventory.devices[5].has_identity);
    TEST_ASSERT_EQUAL_UINT8(0u, inventory.identity_collision_count);

    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_inventory_store_identity(NULL, 3u, &identity));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_inventory_store_identity(&inventory,
                                                              DALI_SHORT_ADDRESS_COUNT,
                                                              &identity));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID,
                      dali_discovery_inventory_store_identity(&inventory, 3u, NULL));
}

void test_gear_address_contested_reads_both_kinds_and_only_gear(void)
{
    DaliDiscoveryDeviceInfo device;
    memset(&device, 0, sizeof(device));

    TEST_ASSERT_FALSE(dali_discovery_gear_address_contested(NULL));
    TEST_ASSERT_FALSE(dali_discovery_gear_address_contested(&device));

    /* The device space is independent: a collision there says nothing here. */
    device.has_undecodable_device_activity = true;
    TEST_ASSERT_FALSE(dali_discovery_gear_address_contested(&device));

    device.has_undecodable_activity = true;
    TEST_ASSERT_TRUE(dali_discovery_gear_address_contested(&device));

    memset(&device, 0, sizeof(device));
    device.present                = true;
    device.has_identity_collision = true;
    TEST_ASSERT_TRUE(dali_discovery_gear_address_contested(&device));
}

/* ---------------------------------------------------------------------------
 * Scan quiescence
 * --------------------------------------------------------------------------*/

/*
 * The default is silence on the device address space, and it has to stay that
 * way: every existing caller of dali_discovery_scan() passes no options, and an
 * unattended walk that silenced occupancy for minutes would be a behaviour
 * change nobody asked for.
 */
void test_scan_without_options_sends_no_quiescence(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.present[5] = true;
    s_bus.status[5] = 0x80u;

    DaliDiscoveryTransport t = quiescing_transport();
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan(&inventory, &t, NULL, NULL, &found));

    TEST_ASSERT_EQUAL_UINT8(1u, found);
    TEST_ASSERT_EQUAL_UINT32(0u, s_q.start_count);
    TEST_ASSERT_EQUAL_UINT32(0u, s_q.stop_count);
    TEST_ASSERT_EQUAL_UINT32(0u, s_q.delay_count);
}

void test_scan_quiescence_brackets_the_walk(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.present[5] = true;
    s_bus.status[5] = 0x80u;

    DaliDiscoveryTransport t = quiescing_transport();
    DaliDiscoveryScanOptions options = quiescing_options();
    DaliDiscoveryScanResult result;

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan_ex(&inventory, &t, NULL, NULL, &found,
                                             &options, &result));

    TEST_ASSERT_EQUAL_UINT32(1u, s_q.start_count);
    TEST_ASSERT_EQUAL_UINT32(1u, s_q.stop_count);
    /* START before the walk transmits anything, STOP after all of it. */
    TEST_ASSERT_EQUAL_UINT32(0u, s_q.tx_at_start);
    TEST_ASSERT_GREATER_THAN_UINT32(0u, s_q.tx_at_stop);
    /* The settle is what makes the START worth sending. */
    TEST_ASSERT_EQUAL_UINT32(1u, s_q.delay_count);
    TEST_ASSERT_EQUAL_UINT32(DALI_DISCOVERY_QUIESCENT_SETTLE_MS,
                             s_q.last_delay_ms);

    TEST_ASSERT_TRUE(result.quiescence_requested);
    TEST_ASSERT_TRUE(result.quiescence_started);
    TEST_ASSERT_TRUE(result.quiescence_release_attempted);
    TEST_ASSERT_FALSE(result.quiescent_state_unknown);
    TEST_ASSERT_EQUAL(DALI_OK, result.quiescence_error);
    TEST_ASSERT_EQUAL_UINT8(1u, found);
}

/*
 * The constraint the whole bracket turns on: a walk that fails partway must
 * still release, or the installation is left deaf to its own sensors by a scan
 * that already went wrong.
 */
void test_scan_quiescence_releases_after_a_failed_walk(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.bus_error_addr = 3;
    s_bus.bus_error = DALI_ERR_BUS_STUCK;

    DaliDiscoveryTransport t = quiescing_transport();
    DaliDiscoveryScanOptions options = quiescing_options();
    DaliDiscoveryScanResult result;

    TEST_ASSERT_EQUAL(DALI_ERR_BUS_STUCK,
                      dali_discovery_scan_ex(&inventory, &t, NULL, NULL, &found,
                                             &options, &result));

    TEST_ASSERT_EQUAL_UINT32(1u, s_q.start_count);
    TEST_ASSERT_EQUAL_UINT32(1u, s_q.stop_count);
    TEST_ASSERT_TRUE(result.quiescence_release_attempted);
    TEST_ASSERT_FALSE(result.quiescent_state_unknown);
}

/*
 * No delay means no settle, and quiescence without its settle is hardening that
 * is not there. Refused outright rather than half-applied — and this fixture is
 * the integration's scan transport, so this is also the vector that keeps the
 * unattended walk out of the bracket.
 */
void test_scan_quiescence_is_refused_without_a_delay(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.present[5] = true;
    s_bus.status[5] = 0x80u;

    DaliDiscoveryTransport t = transport();
    DaliDiscoveryScanOptions options = quiescing_options();
    DaliDiscoveryScanResult result;

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan_ex(&inventory, &t, NULL, NULL, &found,
                                             &options, &result));

    TEST_ASSERT_TRUE(result.quiescence_requested);
    TEST_ASSERT_FALSE(result.quiescence_started);
    TEST_ASSERT_FALSE(result.quiescence_release_attempted);
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID, result.quiescence_error);
    TEST_ASSERT_EQUAL_UINT32(0u, s_q.start_count);
    TEST_ASSERT_EQUAL_UINT32(0u, s_q.stop_count);
    /* The walk itself is unaffected. */
    TEST_ASSERT_EQUAL_UINT8(1u, found);
}

/*
 * Hardening, not a precondition. A START that never transmits does not stop the
 * operator commissioning a bus, and the STOP is still attempted because a frame
 * that reached the wire before failing is exactly the case that leaves devices
 * quiet.
 */
void test_scan_runs_and_still_releases_when_the_start_fails(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.present[5] = true;
    s_bus.status[5] = 0x80u;
    s_q.start_result = DALI_ERR_BUS_STUCK;

    DaliDiscoveryTransport t = quiescing_transport();
    DaliDiscoveryScanOptions options = quiescing_options();
    DaliDiscoveryScanResult result;

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan_ex(&inventory, &t, NULL, NULL, &found,
                                             &options, &result));

    TEST_ASSERT_EQUAL_UINT8(1u, found);
    TEST_ASSERT_FALSE(result.quiescence_started);
    TEST_ASSERT_EQUAL(DALI_ERR_BUS_STUCK, result.quiescence_error);
    TEST_ASSERT_EQUAL_UINT32(1u, s_q.stop_count);
    /* Nothing was ever silenced, so nothing is left in an unknown state. */
    TEST_ASSERT_FALSE(result.quiescent_state_unknown);
}

/*
 * The one an operator has to act on: the devices were silenced and the release
 * did not land, so something has to say 'quiescent off all'.
 */
void test_scan_quiescence_reports_a_failed_release(void)
{
    DaliDiscoveryInventory inventory;
    uint8_t found = 0u;

    s_bus.present[5] = true;
    s_bus.status[5] = 0x80u;
    s_q.stop_result = DALI_ERR_TIMEOUT;

    DaliDiscoveryTransport t = quiescing_transport();
    DaliDiscoveryScanOptions options = quiescing_options();
    DaliDiscoveryScanResult result;

    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_discovery_scan_ex(&inventory, &t, NULL, NULL, &found,
                                             &options, &result));

    TEST_ASSERT_TRUE(result.quiescence_started);
    TEST_ASSERT_TRUE(result.quiescence_release_attempted);
    TEST_ASSERT_TRUE(result.quiescent_state_unknown);
    TEST_ASSERT_EQUAL(DALI_ERR_TIMEOUT, result.quiescence_error);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_scan_without_options_sends_no_quiescence);
    RUN_TEST(test_scan_quiescence_brackets_the_walk);
    RUN_TEST(test_scan_quiescence_releases_after_a_failed_walk);
    RUN_TEST(test_scan_quiescence_is_refused_without_a_delay);
    RUN_TEST(test_scan_runs_and_still_releases_when_the_start_fails);
    RUN_TEST(test_scan_quiescence_reports_a_failed_release);
    RUN_TEST(test_scan_yields_the_bus_while_it_walks);
    RUN_TEST(test_scan_records_responders_and_callback);
    RUN_TEST(test_scan_ignores_timeouts_and_malformed_slots);
    RUN_TEST(test_scan_aborts_on_bus_error);
    RUN_TEST(test_scan_records_undecodable_activity_and_keeps_scanning);
    RUN_TEST(test_scan_records_undecodable_control_device_activity);
    RUN_TEST(test_scan_still_aborts_on_a_real_bus_error);
    RUN_TEST(test_scan_asks_again_after_an_intervening_frame);
    RUN_TEST(test_scan_asks_again_after_an_rx_overflow);
    RUN_TEST(test_scan_stops_when_an_address_is_intervened_twice);
    RUN_TEST(test_query_status_rejects_bad_reply_width);
    RUN_TEST(test_query_input_device_clamps_and_keeps_optional_timeouts);
    RUN_TEST(test_query_input_device_reads_event_addressing);
    RUN_TEST(test_query_input_device_rejects_an_out_of_range_group_slot);
    RUN_TEST(test_query_input_device_records_type_errors);
    RUN_TEST(test_inventory_update_input_device_marks_present);
    RUN_TEST(test_query_device_type_returns_value);
    RUN_TEST(test_query_version_returns_value);
    RUN_TEST(test_query_actual_level_returns_value);
    RUN_TEST(test_query_level_limits_validate_replies);
    RUN_TEST(test_query_dt6_dimming_curve_is_atomic_and_typed);
    RUN_TEST(test_scan_stores_device_type_version_and_level);
    RUN_TEST(test_query_groups_returns_bitmask);
    RUN_TEST(test_build_device_type_query_sequence_layout);
    RUN_TEST(test_build_device_type_query_sequence_carries_the_requested_type);
    RUN_TEST(test_build_device_type_query_sequence_rejects_bad_arguments);
    RUN_TEST(test_build_profile_sequence_layout);
    RUN_TEST(test_build_profile_sequence_rejects_bad_arguments);
    RUN_TEST(test_build_groups_sequence_layout);
    RUN_TEST(test_build_groups_sequence_rejects_bad_arguments);
    RUN_TEST(test_build_device_types_sequence_layout);
    RUN_TEST(test_build_device_types_sequence_rejects_bad_arguments);
    RUN_TEST(test_profile_from_sequence_distinguishes_standard_and_linear_curves);
    RUN_TEST(test_profile_from_sequence_keeps_limits_when_curve_is_unavailable);
    RUN_TEST(test_profile_from_sequence_preserves_output_on_invalid_or_incomplete_limits);
    RUN_TEST(test_groups_from_sequence_assembles_low_and_high_bytes);
    RUN_TEST(test_groups_from_sequence_reports_failure_and_missing_replies);
    RUN_TEST(test_device_types_from_sequence_collects_ascending_list);
    RUN_TEST(test_device_types_from_sequence_keeps_types_gathered_before_a_failure);
    RUN_TEST(test_device_types_from_sequence_handles_single_type_and_no_types);
    RUN_TEST(test_device_types_from_sequence_marks_truncation_at_capacity);
    RUN_TEST(test_u8_from_sequence_boundaries);
    RUN_TEST(test_scan_stores_group_membership);
    RUN_TEST(test_scan_detects_input_device_by_instance_count);
    RUN_TEST(test_scan_detects_pure_input_device_without_gear_status);
    RUN_TEST(test_scan_classifies_gear_when_status_reply_is_missed);
    RUN_TEST(test_scan_tolerates_group_query_timeout);
    RUN_TEST(test_scan_enriches_dt6_device);
    RUN_TEST(test_scan_skips_dt6_enrichment_for_non_dt6_devices);
    RUN_TEST(test_scan_reads_bank0_identity);
    RUN_TEST(test_scan_skips_identity_when_bank0_absent);
    RUN_TEST(test_scan_marks_an_address_whose_identity_collides_twice);
    RUN_TEST(test_scan_takes_an_identity_that_decodes_on_the_second_read);
    RUN_TEST(test_scan_counts_an_identity_collision_found_through_the_device_probe);
    RUN_TEST(test_store_identity_withdraws_an_identity_collision);
    RUN_TEST(test_gear_address_contested_reads_both_kinds_and_only_gear);
    RUN_TEST(test_has_device_type_helper);
    RUN_TEST(test_scan_enriches_multi_device_type_gear);
    RUN_TEST(test_scan_handles_gear_with_no_device_types);
    RUN_TEST(test_scan_ignores_malformed_device_type_reply);
    RUN_TEST(test_scan_stops_on_invalid_next_device_type_mask);
    RUN_TEST(test_scan_stops_on_malformed_next_device_type_reply);
    RUN_TEST(test_scan_stops_on_non_increasing_device_types);
    RUN_TEST(test_scan_marks_excess_device_types_truncated);
    RUN_TEST(test_scan_does_not_mark_exact_device_type_capacity_truncated);
    RUN_TEST(test_scan_records_scene_levels);
    RUN_TEST(test_scan_rejects_frame_only_transport_without_traffic);
    RUN_TEST(test_invalid_arguments_are_rejected);
    return UNITY_END();
}
