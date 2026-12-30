/*
 * dali_shell_lock.cpp — the key on the web shell, over noise-c
 *
 * See dali_shell_lock.h. noise-c allocates each object it hands out: the
 * handshake state for as long as answer() runs, and the two ciphers for as long
 * as the connection does.
 */

#include "dali_shell_lock.h"

#ifdef USE_DALI_SHELL_ENCRYPTION

#include <noise/protocol.h>

// noise-c declares this only in a header of its own sources.
extern "C" void noise_rand_bytes(void *bytes, size_t size);

namespace esphome {
namespace dali {

/*
 * noise-c takes its randomness from noise_rand_bytes(), which ESPHome defines
 * over the hardware generator, in the file that holds its own handshake class.
 * The linker leaves that file out when nothing here names anything in it, and
 * then finds the function missing: a shell with a key on a device whose API has
 * none did not link. esp_fill_random(), under it, may be called from any task.
 */
__attribute__((used)) static void (*const s_keep_noise_rand_bytes)(void *, size_t) =
    noise_rand_bytes;

DaliShellLock::Answer DaliShellLock::answer(const uint8_t key[DALI_WEB_LOCK_KEY_LEN],
                                            uint8_t *hello, size_t hello_len,
                                            uint8_t out[DALI_WEB_LOCK_HELLO_LEN])
{
    clear();
    if (hello == nullptr || hello_len != DALI_WEB_LOCK_HELLO_LEN) {
        return Answer::WRONG_KEY;
    }

    NoiseProtocolId id = {};
    id.prefix_id = NOISE_PREFIX_STANDARD;
    id.pattern_id = NOISE_PATTERN_NN;
    id.modifier_ids[0] = NOISE_MODIFIER_PSK0;
    id.dh_id = NOISE_DH_CURVE25519;
    id.cipher_id = NOISE_CIPHER_CHACHAPOLY;
    id.hash_id = NOISE_HASH_SHA256;
    id.hybrid_id = NOISE_DH_NONE;

    NoiseHandshakeState *handshake = nullptr;
    if (noise_handshakestate_new_by_id(&handshake, &id, NOISE_ROLE_RESPONDER) !=
        NOISE_ERROR_NONE) {
        return Answer::FAILED;
    }

    static const char prologue[] = DALI_WEB_LOCK_PROLOGUE;
    Answer result = Answer::FAILED;
    if (noise_handshakestate_set_pre_shared_key(handshake, key, DALI_WEB_LOCK_KEY_LEN) ==
            NOISE_ERROR_NONE &&
        noise_handshakestate_set_prologue(handshake, prologue, sizeof(prologue) - 1u) ==
            NOISE_ERROR_NONE &&
        noise_handshakestate_start(handshake) == NOISE_ERROR_NONE) {
        /* The tag is checked here, before any curve arithmetic, so a stranger's
         * hello costs a few hashes. */
        NoiseBuffer message;
        noise_buffer_set_input(message, hello, hello_len);
        if (noise_handshakestate_read_message(handshake, &message, nullptr) !=
            NOISE_ERROR_NONE) {
            result = Answer::WRONG_KEY;
        } else {
            noise_buffer_set_output(message, out, DALI_WEB_LOCK_HELLO_LEN);
            if (noise_handshakestate_write_message(handshake, &message, nullptr) ==
                    NOISE_ERROR_NONE &&
                message.size == DALI_WEB_LOCK_HELLO_LEN &&
                noise_handshakestate_split(handshake, &send_, &recv_) == NOISE_ERROR_NONE) {
                result = Answer::OK;
            }
        }
    }
    noise_handshakestate_free(handshake);
    if (result != Answer::OK) {
        clear();
    }
    return result;
}

bool DaliShellLock::open(uint8_t *data, size_t sealed_len, size_t *len)
{
    *len = 0u;
    if (recv_ == nullptr || data == nullptr) {
        return false;
    }
    NoiseBuffer message;
    noise_buffer_set_input(message, data, sealed_len);
    if (noise_cipherstate_decrypt(recv_, &message) != NOISE_ERROR_NONE) {
        noise_cipherstate_free(recv_);
        recv_ = nullptr;
        return false;
    }
    *len = message.size;
    return true;
}

size_t DaliShellLock::seal(uint8_t *data, size_t len, size_t cap)
{
    if (send_ == nullptr || data == nullptr) {
        return 0u;
    }
    NoiseBuffer message;
    noise_buffer_set_inout(message, data, len, cap);
    if (noise_cipherstate_encrypt(send_, &message) != NOISE_ERROR_NONE) {
        return 0u;
    }
    return message.size;
}

void DaliShellLock::take(DaliShellLock &other)
{
    if (this == &other) {
        return;
    }
    clear();
    send_ = other.send_;
    recv_ = other.recv_;
    other.send_ = nullptr;
    other.recv_ = nullptr;
}

/* noise_cipherstate_free() wipes the key before it frees it. */
void DaliShellLock::clear()
{
    if (send_ != nullptr) {
        noise_cipherstate_free(send_);
        send_ = nullptr;
    }
    if (recv_ != nullptr) {
        noise_cipherstate_free(recv_);
        recv_ = nullptr;
    }
}

}  // namespace dali
}  // namespace esphome

#endif  // USE_DALI_SHELL_ENCRYPTION
