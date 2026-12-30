/*
 * lock.js — the browser's end of a locked shell session
 *
 * Noise_NNpsk0_25519_ChaChaPoly_SHA256 as the initiator, over the primitives in
 * noble.min.js. The device's end is dali_shell_lock.cpp, and the exchange both
 * follow is in dali_web.h, "A locked session". Put into the page at build time,
 * only when the YAML gives the shell a key; see _web_lock_script() in
 * __init__.py.
 *
 * Names follow the Noise specification, revision 34: h is the handshake hash,
 * ck the chaining key.
 */
function createLock(noble) {
  "use strict";
  const PROTOCOL = "Noise_NNpsk0_25519_ChaChaPoly_SHA256";
  const PROLOGUE = "dali-esp shell 1";   // DALI_WEB_LOCK_PROLOGUE in dali_web.h
  const KEY_LEN = 32;
  const PUBLIC_LEN = 32;
  const HELLO_LEN = 48;                  // DALI_WEB_LOCK_HELLO_LEN
  const NONE = new Uint8Array(0);

  // A shell line is ASCII, and the device sends nothing else.
  function bytes(text) { return new TextEncoder().encode(text); }
  function text(data) { return new TextDecoder().decode(data); }

  function concat() {
    let len = 0;
    for (const part of arguments) len += part.length;
    const all = new Uint8Array(len);
    let at = 0;
    for (const part of arguments) { all.set(part, at); at += part.length; }
    return all;
  }

  // Section 4.3
  function hkdf(ck, material, count) {
    const temp = noble.hmac(noble.sha256, ck, material);
    const outputs = [];
    let last = NONE;
    for (let i = 1; i <= count; i++) {
      last = noble.hmac(noble.sha256, temp, concat(last, Uint8Array.of(i)));
      outputs.push(last);
    }
    return outputs;
  }

  // Section 5.1. The nonce counts messages, so one that is dropped, repeated or
  // out of order does not open.
  function cipher(key) {
    let count = 0;
    function next(ad) {
      const nonce = new Uint8Array(12);
      new DataView(nonce.buffer).setUint32(4, count++, true);
      return noble.chacha20poly1305(key, nonce, ad);
    }
    return {
      seal: function (data, ad) { return next(ad || NONE).encrypt(data); },
      open: function (data, ad) { return next(ad || NONE).decrypt(data); }
    };
  }

  /* The key as the YAML writes it: 32 bytes in base64. Null when it is not one. */
  function parseKey(value) {
    const trimmed = String(value === null || value === undefined ? "" : value).trim();
    if (!/^[A-Za-z0-9+\/]{43}=$/.test(trimmed)) return null;
    const raw = atob(trimmed);
    const key = new Uint8Array(KEY_LEN);
    if (raw.length !== KEY_LEN) return null;
    for (let i = 0; i < KEY_LEN; i++) key[i] = raw.charCodeAt(i);
    return key;
  }

  /*
   * Begin one connection. `hello` is the first message to send. finish() takes
   * the device's answer and returns the open channel, or throws when whatever
   * answered does not hold the key.
   */
  function start(psk) {
    let ck = noble.sha256(bytes(PROTOCOL));   // longer than a hash, so hashed
    let h = ck;
    let k = null;
    function mixHash(data) { h = noble.sha256(concat(h, data)); }
    function mixKey(material) {
      const out = hkdf(ck, material, 2);
      ck = out[0];
      k = cipher(out[1]);
    }

    mixHash(bytes(PROLOGUE));

    // -> psk, e
    const mixed = hkdf(ck, psk, 3);
    ck = mixed[0];
    mixHash(mixed[1]);
    k = cipher(mixed[2]);
    const secret = crypto.getRandomValues(new Uint8Array(PUBLIC_LEN));
    const ephemeral = noble.x25519.getPublicKey(secret);
    mixHash(ephemeral);
    mixKey(ephemeral);
    const tag = k.seal(NONE, h);
    mixHash(tag);

    return {
      hello: concat(ephemeral, tag),

      // <- e, ee
      finish: function (answer) {
        if (answer.length !== HELLO_LEN) throw new Error("not an answer to the handshake");
        const theirs = answer.slice(0, PUBLIC_LEN);
        mixHash(theirs);
        mixKey(theirs);
        mixKey(noble.x25519.getSharedSecret(secret, theirs));
        k.open(answer.slice(PUBLIC_LEN), h);
        const keys = hkdf(ck, NONE, 2);
        const send = cipher(keys[0]);
        const receive = cipher(keys[1]);
        return {
          seal: function (line) { return send.seal(bytes(line)); },
          open: function (data) { return text(receive.open(data)); }
        };
      }
    };
  }

  return { parseKey: parseKey, start: start };
}
