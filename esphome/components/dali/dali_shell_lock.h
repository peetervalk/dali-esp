#pragma once

/*
 * dali_shell_lock.h — the key on the web shell
 *
 * One connection's end of Noise_NNpsk0_25519_ChaChaPoly_SHA256, with the
 * browser as initiator. dali_web.h, "A locked session", has the exchange; this
 * is the cryptography under it, over noise-c, the library ESPHome's own native
 * API and OTA encryption use. It moves no bytes and knows nothing of WebSocket
 * frames.
 *
 * ── Why not ESPHome's NoiseResponderHandshake ───────────────────────────────
 *
 * That class wraps the same library calls, and is written for ESPHome's loop.
 * Its write_message() moves the loop's own timing forward, and its init() takes
 * the key pair the API server prepared ahead of time out of a global slot, with
 * no lock. The shell has a task of its own. Two tasks emptying that slot at once
 * could give two connections one ephemeral key. noise-c keeps no state outside
 * the objects it hands out, so calling it here shares nothing.
 *
 * Used on the shell task only.
 */

#include "esphome/core/defines.h"

#ifdef USE_DALI_SHELL_ENCRYPTION

extern "C" {
#include "../../../components/dali/dali_web.h"
}

#include <cstddef>
#include <cstdint>

// <noise/protocol.h>, which this header keeps out of its includers.
using NoiseCipherState = struct NoiseCipherState_s;

namespace esphome {
namespace dali {

class DaliShellLock {
 public:
  enum class Answer : uint8_t {
    OK = 0,
    WRONG_KEY,  // not a hello made with this key
    FAILED,     // the device could not run the handshake; out of heap, most likely
  };

  DaliShellLock() = default;
  ~DaliShellLock() { clear(); }
  DaliShellLock(const DaliShellLock &) = delete;
  DaliShellLock &operator=(const DaliShellLock &) = delete;

  /*
   * Check the browser's hello against `key` and write the answer to it. On OK
   * the ciphers are ready, and `out` holds DALI_WEB_LOCK_HELLO_LEN bytes.
   * `hello` is consumed: noise-c decrypts in place and then wipes it.
   */
  Answer answer(const uint8_t key[DALI_WEB_LOCK_KEY_LEN], uint8_t *hello, size_t hello_len,
                uint8_t out[DALI_WEB_LOCK_HELLO_LEN]);

  /* The handshake has run. It does not say the browser is live; see the third
   * message in dali_web.h. */
  bool ready() const { return send_ != nullptr && recv_ != nullptr; }

  /*
   * Decrypt one message in place. False when it was not made by the other end of
   * this connection, or is out of its order, and then nothing further can be
   * opened: the connection is finished. Output gathered before that can still be
   * sealed and sent.
   */
  bool open(uint8_t *data, size_t sealed_len, size_t *len);

  /* Encrypt one message in place. The result is DALI_WEB_LOCK_TAG_LEN longer and
   * must fit `cap`. Returns its length, or 0 on failure. */
  size_t seal(uint8_t *data, size_t len, size_t cap);

  /* Take the ciphers of `other`, which is left clear. */
  void take(DaliShellLock &other);
  void clear();

 protected:
  NoiseCipherState *send_{nullptr};
  NoiseCipherState *recv_{nullptr};
};

}  // namespace dali
}  // namespace esphome

#endif  // USE_DALI_SHELL_ENCRYPTION
