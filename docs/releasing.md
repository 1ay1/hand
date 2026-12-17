# Releasing hand

Push a tag (`git tag v0.2.0 && git push origin v0.2.0`). `.github/workflows/release.yml`
builds every platform and publishes each one to the GitHub release as soon as it
is built. The release notes are `docs/releases/<version>.md`.

To re-run a release, for example after a packaging fix:
`gh workflow run release.yml --ref main -f tag=v0.1.0`. This builds the tag's
code, packages it with `main`'s `tools/` and `res/`, and replaces the files
already on the release.

## macOS: Developer ID signing and notarization

Without credentials the app is ad-hoc signed. Gatekeeper then blocks it on first
open ("Apple could not verify…"), and users have to allow it in System Settings ›
Privacy & Security, or run `xattr -dr com.apple.quarantine /Applications/hand.app`.
With the secrets below, the release signs hand.app with a Developer ID, has Apple
notarize it, and staples the ticket to the .app and the .dmg. It then opens like
any other app, even offline.

### One-time setup

1. **Apple Developer Program**: enrol at <https://developer.apple.com/programs/>
   (99 USD a year; an individual account is fine).
2. **Developer ID Application certificate**: on a Mac, open Xcode › Settings ›
   Accounts › Manage Certificates › + › *Developer ID Application*.
   Alternatively, create a CSR in Keychain Access and upload it at
   <https://developer.apple.com/account/resources/certificates>. Then export the
   certificate **with its private key** from Keychain Access (My Certificates ›
   right-click › Export) as `hand-devid.p12`, with a password.
3. **App Store Connect API key** for `notarytool`: go to
   <https://appstoreconnect.apple.com/access/integrations/api> › Team Keys › +,
   with the *Developer* role. Download `AuthKey_XXXXXXXXXX.p8`; Apple lets you
   download it only once. Note the **Key ID** and the **Issuer ID** shown above
   the list.
4. **Repository secrets**: add them in Settings › Secrets and variables ›
   Actions, or from a shell:

   ```sh
   base64 -i hand-devid.p12 | gh secret set MACOS_CERT_P12 -R 1ay1/hand
   gh secret set MACOS_CERT_PASSWORD -R 1ay1/hand        # the .p12's password
   gh secret set NOTARY_KEY_P8       -R 1ay1/hand < AuthKey_XXXXXXXXXX.p8
   gh secret set NOTARY_KEY_ID       -R 1ay1/hand        # e.g. XXXXXXXXXX
   gh secret set NOTARY_ISSUER_ID    -R 1ay1/hand        # a UUID
   ```

That's all. The next release run signs and notarizes both macOS builds. Each
submission usually takes a few minutes. If Apple rejects one, the job prints
Apple's log and fails, and the other platforms publish anyway.

### What the release does

`tools/package.sh macos …` with `MACOS_SIGN_IDENTITY` set:

1. Signs each bundled dylib (the toolchain's libc++), then the app, with the
   hardened runtime (`--options runtime`), a secure timestamp and
   `res/macos/hand.entitlements`.
2. Zips the app, runs `xcrun notarytool submit --wait`, then `xcrun stapler staple hand.app`.
3. Builds the .zip and .dmg from the stapled app; signs, notarizes and staples the .dmg.

The entitlements let programs running in hand ask for the microphone and the
camera, and send Apple Events (`osascript`). Under the hardened runtime, macOS
attributes those requests to the terminal and would otherwise deny them without
a prompt. The prompt text is in `res/macos/Info.plist`.

### Checking a build by hand

```sh
codesign --verify --strict --verbose=2 hand.app
spctl --assess --type execute --verbose hand.app     # "accepted, source=Notarized Developer ID"
xcrun stapler validate hand-0.2.0-macos-arm64.dmg
```

To notarize locally instead of in CI, store the credentials once:
`xcrun notarytool store-credentials hand --key AuthKey_X.p8 --key-id X --issuer UUID`.
Then run `xcrun notarytool submit hand.zip --keychain-profile hand --wait`.
