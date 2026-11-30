# Historical save-state fixture

`v1.2.18-windows-runtime-state.sotcstate.gz` preserves a complete v1 quicksave
from the Windows GCC release validation for v1.2.18. The producer is the
`sotc-runtime-state-test` fixture from the v1.2.18 source series. Its
serializer is unchanged in the published source at
`10dc35c345e999e21ca237a51272f89f5a0c4e4a`. The archive's original executable
identity matches the validation fixture binary (9,774,727 bytes, CRC32
`20542694`). Its payload CRC32 is `979158f8`.

The machine contains handmade fixture data including a RAM marker, synthetic
SG2 driver identification buffer, guest register context and native-hook
values. VFS has no open handles. The source test supplies a blank synthetic
memory card and `fixture.elf`, which the current test creates again. The
archive contains no game assets or personal saves. Its guest libc chunk
contains the Windows CRT random stream, so the Windows test uses this fixture.

| File | SHA-256 |
| --- | --- |
| Gzip | `c76cfdccf1530831b45e4606ad7ed8fa550f7a15549b5f9995b4f4eea77b94bc` |
| Expanded archive | `a882da7a308e87e063d645406d0ced9f65d2428390877bc213d1fdb10283c8b3` |

To generate an equivalent v1 fixture, check out the published commit above
in a separate worktree. Configure the Windows runtime with the options from
`.github/workflows/windows.yml` at that commit and build only
`sotc-runtime-state-test`. Run it normally with a new disposable directory
as its single argument. Compress the resulting `states/quick.sotcstate`
without changing its bytes. The generated archive includes the captured
timestamp and fixture executable identity. Keep the checked-in archive fixed
when changing current serializers so the test can detect legacy load failures.

## Linux capture with the published kit

Use the compiler directory from the verified v1.2.18 Linux release inside the
Linux builder. The command below links the fixture against that kit's headers
and libraries and runs only the capture. It requires a fresh output directory
under `artifacts/legacy-linux-v1.2.18`.

```sh
SOTC_STATE_TEST_OUT=artifacts/legacy-linux-v1.2.18 \
  bash tools/linux/test_runtime_states.sh artifacts/legacy-kit/compiler --produce-legacy-fixture
gzip -n -c artifacts/legacy-linux-v1.2.18/files/states/quick.sotcstate > v1.2.18-linux-runtime-state.sotcstate.gz
```

To test the captured bytes with the current runtime, decompress the archive
and pass its path as the second argument to `tools/linux/test_runtime_states.sh`
after the current kit directory.
