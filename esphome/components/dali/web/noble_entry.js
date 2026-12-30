// The entry noble.min.js is bundled from; see README.md. Only what lock.js uses.
//
// x25519 is built here from noble's Montgomery ladder and the constants of RFC
// 7748, not imported from ed25519.js: that one brings the whole Edwards curve
// for a faster key pair, and costs the page 7 kB more, gzipped.
import { montgomery } from "@noble/curves/abstract/montgomery.js";
import { pow } from "@noble/curves/abstract/modular.js";

export { sha256 } from "@noble/hashes/sha2.js";
export { hmac } from "@noble/hashes/hmac.js";
export { chacha20poly1305 } from "@noble/ciphers/chacha.js";

const P = 2n ** 255n - 19n;
export const x25519 = montgomery({
  P,
  type: "x25519",
  powPminus2: (x) => pow(x, P - 2n, P),
  adjustScalarBytes: (bytes) => {
    bytes[0] &= 248;
    bytes[31] &= 127;
    bytes[31] |= 64;
    return bytes;
  },
});
