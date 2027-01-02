---
title: "Phone apps and the stores"
nav_order: 21
---

`.github/workflows/mobile.yml` builds the iPhone, iPad and Android apps and uploads them; `build.yml` also calls it, so
that the dev build and each release carry the APK and the `.ipa`. The Mac app is a download,
signed and notarized by `build.yml`, not a Mac App Store app.

## Which branch goes where

| A push to | Apple | Google | Downloads on GitHub |
|-----------|-------|--------|---------------------|
| `dev`     | built only | built only | the dev build |
| `beta`    | TestFlight | internal testing | nothing |
| `master`, when `VERSION` changed | App Store | production | release `VERSION` |

To try something: open a pull request from `dev` into `beta` and merge it. To release: open one from `beta` into
`master`. `VERSION` is the version the stores show; raise it on `dev` after each release, since Apple takes no more
builds of a version that is out. Build numbers are counted by the workflow.

## Once, by hand

Neither store lets a pipeline create an app.

1. **Apple** (an Apple Developer Program membership). At developer.apple.com register the bundle id
   `org.ezp2p.puddle`, and in App Store Connect create the app with it. Before the first App Store release fill in
   its description, screenshots, privacy answers and age rating there.
2. **Google** (a Play Console account). Create the app with the package name `org.ezp2p.puddle`, fill in the store
   listing (the 512 pixel icon is `apps/puddle/store/play-icon-512.png`) and its declarations, and upload the first
   `.aab` yourself: run the pipeline on `beta` and take it from the run's artifacts. A new personal account also has to
   run a closed test with enough testers before Google opens production.

The bundle id and package name can't be changed after the first upload.

## In GitHub

Settings → Environments → new environment `stores`. Under *Deployment branches and tags* allow `beta`, `master` and
tags matching `*.*.*`. Put the secrets in that environment, not in the repository, so pull requests can't read them.
The `github-pages` environment has to allow `master` too, for the package repositories.

Make a second environment, `apk`, that only `dev` may use, holding just `ANDROID_UPLOAD_KEYSTORE_BASE64` and
`ANDROID_UPLOAD_KEYSTORE_PASSWORD` with the same values. It signs the dev build's APK with the same key as a release, so
that each one installs over the last. Without the key no APK is published.

| Secret | What it is |
|--------|------------|
| `APPSTORE_API_KEY_P8` | App Store Connect → Users and Access → Integrations → a team key (App Manager): the `.p8` file's text |
| `APPSTORE_API_KEY_ID` | that key's id |
| `APPSTORE_API_ISSUER_ID` | the issuer id shown above the keys |
| `IOS_DIST_CERT_P12_BASE64` | an *Apple Distribution* certificate with its key |
| `IOS_DIST_CERT_PASSWORD` | its password |
| `IOS_PROVISIONING_PROFILE_BASE64` | an *App Store Connect* profile for the bundle id and that certificate |
| `MACOS_DEVELOPER_ID_P12_BASE64` | a *Developer ID Application* certificate with its key |
| `MACOS_DEVELOPER_ID_PASSWORD` | its password |
| `ANDROID_UPLOAD_KEYSTORE_BASE64` | the key Google Play knows your uploads by |
| `ANDROID_UPLOAD_KEYSTORE_PASSWORD` | its password |
| `GOOGLE_PLAY_SERVICE_ACCOUNT_JSON` | a Google Cloud service account's JSON key, with the *Google Play Android Developer API* enabled and the account invited in Play Console → Users and permissions with release rights for the app |

`apps/puddle/scripts/store-keys.sh` makes the keys and prints the values, on Linux or a Mac:

```sh
apps/puddle/scripts/store-keys.sh android
apps/puddle/scripts/store-keys.sh apple-request ios      # upload ios.csr, download the .cer
apps/puddle/scripts/store-keys.sh apple-p12 ios ios_distribution.cer
apps/puddle/scripts/store-keys.sh apple-request macos    # the same again for Developer ID Application
apps/puddle/scripts/store-keys.sh apple-p12 macos developerID_application.cer
base64 -w0 profile.mobileprovision                       # IOS_PROVISIONING_PROFILE_BASE64
```

The profile and the certificates expire (a distribution certificate and its profile after a year).

Variables (same place, all optional):

| Variable | Effect |
|----------|--------|
| `STORE_SUBMIT` | `true`: a `master` build is sent for review and released to everyone (Apple), and rolled out (Google). Unset, it is uploaded and you release it by hand, which the first release needs anyway. |
| `APPLE_USES_NON_EXEMPT_ENCRYPTION` | `true` or `false`: your answer to Apple's export compliance question, put in the app so that no upload waits for it. Puddle carries its own encryption, so read Apple's guidance before answering. |
| `TESTFLIGHT_GROUPS` | external TestFlight groups to give each `beta` build to (internal testers get it anyway) |

## Limits of these builds

- No calls on iOS or Android yet.
- A phone needs a [Levee](/wiki/levee/).
- Apple requires uploads built with the iOS 27 SDK from April 2027; check the runner's default Xcode by then.
