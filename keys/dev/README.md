# Development keys

**Not secret.** These ECDSA P-256 keys sign every build made from this repository
for development and bench use. Anyone can read them, so anyone can sign an
image or a package with them. A release is never signed with them: the release workflow
will refuse these fingerprints (firmware update plan, "Releases", phase 6).

- `<class>.pem`: the MCUboot image key of one image class (one per preset,
  D4/D17). `app/remappr/Kconfig.sysbuild` picks it from the preset's
  `SB_CONFIG_REMAPPR_IMAGE_CLASS_*`.
- `manifest.pem`: signs a package's `manifest.json` (`tools/fwpkg`).

Fingerprint = SHA-256 of the public key (DER SubjectPublicKeyInfo), as
`manifest.json` records it.

| Key | Fingerprint |
|---|---|
| `keyboard.pem` | `6b7c5490eab01c625d03658bd3a5c269944d0d14d06e0d75252fe177f21abe53` |
| `mouse.pem` | `2361959a6968011b7e055b165054a511ecf3cc64d65e747eb654079c9cfb18dc` |
| `joystick.pem` | `f51d68238758e17cf0366484dab7440a734afd61e045a9b31ba05f17ebff4220` |
| `dongle.pem` | `603ed9f4fdc5f1490ce8dd8122e1f4c1b11b0be5279b0ee1844bbf9175ca46ad` |
| `coproc.pem` | `591a5173645509e04fc5a5d0a00899ac7aad7234be56b3d6c3d84517c7068e38` |
| `manifest.pem` | `3cb7fb60855df2cf1e2bd0156bf28e1720d6ddff2fcc94f2ebd55a40c2e5504f` |

Made with `imgtool keygen -t ecdsa-p256`. Replacing an image key means every
bench device of that class needs a new MCUboot, written by a probe.
