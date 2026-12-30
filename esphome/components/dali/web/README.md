# The shell's web page

`__init__.py` puts these together and gzips the result into flash.

| File | What it is |
|---|---|
| `shell.html` | The page |
| `lock.js` | The browser's end of an encrypted session. In the page only when the YAML has `shell: encryption:` |
| `noble.min.js` | Third-party cryptography that `lock.js` calls. Generated; do not edit |
| `noble_entry.js` | What `noble.min.js` is bundled from |

## `noble.min.js`

X25519, SHA-256, HMAC and ChaCha20-Poly1305, from the noble libraries by Paul
Miller: MIT License, text in `NOTICE` at the repository root. The page needs
them because a browser gives a page served over plain HTTP no `crypto.subtle`.

It is committed, so building the firmware needs no JavaScript tools. To rebuild
it, in an empty directory:

```sh
npm install --ignore-scripts @noble/curves@2.5.2 @noble/hashes@2.5.1 @noble/ciphers@2.5.0
npm install esbuild@0.28.2
cp <repo>/esphome/components/dali/web/noble_entry.js .
npx esbuild noble_entry.js --bundle --minify --format=iife --global-name=noble \
  --target=es2020 --charset=ascii --legal-comments=inline --outfile=noble.min.js
```

The same versions give the same bytes, so `git diff` shows nothing after copying
it back. To update, change the versions here, rebuild, and run the check in
`todo.md`, *The locked web shell*.
