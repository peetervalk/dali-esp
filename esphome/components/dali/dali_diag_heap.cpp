/*
 * Diagnostic only; not for dev or main.
 *
 * 1k panicked in tlsf_free(), "block already marked as free", under close(). The
 * crash record names the second free and not the first. This remembers who
 * allocated and freed blocks the size of a TCP connection, looks at a block's own
 * header before each free, and when it is already marked free keeps a report and
 * leaves the block alone, so the node carries on and can be asked.
 */
#include <cinttypes>
#include <cstring>

#include <esp_debug_helpers.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

extern "C" {
#include <lwip/priv/tcp_priv.h>
}

namespace {
constexpr size_t PCS = 9, RING = 96, SHOW = 6;
constexpr uint32_t SIZE_MIN = 152, SIZE_MAX_ = 200;  // sizeof(struct tcp_pcb) is 168 here

struct Event {
  uint32_t ptr, size, ms, count;
  char what;  // 'A' allocated, 'F' freed
  uint8_t core;
  char task[12];
  uint32_t pc[PCS];
  uint32_t flags, errf, arg;  // a connection as it is freed
};
// One step in a connection's life, from the socket layer.
struct Step {
  uint32_t us, pcb, arg, errf;
  uint16_t flags_in, flags_out;
  uint8_t state_in, state_out;
  int8_t ret;
  char what;  // 'S' shutdown, 'C' close, 'A' callback argument set, 'E' error callback set
  char task[8];
};
constexpr size_t STEPS = 128, STEPS_SHOWN = 16;
Step steps[STEPS], step_report[STEPS_SHOWN];
uint32_t step_next;
uint8_t step_count;
Event ring[RING];
uint32_t ring_next;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

struct Report {
  uint32_t seen;
  uint32_t ptr, header;
  uint32_t before[12], after[12];
  Event now, past[SHOW];
  uint8_t pasts;
} report;

inline bool in_dram(uint32_t p) { return p >= 0x3FFAE000u && p < 0x40000000u && (p & 3u) == 0u; }

void fill(Event &e, char what, uint32_t ptr, uint32_t size) {
  e.what = what; e.ptr = ptr; e.size = size;
  e.ms = (uint32_t) (esp_timer_get_time() / 1000); e.core = (uint8_t) xPortGetCoreID();
  const char *name = xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED ? "-" : pcTaskGetName(nullptr);
  strncpy(e.task, name, sizeof(e.task) - 1); e.task[sizeof(e.task) - 1] = 0;
  memset(e.pc, 0, sizeof(e.pc));
  e.flags = e.errf = e.arg = 0;
  if (what == 'F' && size == sizeof(struct tcp_pcb)) {
    const struct tcp_pcb *pcb = (const struct tcp_pcb *) ptr;
    e.flags = pcb->flags; e.errf = (uint32_t) pcb->errf; e.arg = (uint32_t) pcb->callback_arg;
  }
  esp_backtrace_frame_t f{};
  esp_backtrace_get_start(&f.pc, &f.sp, &f.next_pc);
  // The first two frames are this file.
  for (size_t i = 0; i < PCS + 2 && f.next_pc != 0; i++) {
    if (!esp_backtrace_get_next_frame(&f)) break;
    if (i >= 1 && i - 1 < PCS) e.pc[i - 1] = (f.pc & 0x3FFFFFFFu) | 0x40000000u;
  }
}
void remember(const Event &e) {
  portENTER_CRITICAL(&mux);
  ring[ring_next % RING] = e; ring[ring_next % RING].count = ring_next; ring_next++;
  portEXIT_CRITICAL(&mux);
}
}  // namespace

static void step(char what, const struct tcp_pcb *pcb, uint16_t flags, uint8_t state, uint32_t arg, uint32_t errf, int ret, bool after) {
  portENTER_CRITICAL(&mux);
  Step &s = steps[step_next++ % STEPS];
  s.us = (uint32_t) esp_timer_get_time(); s.pcb = (uint32_t) pcb; s.arg = arg; s.errf = errf;
  s.flags_in = flags; s.state_in = state; s.ret = (int8_t) ret; s.what = what;
  s.flags_out = after ? pcb->flags : 0; s.state_out = after ? (uint8_t) pcb->state : 99;
  strncpy(s.task, pcTaskGetName(nullptr), sizeof(s.task) - 1);
  portEXIT_CRITICAL(&mux);
}

static void bad_free(uint32_t p, uint32_t header) {
  const uint32_t size = header & ~3u;
  portENTER_CRITICAL(&mux);
  const bool first = report.seen++ == 0u;
  portEXIT_CRITICAL(&mux);
  if (first) {
    report.ptr = p; report.header = header;
    for (size_t i = 0; i < 12; i++) { report.before[i] = ((uint32_t *) (p - 48u))[i]; report.after[i] = ((uint32_t *) p)[i]; }
    fill(report.now, 'F', p, size);
    portENTER_CRITICAL(&mux);
    for (uint32_t k = 0; k < RING && k < ring_next && report.pasts < SHOW; k++) {
      const Event &e = ring[(ring_next - 1u - k) % RING];
      if (p + 200u > e.ptr && p < e.ptr + 200u) report.past[report.pasts++] = e;
    }
    for (uint32_t k = 0; k < STEPS && k < step_next && step_count < STEPS_SHOWN; k++) {
      const Step &s = steps[(step_next - 1u - k) % STEPS];
      if (s.pcb == p) step_report[step_count++] = s;
    }
    portEXIT_CRITICAL(&mux);
  }
}

extern "C" {
err_t __real_tcp_shutdown(struct tcp_pcb *pcb, int rx, int tx);
err_t __real_tcp_close_ext(struct tcp_pcb *pcb, u8_t rst);
void __real_tcp_arg(struct tcp_pcb *pcb, void *arg);
void __real_tcp_err(struct tcp_pcb *pcb, tcp_err_fn err);
err_t __wrap_tcp_shutdown(struct tcp_pcb *pcb, int rx, int tx) {
  const uint16_t f = pcb->flags; const uint8_t st = pcb->state; const uint32_t a = (uint32_t) pcb->callback_arg, e = (uint32_t) pcb->errf;
  const err_t r = __real_tcp_shutdown(pcb, rx, tx);
  step('S', pcb, f, st, a, e, r, true);
  return r;
}
err_t __wrap_tcp_close_ext(struct tcp_pcb *pcb, u8_t rst) {
  step('C', pcb, pcb->flags, pcb->state, (uint32_t) pcb->callback_arg, (uint32_t) pcb->errf, rst, false);
  // A connection lwIP has freed already. Going on would count it out twice, and
  // lwIP then takes no new connection at all.
  const uint32_t header = *(volatile uint32_t *) ((uint32_t) pcb - 4u);
  if (header & 1u) {
    bad_free((uint32_t) pcb, header);
    return ERR_OK;
  }
  return __real_tcp_close_ext(pcb, rst);
}
void __wrap_tcp_arg(struct tcp_pcb *pcb, void *arg) {
  if (pcb != nullptr) step('A', pcb, pcb->flags, pcb->state, (uint32_t) pcb->callback_arg, (uint32_t) arg, 0, false);
  __real_tcp_arg(pcb, arg);
}
void __wrap_tcp_err(struct tcp_pcb *pcb, tcp_err_fn err) {
  if (pcb != nullptr) step('E', pcb, pcb->flags, pcb->state, (uint32_t) pcb->callback_arg, (uint32_t) err, 0, false);
  __real_tcp_err(pcb, err);
}
void __real_heap_caps_free(void *ptr);
void *__real_heap_caps_malloc_default(size_t size);

void *__wrap_heap_caps_malloc_default(size_t size) {
  void *p = __real_heap_caps_malloc_default(size);
  if (p != nullptr && size >= SIZE_MIN && size <= SIZE_MAX_ && in_dram((uint32_t) p) && !xPortInIsrContext()) {
    Event e; fill(e, 'A', (uint32_t) p, size); remember(e);
  }
  return p;
}

void __wrap_heap_caps_free(void *ptr) {
  const uint32_t p = (uint32_t) ptr;
  if (in_dram(p) && !xPortInIsrContext()) {
    const uint32_t header = *(volatile uint32_t *) (p - 4u), size = header & ~3u;
    if (header & 1u) {  // what tlsf_free() asserts on
      bad_free(p, header);
      return;  // leaked on purpose
    }
    if (size >= SIZE_MIN && size <= SIZE_MAX_) { Event e; fill(e, 'F', p, size); remember(e); }
  }
  __real_heap_caps_free(ptr);
}

typedef void (*DaliDiagPrint)(const char *fmt, ...);
static void show(DaliDiagPrint out, const char *label, const Event &e) {
  out("%s %c ptr=%08" PRIx32 " size=%" PRIu32 " at %" PRIu32 " ms, core %u, task %s:", label, e.what, e.ptr, e.size, e.ms, e.core, e.task);
  for (uint32_t pc : e.pc) if (pc != 0u) out(" 0x%08" PRIx32, pc);
  if (e.what == 'F') out(" | flags=%02" PRIx32 " errf=%08" PRIx32 " arg=%08" PRIx32, e.flags, e.errf, e.arg);
  out("\r\n");
}
void dali_diag_heap_print(DaliDiagPrint out) {
  out("Heap diag:        %" PRIu32 " bad free(s), %" PRIu32 " events, now %" PRIu32 " ms\r\n", report.seen, ring_next, (uint32_t) (esp_timer_get_time() / 1000));
  if (report.seen == 0u) return;
  out("  header=%08" PRIx32 " before:", report.header);
  for (uint32_t w : report.before) out(" %08" PRIx32, w);
  out("\r\n  after:");
  for (uint32_t w : report.after) out(" %08" PRIx32, w);
  out("\r\n");
  show(out, "  bad free ", report.now);
  for (uint8_t i = 0; i < report.pasts; i++) show(out, "  earlier  ", report.past[i]);
  for (uint8_t i = 0; i < step_count; i++) {
    const Step &s = step_report[i];
    out("  step %c at %" PRIu32 " us, %s: state %u>%u flags %02x>%02x", s.what, s.us, s.task, s.state_in, s.state_out, s.flags_in, s.flags_out);
    out(" arg=%08" PRIx32 " errf/new=%08" PRIx32 " ret=%d\r\n", s.arg, s.errf, s.ret);
  }
}
uint32_t dali_diag_heap_bad(void) { return report.seen; }
}
